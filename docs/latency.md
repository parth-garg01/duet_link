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
