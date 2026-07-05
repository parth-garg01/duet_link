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
