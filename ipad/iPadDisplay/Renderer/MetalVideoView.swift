// SwiftUI wrapper around the Metal view that presents the stream.
//
// MTKView rather than a layer backed UIView, because MTKView already handles
// drawable resizing, display link scheduling and the pause and resume that
// happens when the app leaves the foreground.

import MetalKit
import SwiftUI

struct MetalVideoView: UIViewRepresentable {
    let renderer: MetalVideoRenderer
    let preferredFramesPerSecond: Int

    func makeCoordinator() -> Coordinator {
        Coordinator(renderer: renderer)
    }

    func makeUIView(context: Context) -> MTKView {
        let view = MTKView()
        view.device = MTLCreateSystemDefaultDevice()
        view.delegate = context.coordinator
        view.colorPixelFormat = .bgra8Unorm
        view.framebufferOnly = true

        // Drawing only when a frame has arrived would sound better but ties
        // presentation to network arrival time, which is jittery. Drawing on
        // the display's own cadence and always showing the newest frame gives
        // steadier pacing.
        view.isPaused = false
        view.enableSetNeedsDisplay = false
        view.preferredFramesPerSecond = preferredFramesPerSecond

        // The stream is opaque and fills the view, so there is nothing to blend
        // against. Saying so lets the compositor skip a blend pass per frame.
        view.isOpaque = true
        view.backgroundColor = .black
        view.layer.isOpaque = true

        return view
    }

    func updateUIView(_ view: MTKView, context: Context) {
        if view.preferredFramesPerSecond != preferredFramesPerSecond {
            view.preferredFramesPerSecond = preferredFramesPerSecond
        }
    }

    final class Coordinator: NSObject, MTKViewDelegate {
        private let renderer: MetalVideoRenderer

        init(renderer: MetalVideoRenderer) {
            self.renderer = renderer
        }

        func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
            // Nothing to do. The shader draws a full screen triangle, so a size
            // change needs no buffer or matrix update.
        }

        func draw(in view: MTKView) {
            renderer.draw(in: view)
        }
    }
}
