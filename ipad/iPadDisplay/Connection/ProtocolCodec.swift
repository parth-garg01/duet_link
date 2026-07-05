// Wire protocol, mirrored from protocol/include/ipd/protocol/.
//
// This file and its C++ counterpart describe the same bytes. Any change to one
// requires the same change to the other and a version bump, because a silent
// disagreement here produces a connection that fails in a way that looks like a
// network problem.
//
// Every decode is bounds checked and every length is validated against the
// limits below before anything is allocated. A malformed packet has to be
// rejected, not survived by luck.

import Foundation

// MARK: - Version and limits

enum ProtocolVersion {
    static let current: UInt16 = 1
    static let minimumSupported: UInt16 = 1

    static let controlMagic: UInt32 = 0x4950_4443  // IPDC
    static let mediaMagic: UInt32 = 0x4950_4456    // IPDV

    static let serviceType = "_ipaddisplay._tcp"
    static let defaultControlPort: UInt16 = 47800
    static let defaultMediaPort: UInt16 = 47801

    static let maxControlPayloadBytes = 64 * 1024
    static let maxMediaPayloadBytes = 1200
    static let maxFragmentsPerFrame = 4096
    static let maxEncodedFrameBytes = 4 * 1024 * 1024
    static let maxStringBytes = 256
    static let maxArrayElements = 64

    static let controlHeaderBytes = 16
    static let mediaHeaderBytes = 32
}

// MARK: - Message types

enum ControlType: UInt16 {
    case hello = 1
    case helloAck = 2
    case capabilities = 3
    case pairRequest = 4
    case pairResult = 5
    case authChallenge = 6
    case authResponse = 7
    case authResult = 8
    case displayConfig = 9
    case displayConfigAck = 10
    case startStream = 11
    case stopStream = 12
    case ping = 13
    case pong = 14
    case disconnect = 15
    case telemetryReport = 16
    case keyframeRequest = 17
    case streamParameters = 18
}

enum DisconnectReason: UInt16 {
    case normal = 0
    case protocolVersionMismatch = 1
    case authenticationFailed = 2
    case timeout = 3
    case malformedMessage = 4
    case displayCreationFailed = 5
    case encoderFailed = 6
    case serverShuttingDown = 7
    case replacedBySession = 8
    case userCancelled = 9
    case internalError = 10

    /// Wording aimed at the person holding the iPad, not at a developer.
    var userFacingDescription: String {
        switch self {
        case .normal:
            return "Disconnected."
        case .protocolVersionMismatch:
            return "The iPad app and the Windows app are different versions. Update both."
        case .authenticationFailed:
            return "This iPad is no longer paired with that computer. Pair again."
        case .timeout:
            return "The connection timed out. Check that both devices are on the same Wi-Fi."
        case .malformedMessage:
            return "The connection was dropped because of an unreadable message."
        case .displayCreationFailed:
            return "Windows could not create the second display. The display driver may not be installed."
        case .encoderFailed:
            return "The Windows computer could not start encoding video."
        case .serverShuttingDown:
            return "The Windows app is shutting down."
        case .replacedBySession:
            return "That computer already has an iPad connected."
        case .userCancelled:
            return "The pairing request was not approved on the Windows computer."
        case .internalError:
            return "Something went wrong on the Windows computer."
        }
    }
}

enum CodecID: UInt16 {
    case none = 0
    case h264 = 1
    case hevc = 2
}

enum Orientation: UInt8 {
    case landscape = 0
    case portrait = 1
}

struct DisplayMode: Equatable {
    var width: UInt32
    var height: UInt32
    var refreshHz: UInt32
}

// MARK: - Reader

/// Bounds checked little endian reader.
///
/// Mirrors the C++ ByteReader: it latches a failure flag rather than throwing,
/// so a whole message can be parsed and checked once at the end.
struct ByteReader {
    private let data: [UInt8]
    private var position = 0
    private(set) var ok = true

    init(_ data: [UInt8]) { self.data = data }

    init(_ data: Data) { self.data = [UInt8](data) }

    var remaining: Int { ok ? data.count - position : 0 }

    mutating func fail() { ok = false }

    private mutating func require(_ count: Int) -> Bool {
        guard ok, count <= data.count - position else {
            ok = false
            return false
        }
        return true
    }

    mutating func readU8() -> UInt8 {
        guard require(1) else { return 0 }
        defer { position += 1 }
        return data[position]
    }

    mutating func readU16() -> UInt16 {
        guard require(2) else { return 0 }
        defer { position += 2 }
        return UInt16(data[position]) | (UInt16(data[position + 1]) << 8)
    }

