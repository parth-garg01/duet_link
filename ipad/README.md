# iPadDisplay iPad client

SwiftUI app that discovers a Windows host on the local network, pairs with it,
receives the H.264 stream over UDP, decodes it with VideoToolbox and presents it
with Metal.

## Build status, stated plainly

**This has not been compiled.** It was written on a Windows machine, and an iOS
app can only be built and run with Xcode on macOS. Treat the code as reviewed
and structurally complete but not yet verified by a compiler, and expect to fix
small things on the first build.

What is verified: the wire format. The Swift codec in
`iPadDisplay/Connection/ProtocolCodec.swift` mirrors the C++ definitions in
`protocol/`, and the C++ side has 47 passing tests covering round trips,
truncation at every offset, single bit flips and hostile length fields. The
byte layout both sides agree on is the part most likely to be got wrong, and it
is the part that has been checked.

## Requirements

- Xcode 15 or later
- iPadOS 17 or later
- An iPad with hardware H.264 decoding, which is every iPad since 2014

## Creating the Xcode project

The repository holds source files rather than an `.xcodeproj`, because a project
file is mostly generated state and produces unreadable diffs.

1. Xcode, **File, New, Project**, iOS, **App**.
2. Product name `iPadDisplay`, interface **SwiftUI**, language **Swift**.
3. Delete the generated `ContentView.swift` and `iPadDisplayApp.swift`.
4. Drag these folders in with **Create groups** selected:
   - `iPadDisplay/App`
   - `iPadDisplay/Connection`
   - `iPadDisplay/Decoder`
   - `iPadDisplay/Renderer`
   - `iPadDisplay/Input`
5. Replace the generated `Info.plist` with `iPadDisplay/Resources/Info.plist`,
   or copy the two local network keys across. Discovery silently returns nothing
   without them.
6. Target settings:
   - **Minimum deployment**: iPadOS 17.0
   - **Supported destinations**: iPad only
   - Frameworks: `Network`, `VideoToolbox`, `CoreMedia`, `CoreVideo`, `Metal`,
     `MetalKit`, `CryptoKit`
7. Build and run on a real device. The simulator has no hardware video decoder,
   so it is not a useful test of this app.
