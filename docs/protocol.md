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

## Message types

| Value | Name | Direction |
|---:|---|---|
| 1 | HELLO | client to host |
| 2 | HELLO_ACK | host to client |
| 3 | CAPABILITIES | client to host |
| 4 | PAIR_REQUEST | client to host |
| 5 | PAIR_RESULT | host to client |
| 6 | AUTH_CHALLENGE | host to client |
| 7 | AUTH_RESPONSE | client to host |
| 8 | AUTH_RESULT | host to client |
| 9 | DISPLAY_CONFIG | client to host |
| 10 | DISPLAY_CONFIG_ACK | host to client |
| 11 | START_STREAM | either |
| 12 | STOP_STREAM | either |
| 13 | PING | either |
| 14 | PONG | either |
| 15 | DISCONNECT | either |
| 16 | TELEMETRY_REPORT | client to host |
| 17 | KEYFRAME_REQUEST | client to host |
| 18 | STREAM_PARAMETERS | host to client |

## Handshake

```
client                                host
  |  HELLO (version, device id, name)  |
  |----------------------------------->|
  |                                    |  version checked, rejected on mismatch
  |  HELLO_ACK (session id, pairing?)  |
  |<-----------------------------------|
  |                                    |
  |         first time only            |
  |  PAIR_REQUEST (code from screen)   |  code shown on the Windows display
  |----------------------------------->|
  |  PAIR_RESULT (device secret)       |  compared in constant time
  |<-----------------------------------|
  |                                    |
  |         thereafter                 |
  |  AUTH_CHALLENGE (32 byte nonce)    |
  |<-----------------------------------|
  |  AUTH_RESPONSE (HMAC-SHA256)       |  over nonce plus device id
  |----------------------------------->|
  |  AUTH_RESULT (media port, token)   |  compared in constant time
  |<-----------------------------------|
  |                                    |
  |  CAPABILITIES                      |  what this iPad can display
  |----------------------------------->|
  |  DISPLAY_CONFIG (requested mode)   |
  |----------------------------------->|
  |                                    |  intersected and clamped, then the
  |                                    |  virtual display is created
  |  DISPLAY_CONFIG_ACK (granted mode) |
  |<-----------------------------------|
  |  START_STREAM                      |
  |----------------------------------->|
  |  STREAM_PARAMETERS                 |
  |<-----------------------------------|
  |                                    |
  |  ... video on the media channel ...|
```

The host never simply grants what was asked for. The requested mode is
intersected with the modes the host can drive and the modes the client said it
supports, and the client is told which mode it actually got.

The media destination is taken from the control socket's peer address rather
than from anything in a message, so a client cannot direct the stream at a third
party.

## Validation at decode time

Range checks happen in the decoder, not at the point of use, so an out of range
value never reaches the display or encoder layers:

| Field | Accepted range |
|---|---|
| width | 640 to 7680 |
| height | 480 to 4320 |
| refresh | 24 to 240 Hz |
| scale factor | 0.5 to 4.0 |
| bitrate | 1 to 500000 kbps |
| string length | 256 bytes |
| array elements | 64 |
| control payload | 64 KiB |
| media payload | 1200 bytes |
| encoded frame | 4 MiB |
| fragments per frame | 4096 |

An absurd bitrate is treated as a protocol error rather than silently clamped,
because it usually means the two sides disagree about units.

## Discovery

DNS-SD over mDNS, service type `_ipaddisplay._tcp`. The host answers a PTR query
with the SRV, TXT and A records together, which is the difference between the
host appearing on the iPad instantly and appearing after three more round trips.

TXT record keys:

| Key | Meaning |
|---|---|
| `txtvers` | TXT record format, currently 1 |
| `proto` | protocol version the host speaks |
| `mediaport` | UDP port for video |
| `driver` | `ok` or `missing`, so the iPad can warn before connecting |
| `busy` | `1` when a session is already active |

## Versioning

The version appears in both headers and again in HELLO. The header version says
how to parse; the HELLO version says what the peer speaks.

A mismatch ends the connection with `PROTOCOL_VERSION_MISMATCH` and a message
telling the user to update both applications. Any change to a message layout
requires a version bump in `protocol/include/ipd/protocol/version.h` and the
same change in the Swift mirror.
