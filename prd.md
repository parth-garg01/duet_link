# iPadDisplay — Product Requirements & Engineering Plan

**Project:** iPadDisplay  
**Document:** Product Requirements Document  
**Version:** 1.0  
**Status:** Development Specification  
**Target platforms:** Windows 10/11 + iPadOS  
**Primary transport:** Local Wi-Fi  
**Internet:** Not required

---

## 1. Product Vision

iPadDisplay turns an iPad Pro into a low-latency secondary display for a Windows laptop.

The product must behave like a real Windows extended display rather than a simple screen-mirroring application. Windows should create a virtual monitor, allowing users to move application windows between the laptop display and the iPad using the normal Windows desktop.

Core experience:

```text
Windows Laptop
    |
    | Virtual Display Driver
    v
Virtual Display 2
    |
    | Capture -> Encode -> Transport
    v
Local Wi-Fi
    |
    v
iPad Pro
    |
    v
Decode -> Metal -> Display
```

When the iPad app disconnects or closes, the Windows virtual display should be removed automatically.

---

# 2. Product Goals

## Primary goals

1. Create a genuine Windows virtual secondary display.
2. Display that virtual monitor on an iPad Pro.
3. Operate entirely over a local network without internet.
4. Target 60 FPS.
5. Target <30 ms end-to-end display latency, with <20 ms as a stretch goal.
6. Automatically create the virtual display when an iPad session starts.
7. Automatically remove the virtual display when the iPad disconnects.
8. Support normal Windows window dragging onto the iPad.
9. Build the display pipeline using hardware-accelerated encoding/decoding where available.
10. Provide diagnostics for connection quality, FPS, latency, dropped frames, resolution, and bandwidth.

## Secondary goals

1. Touch input support.
2. Mouse interaction.
3. Apple Pencil support where technically feasible.
4. Multiple resolution profiles.
5. Portrait and landscape orientation.
6. Automatic quality adaptation.
7. Optional USB transport in a later phase.

---

# 3. Non-Goals for v1

The first production milestone must NOT attempt to:

- Support macOS.
- Support Android.
- Support Linux.
- Stream through the public internet.
- Provide cloud accounts.
- Provide remote desktop access.
- Synchronize files.
- Implement file sharing.
- Support multiple iPads simultaneously.
- Implement Apple Pencil before the display pipeline is stable.
- Optimize for every possible Windows GPU before the MVP works.

---

# 4. Success Criteria

The MVP is considered successful when all of the following are true:

- Windows recognizes the iPad session as a second display.
- A user can set Windows to "Extend these displays".
- A window can be dragged from Display 1 to Display 2.
- The window appears on the iPad.
- The iPad receives the display without internet access.
- The iPad maintains approximately 60 FPS under normal conditions.
- Closing the iPad app causes the virtual display to disappear.
- Reopening the iPad app can establish a new session.
- The system does not continuously grow memory usage during a long session.
- A basic 30+ minute stability test completes without crashes.
- The system reports meaningful diagnostics when something fails.

---

# 5. High-Level Architecture

```text
                         WINDOWS
┌─────────────────────────────────────────────────────┐
│                                                     │
│  ┌──────────────┐       ┌────────────────────────┐  │
│  │ Windows UI   │──────▶│ Session Controller     │  │
│  └──────────────┘       └───────────┬────────────┘  │
│                                     │               │
│                          ┌──────────▼──────────┐    │
│                          │ Indirect Display    │    │
│                          │ Driver / IddCx      │    │
│                          └──────────┬──────────┘    │
│                                     │               │
│                          ┌──────────▼──────────┐    │
│                          │ Frame Acquisition   │    │
│                          └──────────┬──────────┘    │
│                                     │               │
│                          ┌──────────▼──────────┐    │
│                          │ Hardware Encoder    │    │
│                          │ H.264 / H.265       │    │
│                          └──────────┬──────────┘    │
│                                     │               │
│                          ┌──────────▼──────────┐    │
│                          │ Low-Latency         │    │
│                          │ Transport           │    │
│                          └──────────┬──────────┘    │
└─────────────────────────────────────┼───────────────┘
                                      │
                                LOCAL WI-FI
                                      │
┌─────────────────────────────────────┼───────────────┐
│                                     │               │
│                         ┌───────────▼────────────┐  │
│                         │ Session / Protocol     │  │
│                         │ Handler                │  │
│                         └───────────┬────────────┘  │
│                                     │               │
│                         ┌───────────▼────────────┐  │
│                         │ Hardware Decoder       │  │
│                         │ VideoToolbox           │  │
│                         └───────────┬────────────┘  │
│                                     │               │
│                         ┌───────────▼────────────┐  │
│                         │ Metal Renderer         │  │
│                         └───────────┬────────────┘  │
│                                     │               │
│                                  iPad Pro            │
└─────────────────────────────────────────────────────┘
```

