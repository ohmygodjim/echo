# Changes

## 1.0.1 — 2026-12-30

- **Move stops seeding:** Renamed "Move & Keep Seeding" to "Move"; moving a
  finished torrent flushes its new location to disk via `torrent_stop` and
  leaves it paused instead of restarting seeding.
- **Mount namespace fix:** Replaced `InaccessiblePaths=-/media` with
  `TemporaryFileSystem=/media:ro` in `echo-torrent-engine@.service`.
- **Bolder bar widget glyph:** Raised idle/seeding glyph opacity and increased
  arc/alert stroke widths for better legibility in the top bar.

## 1.0.0 — Unreleased

Echo 1.0 widens Echo from a single-setup Omarchy app to a general Linux torrent
app with first-run setup, a layered VPN and firewall lock, and desktop-independent
themes, tray icon, and bar widgets.

What changed from 0.1.3:

- **Any VPN:** Works with WireGuard, OpenVPN (`ovpn`/`tun`), NordVPN, Surfshark,
  Mullvad, Proton VPN, and NetworkManager tunnels. Detects tunnels by kernel
  kind, refuses non-public or split tunnels and Tailscale without an exit node
  (Tailscale exit nodes are usable only when explicitly chosen).
- **Layered VPN and firewall lock:** Combines systemd interface confinement, an
  nftables firewall lock, tunnel identity pinning, a continuous watcher, and a
  live tunnel probe. IPv6 is always blocked, and only a verified `on` state
  shows as protected.
- **First-run setup in the window:** Pick a VPN tunnel and download folder in
  one guided step, with no hand-edited config files. Setup asks for your
  password once; reconnects and switching between approved VPNs need no
  password.
- **Desktop independence:** Built-in dark and light themes follow the XDG
  Desktop Portal live (KDE, CachyOS/Noctalia, Wayland/X11), with live Omarchy
  theme syncing when present. Adds a system tray icon (`echo-torrent tray`) with
  an adaptive light/dark Dish Return glyph, a standalone plain Quickshell widget
  (`widget/quickshell/`), and the Omarchy widget (`echotorrent.bar`).
- **Adaptive interface:** Film organisation and removable/exFAT drive controls
  stay off or hidden until enabled or a removable drive is used, with
  keyboard-accessible setup and `Ctrl+,` Settings.
- **Packaging and updates:** Adds an AUR source package (`echo-torrent`).
  Packaged copies never self-update and direct you to your package manager
  (`paru -Syu echo-torrent`), with **Finish update** when the engine needs a
  restart.

Limits and disclosures:

- NordVPN support has been verified against a simulated tunnel, and has not yet
  been tested on a real NordVPN account.
- IPv6 is always blocked in 1.0.
- Targets Arch, Omarchy, and CachyOS with systemd 257+ and Linux 6.12+
  (Landlock).

## 0.1.3

First public release, built for one setup.

What Echo does:

- A torrent app and bar widget for Omarchy, with its own build of Transmission's
  engine, which the kernel holds to the VPN, twice over: by systemd and by an
  nftables table of its own, so that neither a reload nor a stopping engine lets
  anything out beside the tunnel.
- Finished films are named "Title (year) (2160p) (DV)" and keep seeding; when
  unsure Echo asks first, and every rename can be undone. Move to Movies files a
  film into your library.
- Safe eject for the drive, and on exFAT the space for a file is written out
  before the download starts.
- Updates only when you ask, for Echo (from signed releases) and for the engine.
- The Connect button runs a command you set yourself (`vpnConnectCommand` in
  `echo-torrent.json`); Echo sets up no VPN.
- The programs, folders and units are named `echo-torrent`, the bar widget
  `echotorrent.bar`. Nothing moves a development version's files across.

Fixed since the earlier development versions:

- A magnet or torrent file opened while the engine was off is now handed to it
  as soon as it is up, with the window closed. One the engine refuses is shown
  with the reason and not tried again.
- A release named all in small letters gets proper capitals. Names that already
  have capitals are left as they are.
- A film moved to Movies shows its new name, and trashing it no longer leaves
  the empty folder Echo made for it.
- The list no longer goes blank while drive space is prepared.
- Long film names can be read in full in the details panel.
- The settings button in a narrow window is an icon in your theme's colour.
- The drive warning is readable on light themes, and the update list links to
  release notes.
- Names with invisible or direction-changing characters are refused.
