# Architecture

## The mental model

Windows has another monitor. This project carries its pixels to where the panel
actually is.

That framing is not decoration. It decides how failures are handled: if the
virtual display cannot be created there is nothing to transport, and the session
fails with that reason rather than falling back to something that looks similar.
A screenshot of the primary display shown on the iPad would satisfy a demo and
fail the product.

## The whole path

```
Windows compositor
      |  renders for the virtual monitor exactly as for a physical one
      v
IddCx driver                      windows/driver
      |  IddCxSwapChainReleaseAndAcquireBuffer
      |  copies into a named shared texture, GPU to GPU
      v
IddcxFrameSource                  windows/capture
      |  opens that texture by name, keyed mutex handshake
      v
LatestSlot (one frame deep)       windows/common
      |  newest frame wins, drops are counted
      v
MfH264Encoder                     windows/encoder
      |  hardware H.264, no B-frames, CBR, low latency mode
      v
MediaSender                       windows/transport
      |  fragments to fit the MTU, paces, UDP
      v
   local Wi-Fi
      |
      v
MediaChannel                      ipad/Connection
      |  validates, reassembles, abandons stale partials
      v
VideoToolboxDecoder               ipad/Decoder
      |  hardware H.264 to NV12 in an IOSurface
      v
MetalVideoRenderer                ipad/Renderer
      |  wraps the IOSurface as Metal textures, converts in the shader
      v
   the iPad panel
```

Alongside that, a TCP control channel carries the handshake, pairing,
authentication, display negotiation, pings and telemetry. It is separate on
purpose: control messages need reliability and ordering, and video needs
neither, so forcing them down one connection would make video wait behind
control retransmissions.