---

# 6. Technology Stack

## Windows

### Core language

**C++**

Reason:
- Required ecosystem for Windows display-driver work.
- Direct access to Windows graphics APIs.
- Direct3D integration.
- Low-level networking/control.
- Suitable for performance-critical components.

### Optional supporting language

**C#/.NET**

Use only for:
- Windows configuration UI.
- Installer/bootstrapper.
- Non-performance-critical management tooling.

The display pipeline itself should remain native.

### Windows display

- Windows Indirect Display Driver Model
- IddCx
- Windows Driver Kit (WDK)

### Graphics

- Direct3D 11 initially
- Direct3D 12 may be evaluated later
- DXGI

### Video encoding

Primary:

- Windows Media Foundation
- Hardware H.264/H.265 encoders where available

GPU-specific acceleration may include:

- Intel Quick Sync
- NVIDIA NVENC
- AMD hardware encoding

### Networking

Initial transport should be designed around low latency.

Evaluate:

- UDP
- QUIC
- A custom UDP-based transport

Do NOT build the main video pipeline around ordinary HTTP requests.

---

## iPadOS

### Language

**Swift**

### UI

**SwiftUI**

Use UIKit only when required by platform APIs.

### Rendering

**Metal**

The video rendering surface should be Metal-based rather than relying on a web view.

### Hardware video decoding

**VideoToolbox**

Use hardware-accelerated decoding where supported.

### Networking

Native Apple networking APIs:

- Network.framework
- NWConnection
- NWListener
- Bonjour/mDNS discovery

---

## Protocol

The protocol must be versioned from the beginning.

Example:

```text
Protocol Version: 1
Session ID: UUID
Display ID: UUID
```

Messages should be separated into:

```text
CONTROL
VIDEO
INPUT
TELEMETRY
```

Example control messages:

```text
HELLO
CAPABILITIES
AUTH
DISPLAY_CONFIG
START_STREAM
STOP_STREAM
PING
PONG
DISCONNECT
```

---

# 7. Security Requirements

Even though the product operates locally, it must not blindly trust any device on the LAN.

Minimum requirements:

1. Pairing confirmation.
2. Session-specific credentials or keys.
3. Reject unknown clients unless explicitly allowed.
4. Validate all packet/message lengths.
5. Validate protocol versions.
6. Never trust client-provided resolution or buffer sizes.
7. Prevent malformed packets from crashing the application.
8. Do not expose unnecessary network services.
9. Session credentials must expire when appropriate.
10. Do not transmit data to cloud services.

Future:

- End-to-end encrypted video transport.
- Persistent trusted-device pairing.
- Device management.

---

# 8. Development Phases

## Phase 0 — Repository and Architecture Foundation

### Objective

Create the project structure and development infrastructure before implementing the display system.

### Deliverables

```text
/windows
    /controller
    /driver
    /capture
    /encoder
    /transport

/ipad
    /App
    /Connection
    /Decoder
    /Renderer
    /Input

/protocol
/docs
/tests
/tools
```

### Tasks

- Initialize Git repository.
- Establish build systems.
- Establish coding standards.
- Establish logging system.
- Establish protocol versioning.
- Create architecture documentation.
- Create basic CI.
- Create development scripts.

### Exit criteria

Both Windows and iPad projects build successfully.

---

# Phase 1 — Windows Application Skeleton

### Objective

Build the Windows controller without virtual display functionality.

### Deliverables

- Windows application.
- System tray/background mode.
- Logging.
- Configuration.
- Local network listener.
- Session state machine.

### Session states

```text
DISCONNECTED
    ↓
DISCOVERING
    ↓
CONNECTING
    ↓
AUTHENTICATING
    ↓
CONNECTED
    ↓
STREAMING
    ↓
DISCONNECTING
```

### Exit criteria

Windows application can run continuously and maintain a clean session state.

---

# Phase 2 — iPad Application Skeleton

### Objective

Create the native iPad application.

### Deliverables

- SwiftUI application.
- Connection screen.
- Device discovery.
- Connection status.
- Settings screen.
- Diagnostics screen.

Example:

```text
┌──────────────────────────┐
│ iPadDisplay              │
│                          │
│ Windows Laptop           │
│ ● Connected              │
│                          │
│ 60 FPS                   │
│ 18 ms                    │
│ 42 Mbps                  │
│                          │
│ [ Disconnect ]           │
└──────────────────────────┘
```

