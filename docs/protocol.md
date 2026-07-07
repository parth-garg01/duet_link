# Wire protocol

Version 1. Defined in `protocol/include/ipd/protocol/` and mirrored in
`ipad/iPadDisplay/Connection/ProtocolCodec.swift`. Those two describe the same
bytes and must be changed together.

All integers are little endian. All strings are length prefixed with a 16 bit
count and are never null terminated.

## Two channels

| | Control | Media |
|---|---|---|
| Transport | TCP | UDP |
| Default port | 47800 | 47801 |
| Carries | handshake, pairing, auth, config, pings, telemetry | encoded video, input, feedback |
| Reliability | ordered and reliable | neither, by design |

They are separate because control needs ordering and delivery while video needs
neither. Forcing both down one connection would make video wait behind control
retransmissions, which is exactly the latency this project exists to avoid.

## Control framing

TCP is a byte stream, so a message boundary exists only because the protocol
defines one. Every message is a fixed 16 byte header followed by a payload:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic, `IPDC` (0x49504443) |
| 4 | 2 | version |
| 6 | 2 | message type |
| 8 | 4 | payload length |
| 12 | 4 | sequence |

A header is rejected outright for a wrong magic, an unsupported version, an
unknown type, or a payload length above 64 KiB. A byte stream cannot be
resynchronized after a bad header, so the connection ends rather than
continuing to read noise as messages.

Nothing is ever allocated on the strength of an unvalidated header.