    mutating func readU32() -> UInt32 {
        guard require(4) else { return 0 }
        defer { position += 4 }
        var value: UInt32 = 0
        for i in 0..<4 { value |= UInt32(data[position + i]) << (i * 8) }
        return value
    }

    mutating func readU64() -> UInt64 {
        guard require(8) else { return 0 }
        defer { position += 8 }
        var value: UInt64 = 0
        for i in 0..<8 { value |= UInt64(data[position + i]) << (i * 8) }
        return value
    }

    mutating func readF32() -> Float {
        Float(bitPattern: readU32())
    }

    /// Reads a length prefixed string, refusing anything longer than the field
    /// is ever allowed to be.
    mutating func readString(maxLength: Int = ProtocolVersion.maxStringBytes) -> String {
        let length = Int(readU16())
        guard ok else { return "" }
        guard length <= maxLength, require(length) else {
            ok = false
            return ""
        }
        defer { position += length }
        return String(decoding: data[position..<(position + length)], as: UTF8.self)
    }

    mutating func readBlob(maxLength: Int) -> [UInt8] {
        let length = Int(readU32())
        guard ok else { return [] }
        guard length <= maxLength, require(length) else {
            ok = false
            return []
        }
        defer { position += length }
        return Array(data[position..<(position + length)])
    }

    /// Reads an element count and refuses anything above the schema limit
    /// before the caller reserves storage for it.
    mutating func readCount(max: Int) -> Int {
        let count = Int(readU32())
        guard ok else { return 0 }
        guard count <= max else {
            ok = false
            return 0
        }
        return count
    }

    mutating func readMode() -> DisplayMode? {
        let mode = DisplayMode(width: readU32(), height: readU32(), refreshHz: readU32())
        guard ok else { return nil }
        // Validated here rather than at use, so an out of range geometry never
        // reaches the decoder or the renderer.
        guard mode.width >= 640, mode.width <= 7680,
              mode.height >= 480, mode.height <= 4320,
              mode.refreshHz >= 24, mode.refreshHz <= 240 else {
            ok = false
            return nil
        }
        return mode
    }
}

// MARK: - Writer

struct ByteWriter {
    private(set) var bytes: [UInt8] = []

    mutating func writeU8(_ value: UInt8) { bytes.append(value) }

    mutating func writeU16(_ value: UInt16) {
        bytes.append(UInt8(value & 0xFF))
        bytes.append(UInt8((value >> 8) & 0xFF))
    }

    mutating func writeU32(_ value: UInt32) {
        for i in 0..<4 { bytes.append(UInt8((value >> (i * 8)) & 0xFF)) }
    }

    mutating func writeU64(_ value: UInt64) {
        for i in 0..<8 { bytes.append(UInt8((value >> (i * 8)) & 0xFF)) }
    }

    mutating func writeF32(_ value: Float) { writeU32(value.bitPattern) }

    mutating func writeString(_ value: String) {
        let utf8 = Array(value.utf8.prefix(ProtocolVersion.maxStringBytes))
        writeU16(UInt16(utf8.count))
        bytes.append(contentsOf: utf8)
    }

    mutating func writeBlob(_ value: [UInt8]) {
        writeU32(UInt32(value.count))
        bytes.append(contentsOf: value)
    }

    mutating func writeMode(_ mode: DisplayMode) {
        writeU32(mode.width)
        writeU32(mode.height)
        writeU32(mode.refreshHz)
    }
}

// MARK: - Control header

struct ControlHeader {
    var version: UInt16 = ProtocolVersion.current
    var type: ControlType
    var payloadLength: UInt32
    var sequence: UInt32

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU32(ProtocolVersion.controlMagic)
        writer.writeU16(version)
        writer.writeU16(type.rawValue)
        writer.writeU32(payloadLength)
        writer.writeU32(sequence)
        return writer.bytes
    }

    /// Returns nil for a short buffer, a wrong magic, an unsupported version,
    /// an unknown type, or a payload longer than the protocol allows. Nothing
    /// is ever allocated on the strength of an unvalidated header.
    static func decode(_ data: [UInt8]) -> ControlHeader? {
        guard data.count >= ProtocolVersion.controlHeaderBytes else { return nil }
        var reader = ByteReader(Array(data.prefix(ProtocolVersion.controlHeaderBytes)))

        let magic = reader.readU32()
        let version = reader.readU16()
        let rawType = reader.readU16()
        let payloadLength = reader.readU32()
        let sequence = reader.readU32()

        guard reader.ok,
              magic == ProtocolVersion.controlMagic,
              version >= ProtocolVersion.minimumSupported,
              version <= ProtocolVersion.current,
              let type = ControlType(rawValue: rawType),
              payloadLength <= UInt32(ProtocolVersion.maxControlPayloadBytes)
        else { return nil }

        return ControlHeader(version: version, type: type,
                             payloadLength: payloadLength, sequence: sequence)
    }
}