### Exit criteria

iPad can discover and establish a basic control connection to Windows.

---

# Phase 3 — Local Discovery and Pairing

### Objective

Make connection automatic and reliable.

### Preferred mechanism

Bonjour/mDNS.

### Requirements

- Windows advertises service.
- iPad discovers service.
- User confirms pairing.
- Session is authenticated.
- Connection timeout is handled.
- Reconnection is supported.

### Sanity checks

Test:

- Same Wi-Fi.
- Laptop hotspot.
- No internet.
- Wrong device.
- Device disappears.
- Wi-Fi temporarily disconnects.
- iPad app backgrounds.
- iPad app terminates.

### Exit criteria

A stable local control connection exists without internet access.

---

# Phase 4 — Windows Virtual Display

### Objective

Create the actual Windows secondary monitor.

This is the most technically important phase.

### Technology

Windows Indirect Display Driver / IddCx.

### Requirements

- Create virtual display.
- Advertise supported resolutions.
- Advertise supported refresh rates.
- Start display when session begins.
- Stop display when session ends.
- Handle display mode changes.
- Handle orientation.
- Handle disconnect.

### Initial target modes

Start conservatively:

```text
1920 × 1080 @ 60 Hz
2560 × 1440 @ 60 Hz
```

Then evaluate higher native iPad resolutions.

### Exit criteria

Windows Display Settings recognizes the virtual monitor.

A test application can be dragged onto it even before streaming is implemented.

---

# Phase 5 — Frame Acquisition

### Objective

Capture frames generated for the virtual display.

### Requirements

- GPU-aware frame acquisition.
- Avoid unnecessary CPU copies.
- Avoid blocking the Windows rendering path.
- Maintain frame timestamps.
- Detect dropped frames.
- Maintain bounded buffers.

### Critical principle

Never allow the capture queue to grow indefinitely.

Preferred behavior:

```text
NEW FRAME
   ↓
Replace stale frame
```

rather than:

```text
Frame 1
Frame 2
Frame 3
...
Frame 500
```

The system prioritizes current frames.

### Exit criteria

Frames from the virtual display can be measured and inspected independently of networking.

---

# Phase 6 — Hardware Encoding

### Objective

Encode the display efficiently.

### Initial codec

**H.264**

Reason:
- Broad hardware support.
- Good iPad support.
- Easier MVP.

### Future codec

**H.265/HEVC**

Potentially lower bandwidth at similar quality.

### Requirements

- Hardware encoder where available.
- Configurable bitrate.
- Low-latency encoding mode.
- Keyframe support.
- Frame timestamps.
- Adaptive bitrate capability.

### Exit criteria

Windows can encode the virtual display continuously without unacceptable CPU usage.

---

# Phase 7 — iPad Hardware Decoding

### Objective

Decode the Windows stream efficiently.

### Technology

VideoToolbox.

### Requirements

- H.264 decoding.
- Hardware acceleration.
- Frame timestamp handling.
- Decoder recovery after packet loss.
- Keyframe request handling.

### Exit criteria

iPad can display a synthetic test stream at 60 FPS.

---

# Phase 8 — Metal Rendering

### Objective

Render decoded frames directly to the iPad display.

### Technology

Metal.

### Requirements

- Full-screen rendering.
- Correct aspect ratio.
- Retina/high-DPI support.
- Landscape/portrait support.
- Frame pacing.
- No unnecessary copies.

### Exit criteria

A Windows-generated test stream appears smoothly on the iPad.

---

# Phase 9 — End-to-End Display Pipeline

### Objective

Connect all previous components.

```text
Windows Virtual Display
        ↓
Frame Capture
        ↓
Hardware Encoder
        ↓
Network
        ↓
iPad Decoder
        ↓
Metal
        ↓
iPad Display
```

### MVP acceptance test

1. Connect iPad.
2. Windows creates Display 2.
3. Open Notepad.
4. Drag Notepad to Display 2.
5. Notepad appears on iPad.
6. Move the window around.
7. Observe smooth rendering.
8. Close iPad app.
9. Display 2 disappears.

---

# Phase 10 — Latency Optimization

### Target

```text
Excellent: <20 ms
Target:    <30 ms
Acceptable MVP: <50 ms
Poor:      >100 ms
```

Measure each component independently:

```text
Capture latency
Encoder latency
Network latency
Decoder latency
Render latency
End-to-end latency
```

### Optimization rules

