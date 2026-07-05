// Media datagram parsing and frame reassembly.
//
// Mirrors protocol/src/media_packet.cpp. UDP gives no ordering and no delivery
// guarantee, so every fragment carries enough context to be reassembled or
// discarded on its own.
//
// The reassembler deliberately gives up on old partial frames rather than
// waiting for them. A frame that arrives after the ones following it have
// already been shown is worth less than the latency spent waiting for it.

import Foundation

enum MediaType: UInt16 {
    case videoFragment = 1
    case inputEvent = 2
    case feedback = 3
}

struct MediaFlags: OptionSet {
    let rawValue: UInt8
    static let keyframe = MediaFlags(rawValue: 1 << 0)
    static let frameStart = MediaFlags(rawValue: 1 << 1)
    static let frameEnd = MediaFlags(rawValue: 1 << 2)
    static let parameterSets = MediaFlags(rawValue: 1 << 3)
}

struct MediaHeader {
    var type: MediaType
    var mediaToken: UInt32
    var frameID: UInt32
    var captureUs: UInt64
    var fragmentIndex: UInt16
    var fragmentCount: UInt16
    var payloadLength: UInt16
    var flags: MediaFlags

    /// Validates magic, version, type, fragment bounds, and the declared
    /// payload length against the datagram that actually arrived. Anything
    /// inconsistent is refused before it can drive an allocation.
    static func decode(_ data: [UInt8]) -> MediaHeader? {
        guard data.count >= ProtocolVersion.mediaHeaderBytes else { return nil }

        func u16(_ offset: Int) -> UInt16 {
            UInt16(data[offset]) | (UInt16(data[offset + 1]) << 8)
        }
        func u32(_ offset: Int) -> UInt32 {
            var value: UInt32 = 0
            for i in 0..<4 { value |= UInt32(data[offset + i]) << (i * 8) }
            return value
        }
        func u64(_ offset: Int) -> UInt64 {
            var value: UInt64 = 0
            for i in 0..<8 { value |= UInt64(data[offset + i]) << (i * 8) }
            return value
        }

        guard u32(0) == ProtocolVersion.mediaMagic else { return nil }

        let version = u16(4)
        guard version >= ProtocolVersion.minimumSupported,
              version <= ProtocolVersion.current else { return nil }

        guard let type = MediaType(rawValue: u16(6)) else { return nil }

        let fragmentIndex = u16(24)
        let fragmentCount = u16(26)
        let payloadLength = u16(28)

        guard fragmentCount > 0,
              Int(fragmentCount) <= ProtocolVersion.maxFragmentsPerFrame,
              fragmentIndex < fragmentCount,
              Int(payloadLength) <= ProtocolVersion.maxMediaPayloadBytes,
              // Trusting the length field over the datagram size is exactly
              // how a reader walks off the end of a buffer.
              data.count == ProtocolVersion.mediaHeaderBytes + Int(payloadLength)
        else { return nil }

        return MediaHeader(type: type,
                           mediaToken: u32(8),
                           frameID: u32(12),
                           captureUs: u64(16),
                           fragmentIndex: fragmentIndex,
                           fragmentCount: fragmentCount,
                           payloadLength: payloadLength,
                           flags: MediaFlags(rawValue: data[30]))
    }
}

struct CompletedFrame {
    var frameID: UInt32
    var captureUs: UInt64
    var keyframe: Bool
    var data: [UInt8]
}

struct ReassemblerStats {
    var framesCompleted: UInt64 = 0
    var framesAbandoned: UInt64 = 0
    var fragmentsReceived: UInt64 = 0
    var fragmentsDuplicate: UInt64 = 0
    var fragmentsRejected: UInt64 = 0
}
