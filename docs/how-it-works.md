# How Echo works

## What gets installed as root

Echo's engine runs as a **system** unit (`echo-torrent-engine@.service`),
because only there can it be held to the VPN (see below), alongside
`echo-lock` and `echo-torrent-watch.service`. The setup card in Echo (via
polkit) configures your VPN and allowed folders, or migrates a `0.1.3` install
with **Update lock** (removing the legacy `inet echo_torrent` table while
keeping torrents, folders, and settings). `bin/remove-system` takes it
all out again. It installs:

| File | What it is |
|---|---|
| `/usr/lib/systemd/system/echo-torrent-engine@.service` | the engine, as your user, restricted to the chosen VPN tunnel (`RestrictNetworkInterfaces=`), and shut into its own folders (see below) |
| `/usr/lib/echo-torrent/echo-lock` | the privileged lock helper: validates VPN identity (WireGuard/OpenVPN/NetworkManager), loads the dual-hook nftables table before the engine starts, and closes what it leaves behind when it stops |
| `/usr/lib/systemd/system/echo-torrent-watch.service` | watches links, addresses, routes, rules, nftables and mounts; reconciles the lock and stops the engine if the tunnel drops or can't be verified |
| `/etc/echo-torrent/<user>/` | per-user VPN and allowed-folder config (`folders.json`, `vpn.json`, etc.) |
| `/run/echo-torrent/<user>/held.json` | per-user runtime snapshot of the folders held by the lock (alongside per-user lock `.lock.<uid>`) |
| `/usr/share/polkit-1/actions/echotorrent.lock.policy` | polkit actions for managing the lock, folders, and engine unit |

### What protects what

- **VPN kill switch (any VPN).** Echo locks the engine to the VPN interface you
  pick in Settings (WireGuard, OpenVPN, NetworkManager-managed tunnels, or a
  manual interface). The kernel drops every packet of the engine that isn't on
  that tunnel, whatever its settings say. Loopback is shut too, so what a torrent
  names can't reach services on this machine or your own networks. With the VPN off the engine
  still runs: the list, moves and removals work, and nothing connects.
- **Layered lock (`systemd` + `nftables` + watcher).** `systemd`'s
  `RestrictNetworkInterfaces=` alone is not enough: at every `daemon-reload`
  (any package update does one) it looks the interface name up again, and it is
  gone as soon as the service stops, while the kernel may still be sending what
  the engine had queued. So `echo-lock` loads a per-user `nftables` table
  (`inet echo_torrent_<uid>`) with dual-hook `tag` and `judge` chains matching
  the engine's cgroup, letting packets leave only through the exact verified
  tunnel (checking WireGuard/OpenVPN/NM identity), and throws away queued
  packets at stop.
  `echo-torrent-watch.service` continuously watches links, addresses, routes,
  rules, `nftables` and mounts (with a child-tracked hang cutoff) so a firewall
  flush or tunnel drop triggers an immediate reconcile or stop. The engine unit
  uses `NoExecPaths=/` to block RPC script execution and `TimeoutStopSec=60` so
  in-flight resume data can flush cleanly; when the lock is cut, nftables
  isolation takes effect immediately rather than waiting for the stop timeout.
  The traffic probe reports over `probe.sock`, verified with `SO_PEERCRED`,
  `SO_PEERPIDFD`, and `/proc/<pid>/cgroup`.
  (Known limit: a hostile program already running as your user could mount a
  FUSE filesystem inside an allowed folder after the engine starts and run a
  binary there; that could only spoof the UI's `probe.sock` status, never
  bypass the kernel VPN/`nftables` lock.)
  Privilege (`root` / `CAP_NET_ADMIN`) stays strictly
  in `echo-lock` and its watcher unit; the Echo app and engine never run as root.
- **Your files.** The engine sees an empty home, `/run` and `/tmp`, and a
  read-only system, and can't reach abstract sockets. It can write its own settings folder, the staging folder,
  the download folder and the film library. It can't see your keys, settings,
  browser profiles or other processes, or reach the session bus, your systemd,
  the system bus or services on this machine or your own networks. The engine
  only gets your **chosen folders** (Downloads and, if enabled, the film
  library) bound into its own mount namespace, so other folders on the same
  drive and other drives stay hidden behind read-only tmpfs mounts.
- **Changing folders (no terminal needed).** `echo-lock` writes the folders into root's
  unit drop-in after checking them. After changing `downloadDir`, `moviesDir` or `mount`,
  restart Echo: it says the engine isn't allowed there and offers the in-app
  "Allow folders" button, which calls `echo-lock` through polkit. Folders in
  a hidden folder of your home, reached through a link, or elsewhere than your
  home or `/media`, `/mnt`, `/run/media`, `/srv` are refused.
- **No freeze on exFAT.** Drives without sparse files get a big file written
  out before the torrent starts (by `echo-torrent prepare`), so the daemon never
  stops answering to do it.