- Avoid unnecessary CPU/GPU copies.
- Prefer hardware encoding.
- Prefer hardware decoding.
- Use bounded buffers.
- Drop stale frames.
- Avoid synchronous blocking.
- Minimize keyframe frequency while retaining recovery.
- Measure rather than guess.

---

# Phase 11 — Adaptive Quality

The application should dynamically respond to network conditions.

Monitor:

- RTT
- packet loss
- bandwidth
- FPS
- decode time
- encode time
- queue depth

Possible adaptive controls:

```text
Resolution
Bitrate
Frame rate
Codec
```

Example:

```text
Excellent network
→ 1440p / 60 FPS / high bitrate

Poor network
→ 1080p / 60 FPS / reduced bitrate

Very poor network
→ 1080p / 30 FPS
```

---

# Phase 12 — Input

After the display pipeline is stable, implement:

1. Mouse input.
2. Touch input.
3. Keyboard input.
4. Apple Pencil.

Input architecture:

```text
iPad
   ↓
Input Event
   ↓
Protocol
   ↓
Windows
   ↓
Input Injection / Display Input Layer
```

Input must never block video rendering.

---

# Phase 13 — Production Hardening

### Requirements

- Crash recovery.
- Automatic reconnection.
- Driver cleanup.
- Session cleanup.
- Resource cleanup.
- Logging.
- Diagnostics.
- Installer.
- Uninstaller.
- Driver installation/removal.
- Windows startup option.
- Version compatibility checks.

---

# 9. Sanity Checks

The AI coding agent must perform sanity checks continuously rather than waiting until the end.

## Build sanity

After meaningful changes:

- Windows project compiles.
- iPad project compiles.
- No new compiler warnings where avoidable.
- Protocol definitions remain synchronized.

---

## Runtime sanity

Every major milestone must verify:

- No crash.
- No memory leak.
- No runaway CPU usage.
- No runaway GPU usage.
- No unbounded queues.
- No thread deadlocks.
- Clean shutdown.

---

## Network sanity

Test:

- Internet unavailable.
- Same Wi-Fi.
- Laptop hotspot.
- High latency.
- Packet loss.
- Temporary Wi-Fi loss.
- iPad disconnect.
- Windows disconnect.
- Wrong client.
- Duplicate connection.

---

## Display sanity

Test:

- 1080p.
- 1440p.
- 60 Hz.
- Landscape.
- Portrait.
- Display reconnect.
- Windows sleep/wake.
- Lock/unlock.
- Resolution change.
- Display settings changes.

---

## Lifecycle sanity

Test this exact sequence repeatedly:

```text
Start Windows app
        ↓
Open iPad app
        ↓
Connect
        ↓
Create virtual display
        ↓
Stream
        ↓
Close iPad app
        ↓
Virtual display removed
        ↓
Open iPad app again
        ↓
Reconnect
```

Repeat at least 20 times during MVP testing.

---

## Long-running sanity test

Run:

```text
Connected
Streaming
60 FPS
30–60 minutes
```

Monitor:

- RAM
- VRAM
- CPU
- GPU
- FPS
- dropped frames
- network bandwidth
- queue size

The system must not continuously increase resource consumption.

---

# 10. Diagnostics

The application should expose:

```text
Connection
──────────────
Device: iPad Pro
Transport: Wi-Fi
Signal: Good
RTT: 4 ms

Display
──────────────
Resolution: 2560×1440
Refresh: 60 Hz
FPS: 59.8

Video
──────────────
Codec: H.264
Bitrate: 45 Mbps
Encoder: Hardware
Decoder: Hardware

Latency
──────────────
Capture: 2 ms
Encode: 4 ms
Network: 4 ms
Decode: 3 ms
Render: 2 ms
Total: 15 ms
```

---

# 11. Logging

Use structured logging.

Every session should have:

```text
Session ID
Device ID
Start time
End time
Resolution
Codec
Bitrate
FPS
Errors
Disconnect reason
```

Log levels:

```text
TRACE
DEBUG
INFO
WARN
ERROR
FATAL
```

Never log:

- passwords
- private keys
- authentication secrets
- unnecessary personal information

---

# 12. Error Handling

Errors should be actionable.

Bad:

```text
Connection failed.
```

Better:

```text
Unable to connect to iPad.

Possible causes:
- iPad is not on the same local network.
- iPadDisplay is not running.
- Windows Firewall blocked the connection.

Check your local network and try again.
```

---

# 13. Windows Firewall

The application should detect whether required local network access is blocked.

The installer/setup flow should clearly explain any required Windows Firewall rule.
