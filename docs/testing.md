# Testing

## Running the suite

```powershell
cmake --build build
ctest --test-dir build --output-on-failure
```

Five suites, all passing:

| Suite | Tests | Covers |
|---|---:|---|
| `test_protocol` | 47 | serialization, validation, hostile input, crypto |
| `test_common` | 26 | bounded buffers, metrics, config, paired devices |
| `test_session` | 22 | state machine, adaptive quality |
| `test_transport` | 18 | DNS coding, control framing, media sender |
| `test_pipeline` | 12 | capture backends, encoder discovery |

## What is actually checked

### Malformed input

The security requirement is that a malformed packet must never crash the process
and that client supplied sizes are never trusted. The protocol suite checks this
by construction rather than by example:

- every valid frame truncated at every possible length
- every single bit flip across a whole frame, eight per byte
- length fields declaring far more data than arrived
- element counts above the schema limit
- fragment indices beyond the fragment count
- 2000 random datagrams through the frame reassembler
- 3000 random buffers through the DNS name decoder, including pointer loops

None may crash, and none may be accepted as valid.

### Bounded buffers

The requirement that a queue in this pipeline never grows is easy to break later
by accident, so it is tested directly. 100000 stores into a one deep slot leaves
one item and 99999 counted drops. 10000 pushes into an eight deep queue leaves
eight. A concurrent producer and consumer run together, and the test asserts
that values may be skipped but never go backwards.

### The state machine

Exhaustive rather than by example. Every pair of states is checked against the
transition table, so a future edit that accidentally lets an unauthenticated
session reach `STREAMING` fails the build. The full connect, stream, disconnect,
reconnect cycle runs twenty times, which is the lifecycle sanity check the plan
asks for.

### Crypto

SHA-256 against the FIPS 180-2 vectors including the one million character case,
and HMAC-SHA256 against RFC 4231. These are not self consistency checks: they
compare against values published independently of this code.

### Real sockets

The transport suite uses actual loopback sockets rather than mocks. The bugs
that matter in that layer are partial reads, message boundaries and timeouts,
and none of them reproduce against a mock. One test sends a large message one
byte at a time with pauses and asserts that nothing is delivered until the last
byte arrives.

## What is not tested, and why

**The IddCx driver.** It needs the WDK to build and a signed installation to
load. Its contract with the host is validated at run time by both sides.

**The iPad app.** It needs Xcode on macOS. The protocol layer it depends on is
covered from the C++ side, which is the part most likely to be got wrong.

**Real Wi-Fi behaviour.** Loopback has no radio and no contention. Loss is
simulated at the reassembler rather than at the network.

**Long running stability.** The plan asks for a 30 minute run. The instruments
are in place and the bounded containers make unbounded growth a test failure
rather than a slow leak, but the run itself needs the full stack.

Tests that need hardware the machine may not have report a skip rather than a
pass, so an absent GPU encoder never looks like a verified one.

## Sanity checks by phase

### Build

```powershell
cmake --build build             # must be warning clean
ctest --test-dir build
```

### Runtime

```powershell
.\build\bin\ipaddisplay-host.exe --check
.\build\bin\latency_probe.exe --1440p --frames 300
```

The probe reports dropped frames and rejected fragments alongside latency. Both
should be zero over loopback; anything else is a defect rather than a network
condition.

### Lifecycle

The sequence the plan asks to be repeated twenty times is covered in
`test_session` at the state machine level. The full version, with a real iPad,
needs the driver installed:

```
start the host
open the iPad app and connect
confirm Display 2 appears in Windows Display Settings
drag a window onto it
close the iPad app
confirm Display 2 disappears
reopen and reconnect
```

Watch for a display left behind after the client goes. That is the failure mode
worth being most careful about, because it outlives the process.
