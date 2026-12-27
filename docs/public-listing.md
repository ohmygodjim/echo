# Echo 1.0 — Public Listing Copy

Ready-to-paste copy for GitHub and the AUR.

## GitHub About Description

```text
A Linux torrent app with a built-in Transmission engine held behind a layered VPN and firewall lock.
```

(100 characters.)

## GitHub Topics

```text
linux
torrent
transmission
bittorrent
vpn
kill-switch
nftables
systemd
qt6
qml
wayland
arch-linux
aur
privacy
```

(14 topics.)

## AUR `pkgdesc`

```text
Torrent app with its own Transmission engine, locked to your VPN
```

(64 characters — no leading article, no package name repetition.)

## AUR Pinned First Comment

```text
Notes for first-time users:

- Echo's git tag (`v1.0.0`) is verified with SSH signatures.
  Transmission 4.1.5 is built from pinned source verified by SHA-256
  checksum and commit revision, so the initial build takes a couple
  of minutes.
- On first launch, Echo opens a short setup card where you pick your VPN
  interface and download folder.
- NordVPN support is currently tested in simulated mode only; WireGuard
  and OpenVPN interfaces (via NetworkManager or direct config) are the
  primary tested paths.
- For system trays on Waybar, Noctalia, KDE, and similar desktops,
  enable the optional user service:
    systemctl --user enable --now echo-torrent-tray.service
- On Omarchy, an optional bar widget is included:
    mkdir -p ~/.config/omarchy/plugins && cp -r /usr/share/echo-torrent/widget/echotorrent.bar ~/.config/omarchy/plugins/
    omarchy plugin enable echotorrent.bar
    omarchy bar put echotorrent.bar --section right
```

## GitHub Social Preview

Upload `docs/social-preview.png` (`1280×640`) manually in:

**GitHub Repo → Settings → General → Social preview → Edit → Upload an image**
