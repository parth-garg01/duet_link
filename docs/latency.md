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
