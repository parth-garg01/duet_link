# Troubleshooting

Start here:

```powershell
.\build\bin\ipaddisplay-host.exe --check
```

That prints the driver state, the capture backends this build contains, every
video encoder on the machine, the attached displays, and the network address the
iPad should be looking for. Most problems are visible in that output.

## The iPad cannot find the computer

**Both devices on the same network?** A laptop on Ethernet and an iPad on Wi-Fi
are usually on the same subnet, but a guest network or client isolation on the
access point blocks discovery. Client isolation is common on hotel and corporate
Wi-Fi and cannot be worked around from the application.

**Windows Firewall.** The most common cause. iPadDisplay needs to accept inbound
connections on private networks. It never asks for a public network rule.

```powershell
# As administrator
New-NetFirewallRule -DisplayName "iPadDisplay" -Direction Inbound `
  -Program "C:\path\to\ipaddisplay-host.exe" -Action Allow -Profile Private
```

**Local network permission on iOS.** Without it `NWBrowser` returns no results
and reports no error, which is indistinguishable from the host being absent.
Settings, iPadDisplay, Local Network.

**Port 5353 already held.** If an installed Bonjour service holds it exclusively
the responder cannot bind and logs it. Discovery is disabled, but the iPad can
still connect by entering the address `--check` printed.

**The wrong interface is advertised.** With a dock, a VPN or WSL installed, the
host prefers a wireless adapter and then any private address. Check the address
in the `--check` output against what the iPad can actually reach.

## Connected, but no second display appears

**The driver is not installed.** The most likely cause, and `--check` says so
directly. Nothing appears without it, because there is no display to capture.
See [windows/driver/README.md](../windows/driver/README.md).

**The driver is installed but did not start.** Device Manager, Display adapters,
look for a warning on the iPadDisplay device. A driver that fails to start is
usually a signature problem.

**Version mismatch between driver and host.** The shared control block is
versioned and both sides refuse to proceed on a mismatch rather than
reinterpreting the layout. The log says which versions disagreed.

## The display appears but the iPad shows nothing

**Check which capture backend is running** in the diagnostics output. If it says
`synthetic`, the configuration is pointing at the test pattern, which is not a
capture of anything. Set `capture_backend = iddcx` in the configuration file.

**Desktop duplication needs an interactive session.** The `duplication` backend
stops at the lock screen and during UAC prompts and resumes when the desktop
returns. The `iddcx` backend does not have this limitation.

**No encoder.** `--check` lists every encoder on the machine. If it lists none,
streaming cannot start. Update the graphics driver.

## Stuttering or high latency

Run the probe first, to separate the host from the network:

```powershell
.\build\bin\latency_probe.exe --1440p --frames 300
```

If the host subtotal is low and the experience is still poor, the problem is the
network or the client. If it is high, compare against the figures in
[latency.md](latency.md).

**Read p95, not the mean.** A pipeline with a 12 ms mean and a 40 ms p95 feels
worse than a steady 20 ms, because the eye notices outliers rather than
averages.

**Software encoding.** The diagnostics view says `hardware` or `software`. A
software encoder will not sustain 1440p60.

**2.4 GHz Wi-Fi.** It does not have the headroom for 40 Mbps of video at low
jitter. Use 5 GHz or 6 GHz.

**A rising `Superseded in slot` count** means the encoder is not keeping up with
capture. Lower the resolution or the frame rate.

**A rising `Incomplete at client` count** means fragments are being lost. The
adaptive controller lowers the bitrate on its own. If it sits at the floor and
loss continues, the link cannot carry that resolution.

## The virtual display did not go away

The worst failure mode, because it outlives the process. Every exit path removes
it: a clean disconnect, Ctrl+C, closing the console window, logoff and shutdown.
The controller removes it again during shutdown as a second line of defence.

If one is somehow left behind:

```powershell
pnputil /enum-devices /class Display
pnputil /remove-device "<instance id>"
```

Please report it along with `%LOCALAPPDATA%\iPadDisplay\ipaddisplay.log`,
because it means an exit path was missed.

## Pairing problems

**The code does not match.** It is regenerated for every attempt and shown only
on the Windows screen. It is never written to the log, so it cannot be recovered
from one.

**"This iPad no longer has the pairing."** The Windows side remembers the device
but the iPad's Keychain entry is gone, usually after a reinstall. Remove it on
the Windows side and pair again:

```powershell
.\ipaddisplay-host.exe --list-devices
.\ipaddisplay-host.exe --forget <device-id>
```

**The store cannot be written.** If the Windows data protection API is
unavailable the store refuses to write rather than falling back to plain text,
and logs a warning. The session still works; the pairing will not survive a
restart.

## Getting more detail

```powershell
.\build\bin\ipaddisplay-host.exe --log-level debug --diagnostics
```

The log at `%LOCALAPPDATA%\iPadDisplay\ipaddisplay.log` carries the session id
and device id on every line, so one session can be filtered out of a long file.
Pairing codes, device secrets, nonces and MACs are never written to it.
