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