func buildControlFrame(type: ControlType, sequence: UInt32, payload: [UInt8]) -> Data {
    let header = ControlHeader(type: type, payloadLength: UInt32(payload.count),
                               sequence: sequence)
    var frame = header.encoded()
    frame.append(contentsOf: payload)
    return Data(frame)
}

// MARK: - Payloads

struct HelloMessage {
    var protocolVersion: UInt16 = ProtocolVersion.current
    var deviceID: String
    var deviceName: String
    var osVersion: String
    var appVersion: String

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU16(protocolVersion)
        writer.writeString(deviceID)
        writer.writeString(deviceName)
        writer.writeString(osVersion)
        writer.writeString(appVersion)
        return writer.bytes
    }
}

struct HelloAckMessage {
    var protocolVersion: UInt16
    var sessionID: String
    var hostName: String
    var hostVersion: String
    var pairingRequired: Bool

    static func decode(_ reader: inout ByteReader) -> HelloAckMessage? {
        let version = reader.readU16()
        let sessionID = reader.readString()
        let hostName = reader.readString()
        let hostVersion = reader.readString()
        let pairingRequired = reader.readU8() != 0
        guard reader.ok, !sessionID.isEmpty else { return nil }
        return HelloAckMessage(protocolVersion: version, sessionID: sessionID,
                               hostName: hostName, hostVersion: hostVersion,
                               pairingRequired: pairingRequired)
    }
}

struct CapabilitiesMessage {
    var supportedModes: [DisplayMode]
    var supportedCodecs: [CodecID]
    var scaleFactor: Float
    var maxBitrateKbps: UInt32
    var supportsHardwareDecode: Bool
    var supportsTouch: Bool
    var supportsPencil: Bool

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU32(UInt32(supportedModes.count))
        for mode in supportedModes { writer.writeMode(mode) }
        writer.writeU32(UInt32(supportedCodecs.count))
        for codec in supportedCodecs { writer.writeU16(codec.rawValue) }
        writer.writeF32(scaleFactor)
        writer.writeU32(maxBitrateKbps)
        writer.writeU8(supportsHardwareDecode ? 1 : 0)
        writer.writeU8(supportsTouch ? 1 : 0)
        writer.writeU8(supportsPencil ? 1 : 0)
        return writer.bytes
    }
}

struct PairRequestMessage {
    var deviceID: String
    var pairingCode: String

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeString(deviceID)
        writer.writeString(pairingCode)
        return writer.bytes
    }
}

struct PairResultMessage {
    var accepted: Bool
    var reason: DisconnectReason
    var deviceSecret: [UInt8]
    var message: String

    static func decode(_ reader: inout ByteReader) -> PairResultMessage? {
        let accepted = reader.readU8() != 0
        let rawReason = reader.readU16()
        let secret = reader.readBlob(maxLength: 64)
        let message = reader.readString()
        guard reader.ok, let reason = DisconnectReason(rawValue: rawReason) else { return nil }
        return PairResultMessage(accepted: accepted, reason: reason,
                                 deviceSecret: secret, message: message)
    }
}

struct AuthChallengeMessage {
    var nonce: [UInt8]

    static func decode(_ reader: inout ByteReader) -> AuthChallengeMessage? {
        let nonce = reader.readBlob(maxLength: 64)
        // A short nonce would make the challenge replayable, so it is refused
        // rather than accepted and worked around.
        guard reader.ok, nonce.count >= 16 else { return nil }
        return AuthChallengeMessage(nonce: nonce)
    }
}

struct AuthResponseMessage {
    var deviceID: String
    var mac: [UInt8]

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeString(deviceID)
        writer.writeBlob(mac)
        return writer.bytes
    }
}

struct AuthResultMessage {
    var authenticated: Bool
    var reason: DisconnectReason
    var sessionTtlSeconds: UInt32
    var mediaPort: UInt16
    var mediaToken: UInt32

    static func decode(_ reader: inout ByteReader) -> AuthResultMessage? {
        let authenticated = reader.readU8() != 0
        let rawReason = reader.readU16()
        let ttl = reader.readU32()
        let mediaPort = reader.readU16()
        let mediaToken = reader.readU32()
        guard reader.ok, let reason = DisconnectReason(rawValue: rawReason) else { return nil }
        guard !authenticated || mediaPort != 0 else { return nil }
        return AuthResultMessage(authenticated: authenticated, reason: reason,
                                 sessionTtlSeconds: ttl, mediaPort: mediaPort,
                                 mediaToken: mediaToken)
    }
}

