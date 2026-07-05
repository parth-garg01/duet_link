// Metal presentation of decoded frames.
//
// The decoder hands back a CVPixelBuffer backed by an IOSurface. That surface is
// wrapped as Metal textures through CVMetalTextureCache, so the pixels are never
// copied: the same memory the hardware decoder wrote is what the GPU samples.
// Copying a 1440p frame per display refresh would cost several milliseconds and
// a great deal of memory bandwidth for no benefit.
//
// Frame pacing is deliberately simple. The renderer draws the newest frame it
// has whenever the display asks for one, and never queues. A queue would mean
// showing a frame that was already stale when it was queued.

import CoreVideo
import Foundation
import Metal
import MetalKit
import QuartzCore

struct RenderStats {
    var framesRendered: UInt64 = 0
    var framesSkipped: UInt64 = 0
    var lastRenderMicros: UInt64 = 0
    var averageRenderMs: Double = 0
    var renderedFps: Double = 0
}

final class MetalVideoRenderer: NSObject {
    private let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private var pipelineState: MTLRenderPipelineState?
    private var textureCache: CVMetalTextureCache?

    /// Holds only the newest frame. If the renderer falls behind, the right
    /// answer is to skip to the current frame, not to work through a backlog.
    private var pendingFrame: DecodedFrame?
    private let frameLock = NSLock()

    private var stats = RenderStats()
    private var renderTimeAccumulator: Double = 0
    private var frameRateWindowStart: CFTimeInterval = 0
    private var framesInWindow = 0

    /// Set once a frame has been presented, so the app can tell the difference
    /// between a connection that is working and one that is merely connected.
    private(set) var hasPresentedFrame = false

    var currentStats: RenderStats {
        frameLock.lock()
        defer { frameLock.unlock() }
        return stats
    }

    init?(device: MTLDevice? = MTLCreateSystemDefaultDevice()) {
        guard let device, let queue = device.makeCommandQueue() else { return nil }
        self.device = device
        self.commandQueue = queue
        super.init()

        guard buildPipeline(), buildTextureCache() else { return nil }
    }

    private func buildPipeline() -> Bool {
        guard let library = device.makeDefaultLibrary(),
              let vertexFunction = library.makeFunction(name: "fullscreen_vertex"),
              let fragmentFunction = library.makeFunction(name: "nv12_to_rgb_fragment")
        else { return false }

        let descriptor = MTLRenderPipelineDescriptor()
        descriptor.vertexFunction = vertexFunction
        descriptor.fragmentFunction = fragmentFunction
        descriptor.colorAttachments[0].pixelFormat = .bgra8Unorm

        pipelineState = try? device.makeRenderPipelineState(descriptor: descriptor)
        return pipelineState != nil
    }

    private func buildTextureCache() -> Bool {
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device, nil, &textureCache)
        return textureCache != nil
    }

    /// Called from the decoder. Replaces any frame not yet presented.
    func enqueue(frame: DecodedFrame) {
        frameLock.lock()
        if pendingFrame != nil { stats.framesSkipped &+= 1 }
        pendingFrame = frame
        frameLock.unlock()
    }

    func reset() {
        frameLock.lock()
        pendingFrame = nil
        hasPresentedFrame = false
        stats = RenderStats()
        frameLock.unlock()
        if let textureCache { CVMetalTextureCacheFlush(textureCache, 0) }
    }

    /// Wraps one plane of a pixel buffer as a Metal texture without copying.
    private func makeTexture(from pixelBuffer: CVPixelBuffer, planeIndex: Int,
                             pixelFormat: MTLPixelFormat) -> MTLTexture? {
        guard let textureCache else { return nil }

        let width = CVPixelBufferGetWidthOfPlane(pixelBuffer, planeIndex)
        let height = CVPixelBufferGetHeightOfPlane(pixelBuffer, planeIndex)

        var cvTexture: CVMetalTexture?
        let status = CVMetalTextureCacheCreateTextureFromImage(
            kCFAllocatorDefault, textureCache, pixelBuffer, nil,
            pixelFormat, width, height, planeIndex, &cvTexture)

        guard status == kCVReturnSuccess, let cvTexture else { return nil }
        return CVMetalTextureGetTexture(cvTexture)
    }

    func draw(in view: MTKView) {
        frameLock.lock()
        let frame = pendingFrame
        pendingFrame = nil
        frameLock.unlock()

        guard let frame,
              let pipelineState,
              let descriptor = view.currentRenderPassDescriptor,
              let drawable = view.currentDrawable,
              let commandBuffer = commandQueue.makeCommandBuffer()
        else { return }

        let renderStart = MonotonicClock.nowMicros()

        guard let pixelBuffer = frame.imageBuffer as CVPixelBuffer?,
              // Plane 0 is full resolution luma, plane 1 is half resolution
              // interleaved chroma. That is the NV12 layout the decoder was
              // asked for.
              let lumaTexture = makeTexture(from: pixelBuffer, planeIndex: 0, pixelFormat: .r8Unorm),
              let chromaTexture = makeTexture(from: pixelBuffer, planeIndex: 1, pixelFormat: .rg8Unorm),
              let encoder = commandBuffer.makeRenderCommandEncoder(descriptor: descriptor)
        else { return }

        encoder.setRenderPipelineState(pipelineState)
        encoder.setFragmentTexture(lumaTexture, index: 0)
        encoder.setFragmentTexture(chromaTexture, index: 1)
        encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        encoder.endEncoding()

        commandBuffer.present(drawable)
        commandBuffer.addCompletedHandler { [weak self] _ in
            guard let self else { return }
            let renderEnd = MonotonicClock.nowMicros()

            self.frameLock.lock()
            self.stats.framesRendered &+= 1
            self.stats.lastRenderMicros = renderEnd - renderStart
            // A running mean over a short window, so the reported figure tracks
            // the current state rather than the whole session.
            self.renderTimeAccumulator += (Double(renderEnd - renderStart) / 1000.0
                                           - self.renderTimeAccumulator) / 30.0
            self.stats.averageRenderMs = self.renderTimeAccumulator
            self.hasPresentedFrame = true
            self.frameLock.unlock()
        }
        commandBuffer.commit()

        updateFrameRate()
    }

    private func updateFrameRate() {
        let now = CACurrentMediaTime()
        if frameRateWindowStart == 0 { frameRateWindowStart = now }
        framesInWindow += 1

        let elapsed = now - frameRateWindowStart
        if elapsed >= 1.0 {
            frameLock.lock()
            stats.renderedFps = Double(framesInWindow) / elapsed
            frameLock.unlock()
            frameRateWindowStart = now
            framesInWindow = 0
        }
    }
}
