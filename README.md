<p align="center">
  <img src="share/echo-torrent.svg" width="88" alt="">
</p>

<h1 align="center">Echo</h1>

<p align="center">
An early torrent app and bar widget for <a href="https://omarchy.org">Omarchy</a>, with Transmission's engine built in and held to the VPN.<br>
Built around one personal setup: Surfshark over WireGuard, an exFAT drive and a Jellyfin film library.
</p>

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/hero-light.png">
  <img src="docs/screenshots/hero-dark.png" alt="Echo's window: a list of downloading, seeding, paused and queued torrents, following the desktop theme">
</picture>

<p align="center"><sub>Every screenshot here uses Echo's built-in demo data.</sub></p>

## What it does

- **Its own engine.** Builds and runs Transmission 4.1.5 as `echo-torrent-engine`. No Transmission package is needed.
- **Locked to the VPN.** The kernel drops any engine packet that isn't on the tunnel.
- **Follows your Omarchy theme**, in the window and in the bar.
- **Bar widget** with speeds, pause and resume, eject and a way into the app.
- **Names finished films** as `Title (year) (2160p) (DV)` and keeps seeding. When unsure it asks first. Every rename can be undone, and one switch turns it off.
- **Move to Movies** files a finished film into your library and carries on seeding.
- **Safe eject.** Pauses what is on the drive, unmounts it and says when it is safe to unplug.
- **No freeze on exFAT.** Space for a file is written out before the download starts.
- **Updates on request**, for Echo and for the engine.

<table>
<tr>
<td width="50%"><img src="docs/screenshots/filling.png" alt="A torrent preparing drive space while another downloads"></td>
<td width="50%"><img src="docs/screenshots/vpn-off.png" alt="The VPN is off: torrents are held back and a button offers to connect"></td>
</tr>
<tr>
<td align="center"><sub>Preparing space on an exFAT drive</sub></td>
<td align="center"><sub>VPN off: nothing moves</sub></td>
</tr>
</table>

<p align="center">
<img src="docs/screenshots/renamed.png" alt="A film renamed automatically, with Undo in a strip above the list and in the inspector"><br>
<sub>Film renamed automatically, with Undo in the strip and inspector</sub>
</p>

<p align="center">
<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/widget-light.png">
  <img src="docs/screenshots/widget-dark.png" width="365" alt="The bar widget's popup with four torrents, Pause All and Open Echo">
</picture><br>
<sub>Bar widget popup, following the desktop theme</sub>
</p>

## Before you install: what you have to adapt

Echo expects one particular VPN setup. It will probably build elsewhere, but **nothing will download unless a network interface called `surfshark0` exists with the address `10.14.0.2`**. Echo doesn't set up a VPN: that is yours to do.

To use another tunnel, change these and rebuild:

| Where | What |
|---|---|
| `src/enginepolicy.h` | `kVpnInterface` (`surfshark0`) and `kBindV4` (`10.14.0.2`) |
| `share/system/echo-torrent-engine.service.in` | `RestrictNetworkInterfaces=surfshark0`, and `10.14.0.2/32` in `IPAddressDeny` |
| `share/system/90-echo-torrent-engine` | the interface name, which NetworkManager must report as up |
| `share/system/resolv.conf` | the VPN's name servers |
| `bin/install-system` | the `# From surfshark0, …` line it looks for |

The "Connect Surfshark" button runs a command of your own, off until you set it in `~/.config/echo-torrent/echo-torrent.json`:

```json
{
  "vpnConnectCommand": ["/usr/bin/nmcli", "connection", "up", "surfshark0"]
}
```

The first item is a program's full path, the rest are its arguments; no shell is involved. `vpnStateFile`, also optional, is a JSON file of the shape `{"last": {"location": "…"}}` whose location is shown beside the VPN light. Restart Echo after a change. The tunnel is assumed to carry IPv4 only.

## Requirements

- Omarchy (Arch Linux with Hyprland), with NetworkManager, systemd 257 or newer, polkit and udisks
- Linux 6.12 or newer (Landlock)
- Qt 6.10 or newer: `qt6-base`, `qt6-declarative`, `qt6-svg`
- `curl`, `openssl`, `libevent` 2.1.13 or newer
- `bubblewrap` 0.10 or newer, `ffmpeg`, `jq`, `xdg-utils`
- `nftables`, `iproute2` and `wireguard-tools` (`wg`), for the engine's second lock
- To build and update: `base-devel`, `cmake`, `git`, `gnupg`, `openssh` (`ssh-keygen` checks release signatures), `python`

