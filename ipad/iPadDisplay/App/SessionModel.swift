// Client session: handshake, pairing, streaming, telemetry and teardown.
//
// This is the mirror of SessionController on the Windows side, and it follows
// the same state graph. Everything the UI shows comes from here, so the views
// stay free of protocol knowledge.

import Combine
import Foundation
import Network
import SwiftUI
import UIKit

enum SessionState: String {
    case disconnected = "Disconnected"
    case discovering = "Looking for computers"
    case connecting = "Connecting"
    case authenticating = "Authenticating"
    case pairing = "Waiting for approval"
    case connected = "Connected"
    case streaming = "Streaming"
    case disconnecting = "Disconnecting"
}

@MainActor
final class SessionModel: ObservableObject {
    // MARK: - Published state

    @Published private(set) var state: SessionState = .disconnected
    @Published private(set) var hostName: String = ""
    @Published private(set) var statusMessage: String = ""
    @Published private(set) var errorMessage: String?

    /// Set when the host is waiting for the code shown on its screen.
    @Published var awaitingPairingCode = false
    @Published var pairingCodeEntry = ""

    @Published private(set) var grantedMode: DisplayMode?
    @Published private(set) var telemetry = ClientTelemetry()
    @Published private(set) var isHardwareDecoding = false

    let renderer: MetalVideoRenderer?

    // MARK: - Private

    private var controlChannel: ControlChannel?
    private var mediaChannel = MediaChannel()
    private let decoder = VideoToolboxDecoder()

    private var currentHost: DiscoveredHost?
    private var sessionID = ""
    private var mediaToken: UInt32 = 0
    private var pendingNonce: [UInt8] = []

    private var pingTimer: Timer?
    private var telemetryTimer: Timer?
    private var lastPingSentUs: UInt64 = 0
    private var pingSequence: UInt32 = 0

    private var decodedFrameCount: UInt64 = 0
    private var decodeTimeAccumulator: Double = 0
    private var decodedFpsWindowStart: Date = .init()
    private var decodedInWindow = 0

    /// Reconnect backoff. Retrying immediately in a loop after a Wi-Fi drop
    /// achieves nothing except draining the battery.
    private var reconnectAttempt = 0
    private var reconnectWorkItem: DispatchWorkItem?
    private static let maxReconnectAttempts = 5

    init() {
        renderer = MetalVideoRenderer()
        decoder.delegate = self
        mediaChannel.delegate = self
    }

    // MARK: - Public API

    func connect(to host: DiscoveredHost) {
        disconnect(reason: nil)

        guard host.protocolVersion == ProtocolVersion.current else {
            errorMessage = """
                \(host.name) is running a different version of iPadDisplay. \
                Update both the iPad app and the Windows app.
                """
            return
        }

        currentHost = host
        hostName = host.name
        errorMessage = nil
        reconnectAttempt = 0

        if !host.driverInstalled {
            // Said before connecting rather than after, because the session
            // will otherwise fail at display creation with the user having
            // already waited through a handshake.
            statusMessage = """
                The display driver is not installed on \(host.name). \
                You can connect, but no second display will appear until it is.
                """
        }

        startConnection(to: host)
    }

    func disconnect(reason: DisconnectReason?) {
        reconnectWorkItem?.cancel()
        reconnectWorkItem = nil

        if let controlChannel, let reason {
            let message = DisconnectMessage(reason: reason, detail: "")
            controlChannel.send(type: .disconnect, payload: message.encoded())
        }

        stopTimers()
        controlChannel?.stop()
        controlChannel = nil
        mediaChannel.stop()
        decoder.reset()
        renderer?.reset()

        state = .disconnected
        grantedMode = nil
        mediaToken = 0
        sessionID = ""
        awaitingPairingCode = false
        pairingCodeEntry = ""
        telemetry = ClientTelemetry()
    }

    func submitPairingCode() {
        guard let host = currentHost, let controlChannel else { return }
        let code = pairingCodeEntry.trimmingCharacters(in: .whitespaces)
        guard code.count >= 4 else {
            errorMessage = "Enter the code shown on the Windows computer."
            return
        }

        let request = PairRequestMessage(deviceID: PairingStore.deviceID, pairingCode: code)
        controlChannel.send(type: .pairRequest, payload: request.encoded())

        awaitingPairingCode = false
        pairingCodeEntry = ""
        statusMessage = "Checking the code with \(host.name)."
    }

