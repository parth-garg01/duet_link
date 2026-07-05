// Hardware H.264 decoding through VideoToolbox.
//
// The host sends an Annex B byte stream. VideoToolbox wants AVCC length
// prefixed samples plus a format description built from the SPS and PPS, so
// this converts between the two. That conversion is the fiddly part of using
// VideoToolbox and is where most decoder bugs live.
//
// Two settings matter for latency:
//
//   kVTDecodeFrame_EnableTemporalProcessing is left off, so the decoder emits
//   each frame as soon as it is decoded rather than reordering. The encoder
//   already sends no B-frames, so there is nothing to reorder.
//
//   RealTime is on, which tells VideoToolbox to prioritise latency over
//   throughput.
//
// Recovery after loss is explicit: a decode failure requests a keyframe rather
// than letting the picture stay broken until the next scheduled one.

import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

struct DecodedFrame {
    let imageBuffer: CVImageBuffer
    let frameID: UInt32
    let captureUs: UInt64
    let decodeStartUs: UInt64
    let decodeEndUs: UInt64

    var decodeMilliseconds: Double {
        Double(decodeEndUs - decodeStartUs) / 1000.0
    }
}

@MainActor
protocol VideoDecoderDelegate: AnyObject {
    func decoder(_ decoder: VideoToolboxDecoder, didDecode frame: DecodedFrame)
    func decoderNeedsKeyframe(_ decoder: VideoToolboxDecoder, reason: String)
}

final class VideoToolboxDecoder {
    private var session: VTDecompressionSession?
    private var formatDescription: CMFormatDescription?
    private var sps: [UInt8]?
    private var pps: [UInt8]?

    private var pendingFrameID: UInt32 = 0
    private var pendingCaptureUs: UInt64 = 0
    private var pendingDecodeStartUs: UInt64 = 0

    private(set) var framesDecoded: UInt64 = 0
    private(set) var decodeFailures: UInt64 = 0
    private(set) var isHardwareAccelerated = false

    weak var delegate: VideoDecoderDelegate?

    deinit {
        // Not on the main actor in deinit, so the session is torn down directly.
        if let session {
            VTDecompressionSessionWaitForAsynchronousFrames(session)
            VTDecompressionSessionInvalidate(session)
        }
    }

    func reset() {
        teardownSession()
        formatDescription = nil
        sps = nil
        pps = nil
    }

    /// Feeds one complete frame in Annex B form.
    func decode(frame: CompletedFrame) {
        let nalUnits = Self.splitAnnexB(frame.data)
        guard !nalUnits.isEmpty else { return }

        var videoNalUnits: [[UInt8]] = []
        var parameterSetsChanged = false

        for nal in nalUnits {
            guard let first = nal.first else { continue }
            let type = first & 0x1F

            switch type {
            case 7:  // SPS
                if sps != nal {
                    sps = nal
                    parameterSetsChanged = true
                }
            case 8:  // PPS
                if pps != nal {
                    pps = nal
                    parameterSetsChanged = true
                }
            case 1, 5:  // non-IDR and IDR slices
                videoNalUnits.append(nal)
            default:
                // SEI, access unit delimiters and the rest carry no picture
                // data and are dropped rather than passed to the decoder.
                break
            }
        }

        // A parameter set change means a new stream configuration, usually a
        // resolution change. The session has to be rebuilt around it.
        if parameterSetsChanged {
            teardownSession()
            if !buildFormatDescription() { return }
        }

        guard !videoNalUnits.isEmpty else { return }

        if session == nil {
            guard formatDescription != nil, createSession() else {
                Task { @MainActor in
                    self.delegate?.decoderNeedsKeyframe(self, reason: "waiting for parameter sets")
                }
                return
            }
        }

        guard let sampleBuffer = makeSampleBuffer(from: videoNalUnits) else {
            decodeFailures &+= 1
            return
        }

        pendingFrameID = frame.frameID
        pendingCaptureUs = frame.captureUs
        pendingDecodeStartUs = MonotonicClock.nowMicros()

        // Temporal processing is deliberately not enabled. The encoder sends no
        // B-frames, so there is no reordering to do, and asking for it would
        // only add a frame of buffering.
        var flags: VTDecodeFrameFlags = [._1xRealTimePlayback]
        var infoFlags = VTDecodeInfoFlags()

        let status = VTDecompressionSessionDecodeFrame(
            session!, sampleBuffer: sampleBuffer, flags: flags,
            frameRefcon: nil, infoFlagsOut: &infoFlags)

        if status != noErr {
            decodeFailures &+= 1
            // A failed decode leaves the reference chain broken. Only a
            // keyframe fixes that, so ask for one instead of hoping.
            handleDecodeFailure(status: status)
        }
        _ = flags
    }

