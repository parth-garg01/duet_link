# iPadDisplay

Turns an iPad Pro into a genuine second display for a Windows laptop over local
Wi-Fi. Windows creates a real virtual monitor, so you set "Extend these
displays" and drag windows onto the iPad the way you would with any other
monitor. No internet, no cloud account, no remote desktop.

The mental model throughout is a **display transport system**, not a remote
desktop app: Windows has another monitor, and this project carries its pixels to
where the panel actually is.

## Current state

| Component | State |
|---|---|
| Wire protocol | Complete, 47 tests passing |
| Windows host application | Complete, builds and runs |
| Discovery, pairing, authentication | Complete |
| Frame acquisition | Complete: IddCx, desktop duplication, synthetic |
| Hardware H.264 encoder | Complete, measured at 60 fps on real hardware |
| UDP transport | Complete, measured with zero loss over loopback |
| Adaptive quality | Complete |
| Indirect display driver | Written, needs the WDK to build and a signature |
| iPad client | Written, needs Xcode on macOS to build |

The honest summary: everything that can be compiled and measured on a Windows
machine has been, and the numbers are below. The two pieces that cannot be built
here are the driver, which needs the Windows Driver Kit, and the iPad app, which
needs Xcode. Both are complete source with build instructions.

## Measured performance

From `latency_probe`, 300 frames, AMD hardware H.264 encoder, synthetic source,
UDP over loopback:

| | 1080p60 | 1440p60 |
|---|---:|---:|
| Sustained frame rate | 60.0 fps | 60.1 fps |
| Capture to encoded | 10.21 ms | 14.45 ms |
| Fragment and send | 1.39 ms | 1.33 ms |
| **Host subtotal, mean** | **11.65 ms** | **15.83 ms** |
| Host subtotal, p95 | 16.96 ms | 23.50 ms |
| Frames dropped | 0 | 0 |
| Fragments rejected | 0 | 0 |

The host subtotal is capture timestamp to last byte handed to the socket. It
includes a system memory upload that the real capture path does not perform, so
the driver path should come in lower.

**Not measured here**: real display capture (needs the driver installed), real
Wi-Fi (loopback was used, so these are a floor rather than a prediction), and
decode and render (need an iPad). Against the 30 ms end to end target, the host
leaves roughly 18 ms at 1080p and 14 ms at 1440p for network, decode and render.

Reproduce with `build\bin\latency_probe.exe --1440p --frames 300`.

## Repository layout

```
protocol/           wire format, shared by both ends, portable C++
windows/
  common/           logging, config, timing, metrics, paired devices
  transport/        sockets, control framing, UDP media, mDNS responder
  capture/          frame acquisition, three backends
  encoder/          encoder abstraction, Media Foundation H.264
  controller/       session state machine, display lifecycle, pipeline, app
  driver/           IddCx indirect display driver, built separately
ipad/               SwiftUI client, built with Xcode
tests/              unit tests, five suites
tools/              latency probe and developer scripts
docs/               architecture, protocol, latency, testing, troubleshooting
```

## Building the Windows side

Needs CMake 3.20 or later and a C++17 compiler. The Windows SDK gives you the
full pipeline; without it the build still configures and reports which
components were compiled out rather than failing.

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure
```

Then check what the machine can actually do:

```powershell
.\build\bin\ipaddisplay-host.exe --check
```

That reports whether the display driver is installed, which capture backends
this build contains, every video encoder on the machine, the attached displays,
and which network address the iPad should be looking for.

## Running

```powershell
.\build\bin\ipaddisplay-host.exe
```

The host advertises itself over mDNS, waits for an iPad, shows a pairing code
the first time a device connects, creates the virtual display, and removes it
when the iPad disconnects. Ctrl+C shuts down cleanly and removes the display.

Useful flags:

| Flag | Effect |
|---|---|
| `--check` | print the system report and exit |
| `--diagnostics` | print the full diagnostics report every second |
| `--backend <name>` | `iddcx`, `duplication`, or `synthetic` |
| `--log-level <level>` | `trace` through `fatal` |
| `--list-devices` | list paired iPads |
| `--forget <id>` | remove a pairing |

## The driver

Nothing shows on the iPad without it, because there is no display to capture.
See [windows/driver/README.md](windows/driver/README.md) for building it with
the WDK, signing it, and installing it. The host detects its absence and says so
rather than claiming a display was created.

## The iPad app

See [ipad/README.md](ipad/README.md) for creating the Xcode project. The two
local network keys in `Info.plist` are not optional: without them iOS returns no
discovery results and gives no error.

## Security

Local network operation is not a reason to trust the local network.

- Pairing needs a code shown on the Windows screen and typed on the iPad, which
  proves the person holding the iPad can see the computer.
- Each paired device gets its own secret, and later sessions prove possession of
  it through an HMAC-SHA256 challenge, compared in constant time.
- Secrets are sealed with the Windows data protection API. If that is
  unavailable the store refuses to write rather than falling back to plain text.
- Every message length, array count, geometry and codec id is validated at
  decode time. Client supplied sizes are never trusted.
- A malformed message ends the connection rather than being worked around.
- Nothing is sent to any cloud service.

Encrypted video transport is future work and is not claimed to exist. See
[docs/security.md](docs/security.md).

## Documentation

- [docs/architecture.md](docs/architecture.md) - how the pieces fit and why
- [docs/protocol.md](docs/protocol.md) - the wire format
- [docs/latency.md](docs/latency.md) - where the milliseconds go, and measurements
- [docs/testing.md](docs/testing.md) - what is tested and what is not
- [docs/troubleshooting.md](docs/troubleshooting.md) - when it does not work
