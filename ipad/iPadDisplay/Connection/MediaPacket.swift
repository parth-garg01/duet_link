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

final class FrameReassembler {
    private struct Partial {
        var captureUs: UInt64
        var keyframe: Bool
        var fragmentCount: Int
        var fragmentsPresent: Int
        var fragments: [[UInt8]?]
    }

    private let windowFrames: Int
    private var pending: [UInt32: Partial] = [:]
    private var lastCompletedFrameID: UInt32 = 0
    private var haveCompleted = false
    private(set) var stats = ReassemblerStats()

    init(windowFrames: Int = 4) {
        self.windowFrames = max(1, windowFrames)
    }

    var pendingFrameCount: Int { pending.count }

    /// Frame ids wrap. Comparing them as plain integers would read the wrap as
    /// a jump backwards by four billion.
    private func isNewer(_ a: UInt32, than b: UInt32) -> Bool {
        Int32(bitPattern: a &- b) > 0
    }

    func reset() {
        pending.removeAll()
        lastCompletedFrameID = 0
        haveCompleted = false
    }

    func push(datagram: [UInt8], expectedToken: UInt32) -> CompletedFrame? {
        guard let header = MediaHeader.decode(datagram), header.type == .videoFragment else {
            stats.fragmentsRejected += 1
            return nil
        }

        // A datagram without the session token is stale traffic from a previous
        // session or another host on the network. Either way it is not ours.
        guard header.mediaToken == expectedToken else {
            stats.fragmentsRejected += 1
            return nil
        }

        // Already delivered this frame, so late fragments for it are noise.
        if haveCompleted && !isNewer(header.frameID, than: lastCompletedFrameID) {
            stats.fragmentsDuplicate += 1
            return nil
        }

        stats.fragmentsReceived += 1

        let payload = Array(datagram[ProtocolVersion.mediaHeaderBytes...])
        guard !payload.isEmpty else {
            stats.fragmentsRejected += 1
            return nil
        }

        var partial = pending[header.frameID] ?? Partial(
            captureUs: header.captureUs,
            keyframe: header.flags.contains(.keyframe),
            fragmentCount: Int(header.fragmentCount),
            fragmentsPresent: 0,
            fragments: Array(repeating: nil, count: Int(header.fragmentCount)))

        // A peer that changes its mind about the fragment count mid frame is
        // either buggy or hostile. Drop the frame rather than mix two layouts.
        guard partial.fragmentCount == Int(header.fragmentCount) else {
            pending.removeValue(forKey: header.frameID)
            stats.fragmentsRejected += 1
            return nil
        }

        guard partial.fragments[Int(header.fragmentIndex)] == nil else {
            stats.fragmentsDuplicate += 1
            return nil
        }

        partial.fragments[Int(header.fragmentIndex)] = payload
        partial.fragmentsPresent += 1

        guard partial.fragmentsPresent == partial.fragmentCount else {
            pending[header.frameID] = partial
            evictOldFrames(newest: header.frameID)
            return nil
        }

        var assembled: [UInt8] = []
        assembled.reserveCapacity(partial.fragments.reduce(0) { $0 + ($1?.count ?? 0) })
        for fragment in partial.fragments {
            guard let fragment else {
                pending.removeValue(forKey: header.frameID)
                stats.fragmentsRejected += 1
                return nil
            }
            assembled.append(contentsOf: fragment)
        }

        guard assembled.count <= ProtocolVersion.maxEncodedFrameBytes else {
            pending.removeValue(forKey: header.frameID)
            stats.fragmentsRejected += 1
            return nil
        }

        pending.removeValue(forKey: header.frameID)
        lastCompletedFrameID = header.frameID
        haveCompleted = true
        stats.framesCompleted += 1

        // Every partial older than the frame just delivered is now unusable.
        for key in pending.keys where !isNewer(key, than: lastCompletedFrameID) {
            pending.removeValue(forKey: key)
            stats.framesAbandoned += 1
        }
        evictOldFrames(newest: header.frameID)

        return CompletedFrame(frameID: header.frameID,
                              captureUs: partial.captureUs,
                              keyframe: partial.keyframe,
                              data: assembled)
    }

    /// Drops partials that fell out of the window. Waiting longer would only
    /// add latency, and this is what keeps the buffer bounded.
    private func evictOldFrames(newest: UInt32) {
        while pending.count > windowFrames {
            guard var oldest = pending.keys.first else { return }
            for key in pending.keys where isNewer(oldest, than: key) { oldest = key }
            if oldest == newest { return }
            pending.removeValue(forKey: oldest)
            stats.framesAbandoned += 1
        }
    }
}

/// Loss and pacing feedback sent back to the host on the media socket.
struct MediaFeedback {
    var lastFrameID: UInt32
    var framesReceived: UInt32
    var framesIncomplete: UInt32
    var packetsLost: UInt32
    var jitterUs: UInt32
    var clientTimeUs: UInt64

    func encodedDatagram(mediaToken: UInt32) -> Data {
        var payload = ByteWriter()
        payload.writeU32(lastFrameID)
        payload.writeU32(framesReceived)
        payload.writeU32(framesIncomplete)
        payload.writeU32(packetsLost)
        payload.writeU32(jitterUs)
        payload.writeU64(clientTimeUs)

        var datagram = [UInt8](repeating: 0, count: ProtocolVersion.mediaHeaderBytes)
        func putU16(_ offset: Int, _ value: UInt16) {
            datagram[offset] = UInt8(value & 0xFF)
            datagram[offset + 1] = UInt8((value >> 8) & 0xFF)
        }
        func putU32(_ offset: Int, _ value: UInt32) {
            for i in 0..<4 { datagram[offset + i] = UInt8((value >> (i * 8)) & 0xFF) }
        }

        putU32(0, ProtocolVersion.mediaMagic)
        putU16(4, ProtocolVersion.current)
        putU16(6, MediaType.feedback.rawValue)
        putU32(8, mediaToken)
        putU32(12, lastFrameID)
        putU16(24, 0)  // fragment index
        putU16(26, 1)  // fragment count
        putU16(28, UInt16(payload.bytes.count))

        datagram.append(contentsOf: payload.bytes)
        return Data(datagram)
    }
}