    // MARK: - Session

    private func buildFormatDescription() -> Bool {
        guard let sps, let pps else { return false }

        var description: CMFormatDescription?
        let status = sps.withUnsafeBufferPointer { spsBuffer in
            pps.withUnsafeBufferPointer { ppsBuffer -> OSStatus in
                let pointers: [UnsafePointer<UInt8>] = [spsBuffer.baseAddress!, ppsBuffer.baseAddress!]
                let sizes: [Int] = [sps.count, pps.count]
                return pointers.withUnsafeBufferPointer { pointerBuffer in
                    sizes.withUnsafeBufferPointer { sizeBuffer in
                        CMVideoFormatDescriptionCreateFromH264ParameterSets(
                            allocator: kCFAllocatorDefault,
                            parameterSetCount: 2,
                            parameterSetPointers: pointerBuffer.baseAddress!,
                            parameterSetSizes: sizeBuffer.baseAddress!,
                            nalUnitHeaderLength: 4,
                            formatDescriptionOut: &description)
                    }
                }
            }
        }

        guard status == noErr, description != nil else { return false }
        formatDescription = description
        return true
    }

    private func createSession() -> Bool {
        guard let formatDescription else { return false }

        // NV12 output, which is what the Metal renderer samples directly. Asking
        // for BGRA here would make VideoToolbox convert on the way out and cost
        // a pass over every frame for nothing.
        let attributes: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String:
                Int(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
            kCVPixelBufferMetalCompatibilityKey as String: true,
            kCVPixelBufferIOSurfacePropertiesKey as String: [:] as CFDictionary,
        ]

        var callback = VTDecompressionOutputCallbackRecord(
            decompressionOutputCallback: { refcon, _, status, _, imageBuffer, _, _ in
                guard let refcon else { return }
                let decoder = Unmanaged<VideoToolboxDecoder>.fromOpaque(refcon)
                    .takeUnretainedValue()
                decoder.handleDecodedFrame(status: status, imageBuffer: imageBuffer)
            },
            decompressionOutputRefCon: Unmanaged.passUnretained(self).toOpaque())

        var newSession: VTDecompressionSession?
        let status = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: formatDescription,
            decoderSpecification: nil,
            imageBufferAttributes: attributes as CFDictionary,
            outputCallback: &callback,
            decompressionSessionOut: &newSession)

        guard status == noErr, let newSession else { return false }

        // Real time mode tells VideoToolbox to favour latency over throughput.
        VTSessionSetProperty(newSession, key: kVTDecompressionPropertyKey_RealTime,
                             value: kCFBooleanTrue)

        // Report whether hardware decoding was actually used rather than
        // assuming it. Software decode is a real possibility on older devices
        // and it changes both the frame rate and the battery cost.
        var usingHardware: CFTypeRef?
        if VTSessionCopyProperty(
            newSession,
            key: kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
            allocator: kCFAllocatorDefault, valueOut: &usingHardware) == noErr,
           let value = usingHardware as? Bool {
            isHardwareAccelerated = value
        }

