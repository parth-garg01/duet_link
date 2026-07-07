# Security

The product runs on a local network, which is a reason to be careful rather than
a reason to relax. A local network is shared with whatever else is on it: a
guest, a compromised device, a neighbour on the same access point.

## What is implemented

### Pairing requires physical access to the screen

The first time a device connects, the host generates a six digit code and shows
it on the Windows display. The iPad has to send that code back. This proves the
person holding the iPad can see the computer, which is the property that
distinguishes them from an arbitrary device on the same network.

The code is generated with rejection sampling from the system random number
generator, so every code is equally likely. A plain modulo would make low codes
slightly more common. It is compared in constant time, and it is never written
to the log.

### Sessions prove possession of a secret

Pairing issues a 32 byte secret. Later sessions get a 32 byte nonce and answer
with `HMAC-SHA256(secret, nonce || device_id)`, compared in constant time.

The device id is in the message on purpose: without it, one paired device could
replay another paired device's answer to the same challenge.

### Secrets are sealed at rest

The paired device store is encrypted with the Windows data protection API under
the current user account. It is not readable by another user on the machine and
does not travel usefully if copied elsewhere.

If the data protection API is unavailable the store **refuses to write** rather
than falling back to plain text. Losing a pairing costs one re-pair. Leaking one
costs the property the pairing exists to provide.

On the iPad, secrets go in the Keychain marked
`kSecAttrAccessibleWhenUnlockedThisDeviceOnly`, so a pairing does not travel to
another device through a backup.

### Every length and count is validated before use

Client supplied sizes are never trusted. The full list of ranges is in
[protocol.md](protocol.md). Validation happens in the decoder rather than at the
point of use, so an out of range geometry never reaches the display or encoder
layers at all.

Nothing is allocated on the strength of an unvalidated header. A message
declaring a 2 GB payload is rejected from the 16 bytes of header, before a
single payload byte has been read.

### A malformed message ends the connection

There is no way to resynchronize a byte stream after a bad header, so continuing
would mean reading noise as messages. This is tested by feeding every single bit
flip of a valid frame through the decoder and every truncation of it.

### Only the interactive user can read the display surface

The driver's shared texture, control block and event are created with a security
descriptor allowing only the local system and the interactive user. The default
descriptor would let any process on the machine open the surface by name and
read whatever is on the virtual display.

### One session at a time

A second connection while a session is active is refused politely rather than
being allowed to disturb the first.

### The media destination cannot be redirected

The video destination is the control socket's peer address, not anything a
message carries. A client cannot point the stream at a third party.

### The network surface is small

Three ports: TCP 47800 for control, UDP 47801 for video, UDP 5353 for
discovery. Nothing is exposed on a public network profile and the application
never asks for a public firewall rule. The mDNS responder answers only for the
records it publishes and never caches or forwards.

### Nothing leaves the local network

No cloud service, no telemetry upload, no account. The iPad app declares
`NSAllowsArbitraryLoads` false and has no reason to reach the internet.

### Logs do not contain secrets

Pairing codes, device secrets, nonces and derived MACs are never logged. Session
and device identifiers are, because they are what makes a log useful for
support, and neither is a credential.

## What is not implemented

Stated plainly, because an unstated gap is worse than a known one.

### Video is not encrypted

The H.264 stream travels the local network in the clear. Anyone able to capture
traffic on that network can reconstruct the contents of the virtual display.

The authentication above controls **who can start a session**, not who can
observe one already running. On a WPA2 or WPA3 network the link layer provides
confidentiality against outsiders, but not against another device already on the
network.

This is listed as future work in the product plan and is not claimed to exist. A
reasonable implementation would derive a key during authentication and encrypt
media payloads with an AEAD, at a per frame cost that would need measuring
against the latency budget.

### The control channel is not encrypted either

Authentication does not leak the secret, since only nonces and MACs cross the
wire. Everything else on the control channel, including device names and
telemetry, is in the clear.

### There is no rate limit on pairing attempts

A device on the network can attempt pairing repeatedly. Each attempt needs a
fresh code from the screen and a user watching it, so the practical exposure is
low, but a lockout after several failures would be better.

### The driver is not hardened against a hostile host process

The shared surface protocol assumes the host application is not malicious. It is
not a security boundary between them; the boundary is between the user's session
and everything outside it.

## Reporting a problem

Open an issue describing what an attacker can do rather than only what the code
does. Do not include a log containing a session in progress.