    func forgetCurrentHost() {
        if let host = currentHost {
            PairingStore.forget(hostID: host.id)
        }
        disconnect(reason: .userCancelled)
    }

    /// Called when the app leaves the foreground. The stream stops but the
    /// control connection and the virtual display are kept, so returning does
    /// not shuffle every window back and forth.
    func handleBackgrounded() {
        guard state == .streaming, let controlChannel else { return }
        controlChannel.sendEmpty(type: .stopStream)
        state = .connected
        statusMessage = "Paused while the app is in the background."
    }

    func handleForegrounded() {
        guard state == .connected, let controlChannel else { return }
        controlChannel.sendEmpty(type: .startStream)
        statusMessage = ""
    }

    // MARK: - Connection

    private func startConnection(to host: DiscoveredHost) {
        state = .connecting
        let channel = ControlChannel(endpoint: host.endpoint)
        channel.delegate = self
        controlChannel = channel
        channel.start()
    }

    private func scheduleReconnect() {
        guard let host = currentHost, reconnectAttempt < Self.maxReconnectAttempts else {
            if reconnectAttempt >= Self.maxReconnectAttempts {
                errorMessage = """
                    Could not reconnect to \(hostName) after several attempts. \
                    Check that the Windows app is still running and both devices are on \
                    the same Wi-Fi network.
                    """
            }
            state = .disconnected
            return
        }

        reconnectAttempt += 1
        // Exponential backoff, capped. A Wi-Fi handover takes a second or two;
        // a host that has actually gone is not coming back any faster for
        // being asked more often.
        let delay = min(pow(2.0, Double(reconnectAttempt - 1)), 8.0)
        statusMessage = "Reconnecting in \(Int(delay)) seconds (attempt \(reconnectAttempt))."

        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            Task { @MainActor in self.startConnection(to: host) }
        }
        reconnectWorkItem = work
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    private func sendHello() {
        guard let controlChannel else { return }
        let hello = HelloMessage(
            deviceID: PairingStore.deviceID,
            deviceName: PairingStore.deviceName,
            osVersion: "\(UIDevice.current.systemName) \(UIDevice.current.systemVersion)",
            appVersion: Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String
                ?? "0.1.0")
        controlChannel.send(type: .hello, payload: hello.encoded())
    }

    private func sendCapabilities() {
        guard let controlChannel else { return }

        let screen = UIScreen.main.nativeBounds
        let scale = UIScreen.main.nativeScale

        // Only modes this device can actually present are offered. Claiming a
        // mode the panel cannot show would get it granted and then scaled.
        var modes: [DisplayMode] = [
            DisplayMode(width: 1920, height: 1080, refreshHz: 60),
            DisplayMode(width: 2560, height: 1440, refreshHz: 60),
        ]
        let nativeWidth = UInt32(max(screen.width, screen.height))
        let nativeHeight = UInt32(min(screen.width, screen.height))
        if nativeWidth >= 640, nativeWidth <= 7680, nativeHeight >= 480, nativeHeight <= 4320 {
            let native = DisplayMode(width: nativeWidth, height: nativeHeight, refreshHz: 60)
            if !modes.contains(native) { modes.append(native) }
        }

        let capabilities = CapabilitiesMessage(
            supportedModes: modes,
            supportedCodecs: [.h264],
            scaleFactor: Float(scale),
            maxBitrateKbps: 80000,
            supportsHardwareDecode: true,
            supportsTouch: true,
            supportsPencil: false)

        controlChannel.send(type: .capabilities, payload: capabilities.encoded())
    }

    private func sendDisplayConfig() {
        guard let controlChannel else { return }
        let screen = UIScreen.main.nativeBounds
        let requested = DisplayMode(
            width: UInt32(max(screen.width, screen.height)),
            height: UInt32(min(screen.width, screen.height)),
            refreshHz: 60)

        let config = DisplayConfigMessage(
            mode: requested,
            orientation: .landscape,
            scaleFactor: Float(UIScreen.main.nativeScale),
            codec: .h264,
            targetBitrateKbps: 40000)

        controlChannel.send(type: .displayConfig, payload: config.encoded())
    }

