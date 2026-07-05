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