struct DisplayConfigMessage {
    var mode: DisplayMode
    var orientation: Orientation
    var scaleFactor: Float
    var codec: CodecID
    var targetBitrateKbps: UInt32

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeMode(mode)
        writer.writeU8(orientation.rawValue)
        writer.writeF32(scaleFactor)
        writer.writeU16(codec.rawValue)
        writer.writeU32(targetBitrateKbps)
        return writer.bytes
    }
}

struct DisplayConfigAckMessage {
    var accepted: Bool
    var grantedMode: DisplayMode
    var codec: CodecID
    var grantedBitrateKbps: UInt32
    var message: String

    static func decode(_ reader: inout ByteReader) -> DisplayConfigAckMessage? {
        let accepted = reader.readU8() != 0
        guard let mode = reader.readMode() else { return nil }
        let rawCodec = reader.readU16()
        let bitrate = reader.readU32()
        let message = reader.readString()
        guard reader.ok, let codec = CodecID(rawValue: rawCodec) else { return nil }
        return DisplayConfigAckMessage(accepted: accepted, grantedMode: mode, codec: codec,
                                       grantedBitrateKbps: bitrate, message: message)
    }
}

struct StreamParametersMessage {
    var mode: DisplayMode
    var codec: CodecID
    var bitrateKbps: UInt32
    var keyframeIntervalFrames: UInt32
    var baseTimestampUs: UInt64

    static func decode(_ reader: inout ByteReader) -> StreamParametersMessage? {
        guard let mode = reader.readMode() else { return nil }
        let rawCodec = reader.readU16()
        let bitrate = reader.readU32()
        let keyframeInterval = reader.readU32()
        let baseTimestamp = reader.readU64()
        guard reader.ok, let codec = CodecID(rawValue: rawCodec) else { return nil }
        return StreamParametersMessage(mode: mode, codec: codec, bitrateKbps: bitrate,
                                       keyframeIntervalFrames: keyframeInterval,
                                       baseTimestampUs: baseTimestamp)
    }
}

struct PingMessage {
    var sentUs: UInt64
    var sequence: UInt32

    static func decode(_ reader: inout ByteReader) -> PingMessage? {
        let sentUs = reader.readU64()
        let sequence = reader.readU32()
        guard reader.ok else { return nil }
        return PingMessage(sentUs: sentUs, sequence: sequence)
    }
}

struct PongMessage {
    var originalSentUs: UInt64
    var repliedUs: UInt64
    var sequence: UInt32

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU64(originalSentUs)
        writer.writeU64(repliedUs)
        writer.writeU32(sequence)
        return writer.bytes
    }
}

struct DisconnectMessage {
    var reason: DisconnectReason
    var detail: String

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU16(reason.rawValue)
        writer.writeString(detail)
        return writer.bytes
    }

    static func decode(_ reader: inout ByteReader) -> DisconnectMessage? {
        let rawReason = reader.readU16()
        let detail = reader.readString()
        guard reader.ok, let reason = DisconnectReason(rawValue: rawReason) else { return nil }
        return DisconnectMessage(reason: reason, detail: detail)
    }
}

struct TelemetryReportMessage {
    var decodedFps: Float = 0
    var renderedFps: Float = 0
    var decodeMs: Float = 0
    var renderMs: Float = 0
    var rttMs: Float = 0
    var framesReceived: UInt32 = 0
    var framesDropped: UInt32 = 0
    var framesIncomplete: UInt32 = 0
    var packetsLost: UInt32 = 0
    var jitterUs: UInt32 = 0
    var bytesReceivedPerSecond: UInt32 = 0
    var queueDepth: UInt32 = 0

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeF32(decodedFps)
        writer.writeF32(renderedFps)
        writer.writeF32(decodeMs)
        writer.writeF32(renderMs)
        writer.writeF32(rttMs)
        writer.writeU32(framesReceived)
        writer.writeU32(framesDropped)
        writer.writeU32(framesIncomplete)
        writer.writeU32(packetsLost)
        writer.writeU32(jitterUs)
        writer.writeU32(bytesReceivedPerSecond)
        writer.writeU32(queueDepth)
        return writer.bytes
    }
}

struct KeyframeRequestMessage {
    enum Reason: UInt16 {
        case startup = 0
        case loss = 1
        case decoderReset = 2
    }

    var lastGoodFrameID: UInt32
    var reason: Reason

    func encoded() -> [UInt8] {
        var writer = ByteWriter()
        writer.writeU32(lastGoodFrameID)
        writer.writeU16(reason.rawValue)
        return writer.bytes
    }
}