    private func startMediaAndStream(mediaPort: UInt16) {
        do {
            try mediaChannel.start(port: mediaPort, mediaToken: mediaToken)
        } catch {
            errorMessage = """
                The video port could not be opened. Another app may be using it. \
                Details: \(error.localizedDescription)
                """
            disconnect(reason: .internalError)
            return
        }
        controlChannel?.sendEmpty(type: .startStream)
    }

    // MARK: - Timers

    private func startTimers() {
        stopTimers()

        pingTimer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.sendPing() }
        }
        telemetryTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.sendTelemetry() }
        }
    }

    private func stopTimers() {
        pingTimer?.invalidate()
        pingTimer = nil
        telemetryTimer?.invalidate()
        telemetryTimer = nil
    }

    private func sendPing() {
        guard let controlChannel else { return }
        pingSequence &+= 1
        lastPingSentUs = MonotonicClock.nowMicros()
        var writer = ByteWriter()
        writer.writeU64(lastPingSentUs)
        writer.writeU32(pingSequence)
        controlChannel.send(type: .ping, payload: writer.bytes)
    }

    private func sendTelemetry() {
        guard let controlChannel, state == .streaming else { return }

        let mediaStats = mediaChannel.currentStats
        let renderStats = renderer?.currentStats ?? RenderStats()

        var report = TelemetryReportMessage()
        report.decodedFps = Float(currentDecodedFps())
        report.renderedFps = Float(renderStats.renderedFps)
        report.decodeMs = Float(decodeTimeAccumulator)
        report.renderMs = Float(renderStats.averageRenderMs)
        report.rttMs = telemetry.rttMs
        report.framesReceived = mediaStats.framesReceived
        report.framesDropped = UInt32(renderStats.framesSkipped)
        report.framesIncomplete = mediaStats.framesIncomplete
        report.packetsLost = UInt32(mediaStats.datagramsRejected)
        report.jitterUs = mediaStats.jitterUs
        report.bytesReceivedPerSecond = mediaStats.bytesPerSecond
        report.queueDepth = 0  // the renderer holds at most one frame by design

        controlChannel.send(type: .telemetryReport, payload: report.encoded())

        telemetry.decodedFps = report.decodedFps
        telemetry.renderedFps = report.renderedFps
        telemetry.decodeMs = report.decodeMs
        telemetry.renderMs = report.renderMs
        telemetry.megabitsPerSecond = Double(mediaStats.bytesPerSecond) * 8.0 / 1_000_000.0
        telemetry.framesReceived = mediaStats.framesReceived
        telemetry.framesIncomplete = mediaStats.framesIncomplete
        telemetry.jitterMs = Double(mediaStats.jitterUs) / 1000.0
    }

    private func currentDecodedFps() -> Double {
        let elapsed = Date().timeIntervalSince(decodedFpsWindowStart)
        guard elapsed >= 1.0 else { return telemetry.decodedFps.isFinite
            ? Double(telemetry.decodedFps) : 0 }
        let fps = Double(decodedInWindow) / elapsed
        decodedInWindow = 0
        decodedFpsWindowStart = Date()
        return fps
    }

    fileprivate func requestKeyframe(reason: KeyframeRequestMessage.Reason,
                                     lastGoodFrameID: UInt32) {
        guard let controlChannel else { return }
        let request = KeyframeRequestMessage(lastGoodFrameID: lastGoodFrameID, reason: reason)
        controlChannel.send(type: .keyframeRequest, payload: request.encoded())
    }
}

// MARK: - Telemetry shown in the UI

struct ClientTelemetry {
    var rttMs: Float = 0
    var decodedFps: Float = 0
    var renderedFps: Float = 0
    var decodeMs: Float = 0
    var renderMs: Float = 0
    var megabitsPerSecond: Double = 0
    var framesReceived: UInt32 = 0
    var framesIncomplete: UInt32 = 0
    var jitterMs: Double = 0
}
