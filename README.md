<p align="center">
  <img src="share/echo-torrent.svg" width="88" alt="">
</p>

<h1 align="center">Echo</h1>

<p align="center">
A Linux torrent app whose engine stays locked to your VPN.<br>
Transmission's engine is built in, bound to your chosen tunnel, and held behind a firewall lock. Works on Linux desktops with WireGuard, OpenVPN, NordVPN, Surfshark, Mullvad, Proton VPN and custom tunnels.
</p>

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/hero-light.png">
  <img src="docs/screenshots/hero-dark.png" alt="Echo's window: a list of downloading, seeding, paused and queued torrents">
</picture>

<p align="center"><sub>Every screenshot here uses Echo's built-in demo data.</sub></p>

## What it does

- **Built-in engine.** Runs Transmission 4.1.5 as `echo-torrent-engine`. No separate Transmission package is needed.
- **Layered VPN and firewall lock.** The engine is bound to your chosen tunnel and held behind an nftables firewall lock. IPv6 is blocked, and non-public/split tunnels and Tailscale without an exit node are refused.
- **First-run setup.** Choose your VPN tunnel and download folder from the window with no hand-edited config files.
- **Themes, tray and bar widgets.** Ships with built-in dark and light themes following your desktop setting, a system tray icon (`echo-torrent tray`), and a standalone Quickshell bar widget; on Omarchy it also follows the active theme live and ships an Omarchy bar widget (`echotorrent.bar`).
- **Optional film organisation.** Auto-rename finished films as `Title (year) (2160p) (DV)` and move them into a library (stopping seeding and leaving the torrent paused), with Undo on every rename. Off by default for new installs.
- **Removable and exFAT drives.** Unmount from your file manager or system menu: Echo pauses what is on the drive and resumes when it returns. Non-blocking exFAT pre-fill appears only when you use a removable or exFAT drive.
- **Signed updates on request.** Checks for newer Echo and engine releases and verifies signatures before installing.

<p align="center">
<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/first-run-light.png">
  <img src="docs/screenshots/first-run-dark.png" alt="Echo's first-run setup card for choosing a VPN tunnel and download folder">
</picture><br>
<sub>First-run setup: pick a VPN tunnel and download folder</sub>
</p>

<table>
<tr>
<td width="50%"><img src="docs/screenshots/vpn-off.png" alt="The VPN is off: torrents are held back and a button offers to connect"></td>
<td width="50%"><img src="docs/screenshots/vpn-notraffic.png" alt="The VPN tunnel is up with no traffic allowed through the lock"></td>
</tr>
<tr>
<td align="center"><sub>VPN off: nothing moves</sub></td>
<td align="center"><sub>Tunnel warning: no traffic leaves when the lock cannot verify the path</sub></td>
</tr>
</table>

<table>
<tr>
<td width="50%"><img src="docs/screenshots/filling.png" alt="A torrent preparing drive space while another downloads"></td>
<td width="50%"><img src="docs/screenshots/renamed.png" alt="A film renamed automatically, with Undo in a strip above the list"></td>
</tr>
<tr>
<td align="center"><sub>Preparing space on an exFAT drive</sub></td>
<td align="center"><sub>Optional film rename with Undo</sub></td>
</tr>
</table>

<p align="center">
<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/widget-light.png">
  <img src="docs/screenshots/widget-dark.png" width="365" alt="The bar widget showing 42% in the bar and its popup with three torrents, Pause All and Open Echo">
</picture><br>
<sub>Bar widget popup, following the desktop theme</sub>
</p>

## Supported VPNs

Echo works with WireGuard, OpenVPN (`ovpn`/`tun`), NordVPN, Surfshark, Mullvad, Proton VPN, and NetworkManager tunnels.

**NordVPN support has been verified against a simulated tunnel, and has not yet been tested on a real NordVPN account.**

## Install

Echo runs on Arch and Arch-based systems (Omarchy, CachyOS) with systemd 257 and
Linux 6.12 or newer. It is a source package: your machine builds it.

```sh
paru -S echo-torrent        # or: yay -S echo-torrent
```

Without an AUR helper:

```sh
sudo pacman -S --needed base-devel git
git clone https://aur.archlinux.org/echo-torrent.git
cd echo-torrent
makepkg -si
```

Installing starts nothing and unlocks nothing. Then, as yourself:

1. Connect your VPN.
2. Open **Echo** from your launcher and finish the setup card (one password
   locks the VPN, grants folder access, and starts the engine).

`ffmpeg` (film names with resolution) is optional.

### Bar widget or tray icon

**Omarchy:**

```sh
mkdir -p ~/.config/omarchy/plugins
cp -r /usr/share/echo-torrent/widget/echotorrent.bar ~/.config/omarchy/plugins/
omarchy plugin enable echotorrent.bar
omarchy bar put echotorrent.bar --section right
```

