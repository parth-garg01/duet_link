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
