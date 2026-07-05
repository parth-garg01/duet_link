// Framed control channel over TCP, using Network.framework.
//
// TCP is a byte stream, so the message boundary exists only because the
// protocol defines one. This class owns that boundary: it accumulates bytes
// until a whole header plus payload is present, then delivers exactly one
// message. Every limit is enforced here so a malformed or hostile message never
// reaches the session logic above.

import Foundation
import Network

struct ControlMessage {
    let header: ControlHeader
    let payload: [UInt8]

    func reader() -> ByteReader { ByteReader(payload) }
}

enum ControlChannelError: Error, LocalizedError {
    case connectionFailed(String)
    case peerClosed
    case malformedMessage
    case timeout
    case notConnected

    var errorDescription: String? {
        switch self {
        case .connectionFailed(let detail):
            return "Could not connect: \(detail)"
        case .peerClosed:
            return "The Windows computer closed the connection."
        case .malformedMessage:
            return "The connection was dropped because of an unreadable message."
        case .timeout:
            return "The Windows computer stopped responding."
        case .notConnected:
            return "Not connected."
        }
    }
}

@MainActor
protocol ControlChannelDelegate: AnyObject {
    func controlChannel(_ channel: ControlChannel, didReceive message: ControlMessage)
    func controlChannel(_ channel: ControlChannel, didFailWith error: ControlChannelError)
    func controlChannelDidConnect(_ channel: ControlChannel)
}

final class ControlChannel {
    private let connection: NWConnection
    private let queue = DispatchQueue(label: "com.ipaddisplay.control")

    private var receiveBuffer: [UInt8] = []
    private var sendSequence: UInt32 = 0
    private var isConnected = false

    weak var delegate: ControlChannelDelegate?

    private(set) var messagesSent: UInt64 = 0
    private(set) var messagesReceived: UInt64 = 0

    /// The receive buffer is capped at one maximum sized message plus a read
    /// chunk. A peer that never completes a message cannot make it grow.
    private static let maxBufferBytes =
        ProtocolVersion.maxControlPayloadBytes + ProtocolVersion.controlHeaderBytes + 16384

    init(endpoint: NWEndpoint) {
        let options = NWProtocolTCP.Options()
        // Nagle off. Control messages are small and latency sensitive, and
        // coalescing them would delay the handshake and every ping.
        options.noDelay = true
        options.connectionTimeout = 10
        options.enableKeepalive = true
        options.keepaliveIdle = 2

        let parameters = NWParameters(tls: nil, tcp: options)
        parameters.includePeerToPeer = false

        connection = NWConnection(to: endpoint, using: parameters)
    }

    func start() {
        connection.stateUpdateHandler = { [weak self] state in
            guard let self else { return }
            switch state {
            case .ready:
                self.isConnected = true
                Task { @MainActor in self.delegate?.controlChannelDidConnect(self) }
                self.receiveNext()
            case .failed(let error):
                self.isConnected = false
                Task { @MainActor in
                    self.delegate?.controlChannel(
                        self, didFailWith: .connectionFailed(error.localizedDescription))
                }
            case .cancelled:
                self.isConnected = false
            case .waiting(let error):
                // Waiting rather than failed usually means the host is not
                // reachable yet. Surfacing it lets the UI say so instead of
                // showing a spinner indefinitely.
                Task { @MainActor in
                    self.delegate?.controlChannel(
                        self, didFailWith: .connectionFailed(error.localizedDescription))
                }
            default:
                break
            }
        }
        connection.start(queue: queue)
    }

    func stop() {
        isConnected = false
        connection.cancel()
    }

    // MARK: - Sending

    @discardableResult
    func send(type: ControlType, payload: [UInt8]) -> Bool {
        guard isConnected else { return false }
        guard payload.count <= ProtocolVersion.maxControlPayloadBytes else {
            // Refusing is correct: the peer would reject it anyway, and a
            // truncation would desynchronize the stream.
            return false
        }

        sendSequence &+= 1
        let frame = buildControlFrame(type: type, sequence: sendSequence, payload: payload)

        connection.send(content: frame, completion: .contentProcessed { [weak self] error in
            guard let self else { return }
            if let error {
                Task { @MainActor in
                    self.delegate?.controlChannel(
                        self, didFailWith: .connectionFailed(error.localizedDescription))
                }
            } else {
                self.messagesSent &+= 1
            }
        })
        return true
    }

    @discardableResult
    func sendEmpty(type: ControlType) -> Bool { send(type: type, payload: []) }

    // MARK: - Receiving

    private func receiveNext() {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 16384) {
            [weak self] content, _, isComplete, error in
            guard let self else { return }

            if let error {
                Task { @MainActor in
                    self.delegate?.controlChannel(
                        self, didFailWith: .connectionFailed(error.localizedDescription))
                }
                return
            }

            if let content, !content.isEmpty {
                self.receiveBuffer.append(contentsOf: content)

                if self.receiveBuffer.count > Self.maxBufferBytes {
                    self.failMalformed()
                    return
                }
                if !self.drainMessages() { return }
            }

            if isComplete {
                Task { @MainActor in self.delegate?.controlChannel(self, didFailWith: .peerClosed) }
                return
            }

            self.receiveNext()
        }
    }

    /// Pulls every complete message out of the buffer. Returns false when the
    /// stream is unrecoverable and the connection has been torn down.
    private func drainMessages() -> Bool {
        while receiveBuffer.count >= ProtocolVersion.controlHeaderBytes {
            guard let header = ControlHeader.decode(receiveBuffer) else {
                // Wrong magic, unsupported version, unknown type, or an absurd
                // payload length. A byte stream cannot be resynchronized after
                // this, so the connection has to end.
                failMalformed()
                return false
            }

            let needed = ProtocolVersion.controlHeaderBytes + Int(header.payloadLength)
            guard receiveBuffer.count >= needed else { return true }  // wait for more

            let payload = Array(receiveBuffer[ProtocolVersion.controlHeaderBytes..<needed])
            receiveBuffer.removeFirst(needed)
            messagesReceived &+= 1

            let message = ControlMessage(header: header, payload: payload)
            Task { @MainActor in self.delegate?.controlChannel(self, didReceive: message) }
        }
        return true
    }

    private func failMalformed() {
        isConnected = false
        connection.cancel()
        Task { @MainActor in self.delegate?.controlChannel(self, didFailWith: .malformedMessage) }
    }
}
