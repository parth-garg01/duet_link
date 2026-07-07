# Latency

The target is under 30 ms end to end, with 20 ms as a stretch. This document
covers where the time actually goes, what has been measured, and what has not.

The rule the project follows is that no latency claim is made without an
instrument behind it. Every number here came from `latency_probe` or from the
pipeline's own counters, both of which use `QueryPerformanceCounter`.

## The budget

| Stage | Where it is measured | Budget |
|---|---|---:|
| Capture | host, from the driver's timestamp | 2 ms |
| Encode | host | 6 ms |
| Fragment and send | host | 2 ms |
| Network | estimated as half the round trip | 4 ms |
| Decode | client, reported back | 4 ms |
| Render and present | client, reported back | 4 ms |
| Slack | | 8 ms |

The host owns the first three and can measure them directly. Only the client can
measure decode and render, so it reports them back over the control channel. The
end to end figure in the diagnostics view is the sum, and it is labelled as a
sum rather than presented as a single observation, because nothing observes it
in one place.

## What has been measured

`latency_probe`, 300 frames, AMD hardware H.264 encoder, synthetic source, UDP
over the loopback interface:

### 1080p60

```
frame generation       mean    2.56 ms   p95    3.17 ms   max    3.45 ms
capture to encoded     mean   10.21 ms   p95   15.41 ms   max   33.40 ms
fragment and send      mean    1.39 ms   p95    1.76 ms   max    2.57 ms
host subtotal          mean   11.65 ms   p95   16.96 ms   max   34.63 ms
to reassembled         mean   11.71 ms   p95   17.02 ms   max   34.72 ms
reassembly window      mean    1.26 ms   p95    1.63 ms   max    2.32 ms

encoded rate 60.0 fps, 0 frames dropped, 0 fragments rejected
```

### 1440p60

```
capture to encoded     mean   14.45 ms   p95   22.19 ms   max   29.43 ms
fragment and send      mean    1.33 ms   p95    1.72 ms   max    2.25 ms
host subtotal          mean   15.83 ms   p95   23.50 ms   max   31.10 ms
to reassembled         mean   15.89 ms   p95   23.50 ms   max   31.11 ms

encoded rate 60.1 fps, 0 frames dropped, 0 fragments rejected
```

Reproduce with:

```powershell
.\build\bin\latency_probe.exe --1440p --frames 300
```

## What has not been measured

Stated explicitly, because a partial figure presented as a whole one is the
easiest way to mislead about latency.

**Real display capture.** The probe uses the synthetic source, which generates a
frame in system memory and uploads it to the GPU. That upload is a full frame
copy across the bus, and the IddCx path does not perform it: the driver hands
over a texture that is already GPU resident. The encode figure above therefore
includes work the real path does not do, and the real path should be faster.

**Real Wi-Fi.** The probe sends over loopback. Loopback has no radio, no
contention and no retransmission, so its transport figure is a floor rather than
a prediction. Expect several milliseconds and a good deal more variance on a
real network, which is exactly why the adaptive quality controller reacts to
what the client reports rather than to what the host hopes.

**Decode and render.** Both need an iPad. The client measures and reports them,
and the diagnostics view shows them as "not reported" until it does.
