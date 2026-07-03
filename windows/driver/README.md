# iPadDisplay indirect display driver

This is the component that makes Windows believe there is a second monitor.
Everything else in the project depends on it. Without it the host application
runs, the iPad connects and authenticates, and then the session ends with a
message saying no display could be created. That is deliberate: the alternative
would be to claim a monitor exists when it does not.

## What it does

The driver is a UMDF user mode driver built on IddCx, the Windows indirect
display driver model. When the controller creates a software device with the
hardware id `Root\iPadDisplay`, Windows loads this driver, the driver reports a
monitor, and Display Settings shows Display 2. From that point Windows
composites for the virtual display exactly as it does for a physical one, which
is why dragging a window onto it behaves normally.

Frames arrive through `IddCxSwapChainReleaseAndAcquireBuffer`. The driver copies
each one into a named shared Direct3D texture guarded by a keyed mutex, and
signals a named event. The host application opens that texture by name and
encodes it. The copy is GPU to GPU on the adapter Windows chose, so no frame
passes through system memory on this path.

## Why it is not in the CMake build

Two hard requirements, neither of which the rest of the project has:

1. **The Windows Driver Kit.** `iddcx.h`, `wdf.h` and the IddCx import library
   ship only with the WDK. They are not part of the Windows SDK.
2. **A driver build and a signature.** Windows will not load an unsigned driver.
   A driver is built with the WDK's MSBuild toolchain, packaged into a `.cat`
   catalogue, and signed.

Configuring CMake reports this rather than failing:

```
-- IddCx headers were not found. This is expected: the indirect display driver
   is built separately with the Windows Driver Kit.
```

## Building

Requires Visual Studio 2022 with the Desktop development with C++ workload, the
Windows 11 SDK, and the Windows Driver Kit matching that SDK version.

1. Install the WDK, which adds the driver project templates to Visual Studio.
2. Create a **User Mode Driver (UMDF V2)** project named `ipaddisplay`.
3. Add `src/driver.cpp`, `src/driver.h`, `src/shared_surface.cpp`,
   `src/shared_surface.h` and `inf/ipaddisplay.inf` to it.
4. In project properties:
   - Driver Model, **UMDF Extensions**: add `IddCx0102`
   - Linker, **Additional Dependencies**: `IddCxStub.lib`, `d3d11.lib`,
     `dxgi.lib`, `avrt.lib`
   - C/C++, **Language**: C++17
5. Build for x64, Release.

The output is `ipaddisplay.dll`, `ipaddisplay.inf` and `ipaddisplay.cat`.

## Signing

For development, enable test signing and use a test certificate:

```powershell
# Requires an elevated prompt and a restart.
bcdedit /set testsigning on

# Then, from a Developer Command Prompt:
makecert -r -pe -ss PrivateCertStore -n "CN=iPadDisplay Test" ipaddisplay.cer
inf2cat /driver:. /os:10_x64
signtool sign /a /v /s PrivateCertStore /n "iPadDisplay Test" /fd sha256 ipaddisplay.cat
```

Test signing weakens a real security boundary. Turn it off (`bcdedit /set
testsigning off`) when you are finished. For anything beyond a development
machine the driver needs a genuine Extended Validation certificate and
attestation signing through the Microsoft Partner Center.

## Installing

`tools/install_driver.ps1` wraps this. By hand:

```powershell
pnputil /add-driver ipaddisplay.inf /install
```

To remove:

```powershell
pnputil /enum-drivers                  # find the oemNN.inf name
pnputil /delete-driver oemNN.inf /uninstall /force
```

## Checking it worked

```powershell
.\ipaddisplay-host.exe --check
```

The virtual display driver section reports whether the service key exists. If it
does not, the driver is not installed and the controller will say so instead of
attempting to create a display.

## The shared surface contract

`src/shared_surface.h` and
`windows/capture/include/ipd/capture/iddcx_frame_source.h` describe the same
memory from the two sides. **They must be changed together.** Both carry
`kSharedControlVersion`, and both refuse to proceed when the versions disagree,
so a mismatch produces a clear message rather than corrupted frames.

Three named objects are published, all restricted to the interactive user and
the local system:

| Name | What it is |
|---|---|
| `Global\iPadDisplaySurface0` | the shared texture, opened by name |
| `Global\iPadDisplayControl0` | shared memory holding `SharedControlBlock` |
| `Global\iPadDisplayFrame0` | auto reset event, signalled per new frame |

The keyed mutex handshake: the driver holds key 0 while writing and releases
with key 1 to hand over. The consumer takes key 1, copies, and releases with
key 0. Neither side ever blocks for longer than one frame. If the consumer falls
behind, the driver takes the surface back and counts a dropped frame rather than
stalling the Windows compositor.

## Known limitations

- One virtual display per host. The named objects are already suffixed with an
  instance number so this can be lifted without a protocol change.
- The advertised mode list is compiled in rather than negotiated with the
  client. A client asking for a mode outside it is granted the nearest smaller
  one by the controller, and told which mode it got.
- HDR and variable refresh rate are not implemented. Both are listed as post
  MVP work in the product plan.