## Build and install

To look around first, with invented data and nothing installed:

```bash
git clone https://github.com/ohmygodjim/echo.git
cd echo
bin/build
ECHO_APP_FAKE=normal ./build/echo-torrent
```

The first build fetches Transmission at a pinned commit and compiles it, which takes a few minutes. To install:

```bash
cmake --install build --prefix ~/.local
systemctl --user daemon-reload
bin/install-system
```

`bin/install-system` lists what it will write as root, then asks. `--dry-run` only prints. [What it installs](docs/how-it-works.md).

The bar widget needs `echo-torrent` on your `PATH`:

```sh
mkdir -p ~/.config/omarchy/plugins
cp -r widget/echotorrent.bar ~/.config/omarchy/plugins/
omarchy bar put echotorrent.bar --section right
```

## First run

1. Connect the VPN.
2. Open Echo from the launcher. The engine is **not started at boot** (on purpose): start it from the window. `bin/install-system --enable` changes that.
3. Add a magnet link or a `.torrent` file. Echo's launcher entry handles both.

Downloads go to `~/Downloads`. To use a drive, set `downloadDir`, `moviesDir` or `mount` in `~/.config/echo-torrent/echo-torrent.json`, then restart Echo and choose "Allow folders". The engine gets the **whole drive**.

## The VPN lock, in plain words

The engine runs as a system service that is allowed to use one network interface, the VPN's. If the VPN drops, the engine keeps running so you can still manage the list, but no packet leaves. If something else takes the VPN's place, Echo stops the engine and says why. It also can't reach your own machine or local network, and it sees only the folders it was given.

The lock covers torrent traffic only. **Update checks and update downloads use your normal connection.** [The details](docs/how-it-works.md).

## Updates

Echo looks for a newer Echo or engine at most once a day (you can switch that off), and installs nothing until you ask. Transmission's security fixes do **not** arrive with `pacman`, so take engine updates when they are offered.

An Echo update is accepted only if it is a tag signed with the key in `share/echo-release.pub`. Releases are signed from 0.1.3, the first public version, and are source only: your machine builds them. Take one from the Updates button, or with `echo-torrent update --install echo`; if it changed the root-owned files, `echo-torrent update --finish` installs those.

To update by hand instead, from your checkout:

```bash
git pull
bin/build
cmake --install build --prefix ~/.local
systemctl --user daemon-reload
bin/install-system
cp -r widget/echotorrent.bar ~/.config/omarchy/plugins/
```

## Uninstall

Close Echo's window, then, from your checkout:

```bash
omarchy plugin disable echotorrent.bar
bin/uninstall-system
xargs -d '\n' rm -f -- < build/install_manifest.txt
rm -r ~/.config/omarchy/plugins/echotorrent.bar
systemctl --user daemon-reload
```

The second line removes the root-owned parts and stops the engine and the helper, the third the app's own files. Your settings (`~/.config/echo-torrent`) and downloads are left alone.

## Limits

- Built around one setup (`surfshark0` over WireGuard). Early version (0.1.3), tried on that setup only; support for other VPN setups is planned for 1.0.
- The programs and files are named `echo-torrent`; the bar widget is `echotorrent.bar`.
- The interface is in English only.
- The VPN lock doesn't protect against programs with admin rights (`root` / `CAP_NET_ADMIN`): they can change the lock, or set up an interface the engine takes for the tunnel.
- Automatic recovery after sleep (suspend/resume) is not confirmed yet.

Not affiliated with the Transmission project or Omarchy.

## Licence and credits

Echo is [MIT](LICENSE). It started from the Omarchy app templates by David Heinemeier Hansson. The engine is [Transmission](https://transmissionbt.com/), GPL-2.0 or GPL-3.0, fetched and built as a separate program: see [third-party notices](THIRD-PARTY.md).

More: [how it works](docs/how-it-works.md) · [development](docs/development.md) · [releases](docs/releasing.md) · [changes](CHANGELOG.md)