- **Unplugged drives.** What was on the drive is stopped; when the same drive is
  back, what was running is checked and resumed. The helper does this with or
  without a window: Echo enables and starts `echo-torrent-prepare.service` when
  needed. The engine starts without the drive too, with what
  was on it paused.
- **Unplugging.** Unmount or eject the drive from the file manager or the
  system menu. The engine's folder mounts live inside its own mount namespace,
  so the unmount succeeds at once; the watcher sees it and restarts the engine,
  which takes a few seconds to flush and let go of the drive. Wait those
  seconds before pulling the cable, especially on exFAT. What was running
  resumes when the drive is back.

## The engine

`echo-torrent-engine` is Transmission's daemon, built from the official git
repository at the release commit `engine/version.cmake` pins, and installed in Echo's own
`lib/echo-torrent/`. It is a separate program, with Echo talking to it over a Unix
socket, and it keeps Transmission's peer id so trackers accept it. Transmission
is GPL-2.0 or GPL-3.0 (parts MIT); its licence texts and the source's version and
address are installed in `share/licenses/echo-torrent/engine` ([engine/NOTICE](../engine/NOTICE)).

Its libraries are built in, at the commits Transmission's source records, except
`curl`, `openssl` and `libevent`: those are the system's. Transmission's own
copy of libevent is 2.1.12, which has known holes (CVE-2026-63379 and others,
fixed in 2.1.13); with the system's, fixes arrive with `pacman -Syu` and reach
the engine when it next starts, with nothing to rebuild. If an upgrade ever
moves to a new series (2.2 has another library name), Echo says the engine needs
rebuilding and names the library; `bin/update-engine --rebuild`, then
`cmake --install`, repairs it.

## Updates

Security fixes to Transmission no longer arrive with pacman. Echo looks at most
once a day (switch it off in the window's Updates panel) and offers what it
finds; nothing is installed until you ask. A new engine is tried before it
replaces the old one, and put back if it doesn't work.

**Whose code runs when you click Update.**

- *Echo itself* comes from Echo's repository on GitHub, whose address is
  compiled into the app (https or ssh only, with your own git login;
  `echoRemote` in `updates.json` names another). The installed app never looks
  in the folder it was built from. A release is a tag signed with Echo's release key,
  whose public half (`share/echo-release.pub`) is compiled into the app you
  have. Nothing is built, and no system file is kept, unless that key signed
  exactly that tag name and commit.
- *The engine.* Transmission's signatures on release commits: 4.0.0 is signed
  by GitHub (its old key), 4.0.1 to 4.0.5 aren't signed, 4.0.6 is signed by a
  maintainer, and 4.1.0 to 4.1.5 are signed by GitHub's web-flow key, with no
  signature of a maintainer's on tag or tarball. GitHub's signature says a
  commit was made on GitHub, not who approved it.

What Echo holds the engine's source to:

- it comes only from `github.com/transmission/transmission` over https, as one
  exact commit, with its submodules at the commits that commit records and only
  from addresses listed in `engine/fetch-source.py`;
- git runs with none of your settings or hooks, and every repository is checked
  with `git fsck`;
- the version in `engine/version.cmake` is fixed by its commit id;
- a newer version is built only if its tag still names the commit it named when
  Echo first saw it, and that commit is signed by a key kept in `engine/keys/`
  (GitHub's, or that maintainer's), checked on this machine.

Someone who took over the project on GitHub could still publish a release that
passes.

**Updates don't go through the VPN lock.** The kill switch is on the engine's
unit. Looking for updates and downloading them are Echo's own https and git
traffic, not torrent traffic, and use whatever connection you have: GitHub sees
your address, as it would from a browser.

**Finishing an update.** Packaged installs (`pacman` / AUR) update `/usr` directly;
if an engine is already running during `post_upgrade`, the watcher is left running
so active downloads are not interrupted and switches to the new version once
downloads stop or you restart Echo / `echo-torrent-watch.service`. Source installs
rebuild and apply updated system files with `sudo cmake --install build --prefix /usr`.
The "Allow folders" step follows a change of download folder or film library
that the engine's unit doesn't cover. An update cut off by a crash or a power
cut is verified, or the old version put back, the next time Echo or its helper
starts.

## Removing it

`bin/remove-system`, run as root by `bin/uninstall` and by the package's
`pre_remove`, stops Echo's services and helpers and removes what is root's. It
goes by name: units and drop-ins under `/etc/systemd/system` and
`/run/systemd/system`, polkit rules and NetworkManager scripts with
`echo-torrent` in their names, `/etc/echo-torrent`, `/run/echo-torrent*`,
`/var/lib/echo-torrent`, `/usr/lib/echo-torrent/echo-lock` and nftables
tables named `echo_torrent*`. A new root-side file named that way needs nothing
more.

A root-side file that is the same for every user belongs to the install
instead: `share/system/echo-lock` goes to `lib/echo-torrent/`,
`share/system/*.service` and `*.timer` to `lib/systemd/system/`, and `*.policy`
to polkit's actions (`CMakeLists.txt`).
