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