        session = newSession
        return true
    }

    private func teardownSession() {
        guard let session else { return }
        VTDecompressionSessionWaitForAsynchronousFrames(session)
        VTDecompressionSessionInvalidate(session)
        self.session = nil
    }

    // MARK: - Callbacks

    private nonisolated func handleDecodedFrame(status: OSStatus, imageBuffer: CVImageBuffer?) {
        guard status == noErr, let imageBuffer else {
            handleDecodeFailure(status: status)
            return
        }

        let frame = DecodedFrame(imageBuffer: imageBuffer,
                                 frameID: pendingFrameID,
                                 captureUs: pendingCaptureUs,
                                 decodeStartUs: pendingDecodeStartUs,
                                 decodeEndUs: MonotonicClock.nowMicros())
        framesDecoded &+= 1
        Task { @MainActor in self.delegate?.decoder(self, didDecode: frame) }
    }

    private nonisolated func handleDecodeFailure(status: OSStatus) {
        decodeFailures &+= 1
        let reason: String
        switch status {
        case kVTVideoDecoderMalfunctionErr:
            reason = "the decoder malfunctioned"
        case kVTVideoDecoderBadDataErr:
            reason = "the frame data was not decodable, most likely a lost fragment"
        case kVTInvalidSessionErr:
            reason = "the decode session became invalid"
        default:
            reason = "decode failed with status \(status)"
        }
        Task { @MainActor in self.delegate?.decoderNeedsKeyframe(self, reason: reason) }
    }

    // MARK: - Annex B handling

    /// Splits an Annex B byte stream into NAL units, dropping the start codes.
    static func splitAnnexB(_ data: [UInt8]) -> [[UInt8]] {
        var units: [[UInt8]] = []
        var index = 0
        var unitStart = -1

        while index + 2 < data.count {
            let isThreeByte = data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1
            let isFourByte = index + 3 < data.count && data[index] == 0 && data[index + 1] == 0
                && data[index + 2] == 0 && data[index + 3] == 1

            if isThreeByte || isFourByte {
                if unitStart >= 0 && index > unitStart {
                    units.append(Array(data[unitStart..<index]))
                }
                index += isFourByte ? 4 : 3
                unitStart = index
            } else {
                index += 1
            }
        }

        if unitStart >= 0 && unitStart < data.count {
            units.append(Array(data[unitStart...]))
        }
        return units
    }

    /// Builds a CMSampleBuffer from NAL units, converting Annex B start codes
    /// into the four byte length prefixes VideoToolbox expects.
    private func makeSampleBuffer(from nalUnits: [[UInt8]]) -> CMSampleBuffer? {
        guard let formatDescription else { return nil }

        var avcc: [UInt8] = []
        avcc.reserveCapacity(nalUnits.reduce(0) { $0 + $1.count + 4 })
        for unit in nalUnits {
            let length = UInt32(unit.count)
            avcc.append(UInt8((length >> 24) & 0xFF))
            avcc.append(UInt8((length >> 16) & 0xFF))
            avcc.append(UInt8((length >> 8) & 0xFF))
            avcc.append(UInt8(length & 0xFF))
            avcc.append(contentsOf: unit)
        }

        var blockBuffer: CMBlockBuffer?
        var status = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault, memoryBlock: nil, blockLength: avcc.count,
            blockAllocator: kCFAllocatorDefault, customBlockSource: nil,
            offsetToData: 0, dataLength: avcc.count, flags: 0, blockBufferOut: &blockBuffer)
        guard status == noErr, let blockBuffer else { return nil }

        status = CMBlockBufferReplaceDataBytes(with: avcc, blockBuffer: blockBuffer,
                                               offsetIntoDestination: 0,
                                               dataLength: avcc.count)
        guard status == noErr else { return nil }

        var sampleBuffer: CMSampleBuffer?
        var sampleSize = avcc.count
        status = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault, dataBuffer: blockBuffer,
            formatDescription: formatDescription, sampleCount: 1,
            sampleTimingEntryCount: 0, sampleTimingArray: nil,
            sampleSizeEntryCount: 1, sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer)
        guard status == noErr else { return nil }

        return sampleBuffer
    }
}
