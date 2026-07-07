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

## Where the time goes, and what was done about it

### The capture queue is one frame deep

`LatestSlot` holds exactly one frame. When the encoder falls behind, the new
frame replaces the pending one and the drop is counted.

This is the single most important decision in the pipeline. A queue would turn a
momentary stall into permanent added latency for the rest of the session: every
frame after the stall would wait behind the backlog, and the user would see the
picture running behind the mouse. Skipping is what keeps latency bounded, and
counting the skips is what stops it from being invisible.

### The encoder is driven by its event queue on its own thread

Every hardware H.264 encoder on Windows is an asynchronous MFT. It refuses input
until it has asked for some, and announces output through events.

The first implementation pumped that queue inline, which meant waiting for the
next input request before every submission. Measured result: **31 fps and 30 ms
of encode latency**, with the encoder itself nowhere near the limit. Moving the
queue to a dedicated thread that banks input requests and collects output as it
appears took the same hardware to **60 fps and 10 ms**.

Nothing about the encoder changed. The three fold difference was entirely in how
it was driven.

### No B-frames, no lookahead

`AVEncMPVDefaultBPictureCount = 0` and `AVLowLatencyMode = true`. A B-frame
cannot be emitted until a later frame has been encoded, so a single B-frame adds
a full frame interval to every frame in the stream. Lookahead does the same
thing for a longer window.

### The encoder takes BGRA directly where it can

The display produces BGRA and most hardware encoders want NV12, so the usual
arrangement is a colour conversion pass. The encoder is asked what it accepts,
and where it takes BGRA the conversion pass disappears entirely. NV12 remains
the fallback.

### Constant bitrate rather than variable

Variable rate control produces large keyframes and small inter frames. The
resulting bursts fill the Wi-Fi queue and arrive as jitter. CBR keeps frame
sizes even, which matters more for perceived smoothness than the compression
efficiency it costs.

### Sending is paced

A 1.5 MB keyframe emitted as one burst of a thousand datagrams overruns the
socket buffer and the Wi-Fi queue, and the loss that follows costs far more than
the microseconds the burst saved. The pacer holds the send rate to 1.5 times the
target bitrate: enough headroom for a keyframe, not so much that pacing is
pointless.

### Nothing is retransmitted

By the time a lost fragment could be recovered, the frame it belongs to is
stale. The next keyframe repairs the picture faster than a repair would arrive.
The client detects the gap and asks for a keyframe instead.

### The client holds one frame too

The renderer keeps only the newest decoded frame and draws it on the display's
own cadence. Presenting on network arrival would tie a steady display to a
jittery network.

### No copies between decode and screen

VideoToolbox writes into an IOSurface, and `CVMetalTextureCache` wraps that same
memory as Metal textures. The NV12 to RGB conversion happens in the fragment
shader. Copying a 1440p frame per refresh would cost several milliseconds and a
great deal of memory bandwidth.

### The timer resolution is raised to 1 ms

At 60 fps the frame interval is 16.6 ms and the default Windows scheduler tick
is 15.6 ms. Without `timeBeginPeriod(1)` a sleep intended to be short can
overshoot by most of a frame.

## Measuring a stage yourself

Every stage owns a `LatencyTracker` reporting mean, p50, p95, p99 and max over a
sliding window. The window keeps the report responsive to a change rather than
averaging it away over an hour long session.

```powershell
.\build\bin\ipaddisplay-host.exe --diagnostics
```

Read p95 rather than the mean. A pipeline whose mean is 12 ms and whose p95 is
40 ms feels worse than one that sits at 20 ms, because the eye notices the
outliers and not the average.
