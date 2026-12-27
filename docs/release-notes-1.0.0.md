# Echo 1.0.0

Echo 1.0 widens Echo from a single-setup Omarchy app to a general Linux torrent app whose engine stays locked to your VPN.

## What's new since 0.1.3

- **Any VPN.** Works with WireGuard, OpenVPN (`ovpn`/`tun`), NordVPN, Surfshark, Mullvad, Proton VPN, and NetworkManager tunnels. Echo detects tunnels by kernel kind and refuses non-public or split tunnels and Tailscale without an exit node (Tailscale exit nodes are usable only when explicitly chosen).
- **Layered VPN and firewall lock.** Combines systemd interface confinement, an nftables firewall lock, tunnel identity pinning, a continuous watcher, and a live tunnel probe. IPv6 is always blocked, and only a verified `on` state shows as protected.
- **First-run setup in the window.** Pick your VPN tunnel and download folder in one guided step, with no hand-edited config files. Setup asks for your password once; reconnects and switching between already-approved VPNs need no password.
- **Desktop independence.** Built-in dark and light themes follow the XDG Desktop Portal live (KDE, CachyOS/Noctalia, Wayland/X11), with live Omarchy theme syncing when present. Ships a system tray icon (`echo-torrent tray`) with an adaptive light/dark Dish Return glyph, a standalone plain Quickshell widget (`widget/quickshell/`), and the Omarchy bar widget (`echotorrent.bar`).
- **Adaptive interface.** Film organisation and removable/exFAT drive controls stay off or hidden until enabled or a removable drive is used, with keyboard-accessible setup and `Ctrl+,` Settings.
- **Packaging and updates.** Packaged on the AUR as a source package (`echo-torrent`). Packaged copies never self-update and direct you to your package manager (`paru -Syu echo-torrent`), showing **Finish update** when the engine needs a restart.

## Limits and disclosures

- **NordVPN:** Verified against a simulated tunnel; not yet tested on a real NordVPN account.
- **Threat model:** Processes running as `root` or holding `CAP_NET_ADMIN` are outside the lock's scope.
- **Sleep/wake:** Real-hardware sleep/wake recovery is not yet confirmed.
- **IPv6:** Always blocked in 1.0.
- **Platform:** Arch, Omarchy, and CachyOS with systemd 257+ and Linux 6.12+ (Landlock).

## Install / update

```sh
paru -S echo-torrent        # install
paru -Syu echo-torrent      # update
```

See the [README](https://github.com/ohmygodjim/echo#readme) for widget setup, source builds, and how the lock works.
