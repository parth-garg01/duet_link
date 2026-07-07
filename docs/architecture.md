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

## Components and why the boundaries are where they are

### protocol

Portable C++ with no Windows headers, so it and its tests build and run
anywhere. The Swift mirror in `ipad/Connection/ProtocolCodec.swift` describes
the same bytes.

Every limit lives in `version.h` so both ends agree on them, and every decode
validates before allocating. Geometry, codec ids and array counts are checked at
decode time rather than at use time, so an out of range value never reaches the
display or encoder layers at all.

### windows/common

Logging, configuration, monotonic timing, metrics, bounded buffers, and the
paired device store.

`LatestSlot` and `BoundedQueue` are here rather than in the pipeline because the
requirement that a queue never grows is a property of the whole system, and
having one implementation makes it checkable.

### windows/transport

Sockets, control message framing, UDP media transport, and an mDNS responder.

The mDNS responder exists because Windows has no general purpose one an
application can register a service with. It answers only for the records it
publishes and never caches or forwards, which keeps the attack surface of an
always listening multicast socket small.

### windows/capture

Three backends behind one interface:

| Backend | What it observes | When it is used |
|---|---|---|
| `iddcx` | the driver's own surface | preferred, lowest latency |
| `duplication` | the virtual display's DXGI output | driver present, shared surface unavailable |
| `synthetic` | nothing, it generates a pattern | development and diagnostics only |

The synthetic backend is never presented to a user as a display. It exists so
the encoder, transport, decoder and renderer could be built and measured before
the driver was signed, and so the non display stages can be measured in
isolation. It logs a warning every time it starts.

The duplication backend is a real capture of a real monitor, attached to the
DXGI output belonging to the virtual display. If no virtual display exists there
is no output to attach to and `Start` fails, which is the point.

### windows/encoder

An abstraction whose interface states the two latency properties rather than
leaving them to the implementation: no frame reordering, and one frame in for
one packet out.

The Media Foundation implementation reaches Quick Sync, NVENC and AMD encoding
through one code path. See [latency.md](latency.md) for why it runs its own
event thread.

### windows/controller

The session state machine, the virtual display lifecycle, the streaming
pipeline, adaptive quality, and diagnostics.

The state machine holds no sockets, threads or Windows types, which is what
makes it directly testable. It is the guarantee that a session cannot reach
`STREAMING` without having authenticated, and that is a security property rather
than a tidiness one.

### windows/driver

The IddCx indirect display driver. Built separately with the WDK. See
[windows/driver/README.md](../windows/driver/README.md).

### ipad

The SwiftUI client. See [ipad/README.md](../ipad/README.md).

## Session lifecycle

```
client connects
  handshake, version check          reject on mismatch with a specific message
  pairing or authentication         code on first contact, HMAC afterwards
  capabilities exchanged            what the iPad can actually display
  display configuration negotiated  intersected and clamped, never echoed
  virtual display created           Windows gains a monitor here
  pipeline started
  ... streaming, pings, telemetry, adaptive quality ...
client disconnects
  pipeline stopped
  virtual display removed
```

The last two steps matter most. The display must go away when the client does,
on every exit path: a clean disconnect, a Wi-Fi drop, a client crash, Ctrl+C, a
console window close, and a Windows shutdown. A display left behind survives the
process and the user has to remove it by hand.

Teardown order is pipeline first, then display. The other order would leave the
capture backend reading an output being torn down.

## Threading

| Thread | Owner | What it does |
|---|---|---|
| accept loop | `SessionController` | waits for a client, runs the session |
| capture | `StreamPipeline` | acquires frames, stores into the slot |
| encode | `StreamPipeline` | takes from the slot, submits to the encoder |
| encoder events | `MfH264Encoder` | services the MFT event queue |
| mDNS listener | `MdnsResponder` | answers discovery queries |
| swap chain | driver | pulls frames from IddCx |

Threads communicate through the bounded containers rather than shared mutable
state. The one place a lock is held across a call into another component is the
Direct3D immediate context, which is not thread safe and is guarded explicitly.

Callbacks never run under a lock held by the caller. The state machine
copies its callback, releases the mutex, then invokes it, because calling into
the controller while holding the state lock is how a deadlock gets built.

## Failure handling

The principle is that a failure should name what to try next.

Rather than "Connection failed", the host says which port could not be bound,
that another instance may be running, and that the firewall may have blocked it.
Rather than a silent absence of displays, it says the driver is not installed and
which script installs it. Rather than a generic decode error, the client says a
fragment was probably lost and asks for a keyframe.

Where a requirement genuinely cannot be met, the code says so and stops. The
paired device store refuses to write in plain text when the data protection API
is unavailable, because losing a pairing costs one re-pair while leaking one
costs the property the pairing exists to provide.
