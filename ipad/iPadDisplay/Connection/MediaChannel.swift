// Video receive path over UDP.
//
// Listens on the media port, validates and reassembles fragments, and hands
// complete frames to the decoder. Nothing is ever retransmitted: by the time a
// lost packet could be recovered the frame it belongs to is stale, and the next
// keyframe repairs the picture faster. What this does instead is notice loss
// promptly and ask for a keyframe.

import Foundation
import Network

@MainActor
protocol MediaChannelDelegate: AnyObject {
    func mediaChannel(_ channel: MediaChannel, didReceive frame: CompletedFrame)
    func mediaChannelNeedsKeyframe(_ channel: MediaChannel, lastGoodFrameID: UInt32)
    func mediaChannel(_ channel: MediaChannel, didFailWith message: String)
}

struct MediaChannelStats {
    var framesReceived: UInt32 = 0
    var framesIncomplete: UInt32 = 0
    var datagramsReceived: UInt64 = 0
    var datagramsRejected: UInt64 = 0
    var bytesReceived: UInt64 = 0
    var bytesPerSecond: UInt32 = 0
    var jitterUs: UInt32 = 0
}

final class MediaChannel {
    private var listener: NWListener?
    private var feedbackConnection: NWConnection?
    private let queue = DispatchQueue(label: "com.ipaddisplay.media")
    private let reassembler = FrameReassembler(windowFrames: 4)

    private var mediaToken: UInt32 = 0
    private var stats = MediaChannelStats()

    // Jitter is measured as the variation in inter arrival time, which is what
    // actually shows up as uneven playback.
    private var lastArrivalUs: UInt64 = 0
    private var lastInterArrivalUs: UInt64 = 0
    private var jitterAccumulatorUs: Double = 0

    private var throughputWindowStartUs: UInt64 = 0
    private var throughputBytesInWindow: UInt64 = 0

    private var lastCompletedFrameID: UInt32 = 0
    private var consecutiveIncompleteFrames = 0

    weak var delegate: MediaChannelDelegate?

    var currentStats: MediaChannelStats { stats }
    var localPort: UInt16 { listener?.port?.rawValue ?? 0 }

    func start(port: UInt16, mediaToken: UInt32) throws {
        stop()
        self.mediaToken = mediaToken
        reassembler.reset()
        stats = MediaChannelStats()

        let parameters = NWParameters.udp
        parameters.includePeerToPeer = false
        parameters.allowLocalEndpointReuse = true

        guard let nwPort = NWEndpoint.Port(rawValue: port) else {
            throw ControlChannelError.connectionFailed("invalid media port \(port)")
        }

        let newListener = try NWListener(using: parameters, on: nwPort)

        newListener.newConnectionHandler = { [weak self] connection in
            guard let self else { return }
            // The host sends from one socket, so the first connection is the
            // stream. Later ones are ignored rather than mixed in.
            connection.start(queue: self.queue)
            self.receive(on: connection)
        }

        newListener.stateUpdateHandler = { [weak self] state in
            guard let self else { return }
            if case .failed(let error) = state {
                Task { @MainActor in
                    self.delegate?.mediaChannel(
                        self,
                        didFailWith: "The video port could not be opened: \(error.localizedDescription)")
                }
            }
        }

        listener = newListener
        newListener.start(queue: queue)
    }

    func stop() {
        listener?.cancel()
        listener = nil
        feedbackConnection?.cancel()
        feedbackConnection = nil
    }

    private func receive(on connection: NWConnection) {
        // A media datagram is at most the header plus the payload cap. Reading
        // more than that would only accept something already invalid.
        let maximum = ProtocolVersion.mediaHeaderBytes + ProtocolVersion.maxMediaPayloadBytes

        connection.receiveMessage { [weak self] content, _, isComplete, error in
            guard let self else { return }

            if error != nil || isComplete {
                return
            }

            if let content, !content.isEmpty, content.count <= maximum {
                self.handle(datagram: [UInt8](content))
            } else if content != nil {
                self.stats.datagramsRejected &+= 1
            }

            self.receive(on: connection)
        }
    }

