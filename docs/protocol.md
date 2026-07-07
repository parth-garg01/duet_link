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

## Media framing

Frames larger than one datagram are split into fragments that each carry enough
context to be reassembled or discarded on their own. Fixed 32 byte header:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic, `IPDV` (0x49504456) |
| 4 | 2 | version |
| 6 | 2 | type |
| 8 | 4 | media token, issued at authentication |
| 12 | 4 | frame id, monotonic per session |
| 16 | 8 | capture timestamp, host monotonic microseconds |
| 24 | 2 | fragment index |
| 26 | 2 | fragment count |
| 28 | 2 | payload length |
| 30 | 1 | flags |
| 31 | 1 | reserved |

Flags: `keyframe` (1), `frame start` (2), `frame end` (4), `parameter sets` (8).

Validation before anything is used: fragment count non zero and within the
limit, fragment index below the count, payload length within the cap, and the
declared payload length equal to what actually arrived. Trusting the length
field over the datagram size is exactly how a reader walks off the end.

The media token is what makes stale traffic from a previous session, or traffic
from another host on the network, identifiable and discardable.

## Reassembly

The receiver keeps a bounded window of partial frames, four by default.
Anything older is abandoned rather than waited for: a frame that arrives after
the ones following it have been shown is worth less than the latency spent
waiting for it. Fragments for an already delivered frame are counted as
duplicates and dropped.

Frame ids wrap. They are compared as a signed difference, so the wrap is not
read as a jump backwards by four billion.