**Your own Quickshell bar** (needs `quickshell`): copy
`/usr/share/echo-torrent/widget/core` and
`/usr/share/echo-torrent/widget/quickshell` side by side into your
configuration, `import` the `quickshell` folder and add `EchoBarItem {}`.

**Any bar with a tray** (Waybar, Noctalia, KDE):

```sh
systemctl --user enable --now echo-torrent-tray.service
```

On a compositor that doesn't start `graphical-session.target`, run
`echo-torrent tray` from its autostart instead.

### From source

Needs `base-devel cmake ninja pkgconf git openssh gnupg python`.

```sh
git clone https://github.com/ohmygodjim/echo.git
cd echo
bin/build
sudo cmake --install build --prefix /usr
systemctl --user daemon-reload
```

`/usr` is required because Echo's systemd system units, polkit actions, and
lock helper (`/usr/lib/echo-torrent/echo-lock`) must live under `/usr`. Then
open Echo and finish the setup card, as above. The widgets are in
`/usr/share/echo-torrent/widget`.

To preview Echo with invented demo data and nothing installed:

```bash
ECHO_APP_FAKE=first-run-one ./build/echo-torrent
```

## Update

**Package:** Echo tells you when there is a newer version and never installs
updates itself. Update it like any other package:

```sh
paru -Syu echo-torrent
```

A running engine keeps the old version until restarted. Open Echo again and, if
it says **Finish update**, click it to restart the engine. If root-owned system
files changed, reinstall Echo with your package manager. Copy your bar widget again.
Security fixes for the engine arrive with the package; after a system upgrade
that says the engine needs rebuilding, run `paru -S --rebuild echo-torrent`.

**Upgrading from 0.1.3:** Open Echo and click **Update lock**. It migrates the
system lock and removes the legacy `inet echo_torrent` table while keeping your
torrents, folders, and settings. If an old `0.1.3` copy remains under
`~/.local`, the Arch package warns you so you can remove it.

**From source:** take updates from Echo's Updates button, or with
`echo-torrent update --install echo`; only releases signed with Echo's key are
accepted. Then **Finish update** if asked. With a prefix you can't write to,
such as `/usr/local`, pull, build and `sudo cmake --install build` yourself.

## Uninstall

**Package:**

```sh
rm -rf ~/.config/omarchy/plugins/echotorrent.bar   # if you added the widget
systemctl --user disable --now echo-torrent-tray.service   # if you enabled it
sudo pacman -Rs echo-torrent
```

This stops the engine and removes its services, rules and firewall table.

**From source**, in your checkout:

```sh
sudo bin/uninstall                 # add --prefix FOLDER if you installed elsewhere
```

Either way your downloads, settings and torrent list stay. To remove settings
and the list too: `bin/uninstall --settings`, or for the package

```sh
rm -rf ~/.config/echo-torrent ~/.local/state/echo-torrent ~/.cache/echo-torrent
```

## How the VPN lock works

The engine runs as a system service bound to the single tunnel interface you approved, behind a firewall lock. If the VPN drops, the engine stays open so you can manage the list, but no torrent packet leaves. It cannot reach your own machine or local network, and it sees only the folders you gave it.

- **IPv6 is always blocked.**
- **Update checks and update downloads use your normal connection**, not the VPN tunnel.
- **Root password** is asked during setup, for each newly approved VPN tunnel, and when widening folder access. It is never asked for reconnects or when switching between already-approved VPNs.

[More detail on how it works](docs/how-it-works.md).

## Requirements

- Linux desktop with NetworkManager, systemd 257 or newer, nftables and polkit
- Linux 6.12 or newer (Landlock)
- Qt 6.10 or newer: `qt6-base`, `qt6-declarative`, `qt6-svg`
- `curl`, `openssl`, `libevent` 2.1.13 or newer
- `bubblewrap` 0.10 or newer, `ffmpeg`, `jq`, `xdg-utils`
- `nftables` and `iproute2`, for the engine's second lock
- To build and update: `base-devel`, `cmake`, `git`, `gnupg`, `openssh` (`ssh-keygen` checks release signatures), `python`

## Limits

- Echo targets Linux desktops with systemd 257+, nftables, and Landlock (Linux 6.12+).
- The programs and files are named `echo-torrent`; the bar widget is `echotorrent.bar`.
- The interface is in English.
- Not affiliated with Transmission, NordVPN, or Omarchy.

## Licence and credits

Echo is [MIT](LICENSE). It started from the Omarchy app templates by David Heinemeier Hansson. The engine is [Transmission](https://transmissionbt.com/), GPL-2.0 or GPL-3.0, fetched and built as a separate program: see [third-party notices](THIRD-PARTY.md).

More: [how it works](docs/how-it-works.md) · [development](docs/development.md) · [releases](docs/releasing.md) · [changes](CHANGELOG.md)