    private func handle(datagram: [UInt8]) {
        let now = MonotonicClock.nowMicros()
        stats.datagramsReceived &+= 1
        stats.bytesReceived &+= UInt64(datagram.count)

        updateJitter(arrivalUs: now)
        updateThroughput(now: now, bytes: UInt64(datagram.count))

        guard let frame = reassembler.push(datagram: datagram, expectedToken: mediaToken) else {
            stats.fragmentsRejectedSnapshot(reassembler.stats)
            return
        }

        stats.framesReceived &+= 1

        // A gap in frame ids means one or more frames never completed. The
        // decoder cannot repair a missing reference frame on its own, so a
        // keyframe is requested rather than waiting for the picture to recover.
        if lastCompletedFrameID != 0 && frame.frameID > lastCompletedFrameID + 1 {
            let missing = frame.frameID - lastCompletedFrameID - 1
            stats.framesIncomplete &+= missing
            consecutiveIncompleteFrames += 1

            if !frame.keyframe {
                let lastGood = lastCompletedFrameID
                Task { @MainActor in
                    self.delegate?.mediaChannelNeedsKeyframe(self, lastGoodFrameID: lastGood)
                }
            }
        } else {
            consecutiveIncompleteFrames = 0
        }

        lastCompletedFrameID = frame.frameID
        Task { @MainActor in self.delegate?.mediaChannel(self, didReceive: frame) }
    }

    private func updateJitter(arrivalUs: UInt64) {
        guard lastArrivalUs != 0 else {
            lastArrivalUs = arrivalUs
            return
        }
        let interArrival = arrivalUs - lastArrivalUs
        lastArrivalUs = arrivalUs

        if lastInterArrivalUs != 0 {
            let difference = interArrival > lastInterArrivalUs
                ? interArrival - lastInterArrivalUs
                : lastInterArrivalUs - interArrival
            // The smoothing factor from RFC 3550. It keeps a single late packet
            // from dominating the figure while still reacting within a second.
            jitterAccumulatorUs += (Double(difference) - jitterAccumulatorUs) / 16.0
            stats.jitterUs = UInt32(jitterAccumulatorUs)
        }
        lastInterArrivalUs = interArrival
    }

    private func updateThroughput(now: UInt64, bytes: UInt64) {
        if throughputWindowStartUs == 0 { throughputWindowStartUs = now }
        throughputBytesInWindow += bytes

        let elapsed = now - throughputWindowStartUs
        if elapsed >= 1_000_000 {
            stats.bytesPerSecond = UInt32(throughputBytesInWindow * 1_000_000 / elapsed)
            throughputWindowStartUs = now
            throughputBytesInWindow = 0
        }
    }

    /// Sends loss feedback back to the host on the media socket.
    func sendFeedback(to host: NWEndpoint) {
        let feedback = MediaFeedback(lastFrameID: lastCompletedFrameID,
                                     framesReceived: stats.framesReceived,
                                     framesIncomplete: stats.framesIncomplete,
                                     packetsLost: UInt32(stats.datagramsRejected),
                                     jitterUs: stats.jitterUs,
                                     clientTimeUs: MonotonicClock.nowMicros())

        if feedbackConnection == nil {
            let connection = NWConnection(to: host, using: .udp)
            connection.start(queue: queue)
            feedbackConnection = connection
        }
        feedbackConnection?.send(content: feedback.encodedDatagram(mediaToken: mediaToken),
                                 completion: .idempotent)
    }
}

private extension MediaChannelStats {
    mutating func fragmentsRejectedSnapshot(_ stats: ReassemblerStats) {
        datagramsRejected = stats.fragmentsRejected
    }
}

/// Monotonic microseconds. Uses the same clock family as the host, so the two
/// sides can be compared for jitter even though their origins differ.
enum MonotonicClock {
    private static let timebase: (numerator: UInt64, denominator: UInt64) = {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return (UInt64(info.numer), UInt64(info.denom))
    }()

    static func nowMicros() -> UInt64 {
        let ticks = mach_absolute_time()
        return ticks * timebase.numerator / timebase.denominator / 1000
    }
}
