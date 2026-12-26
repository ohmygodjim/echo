# How Echo works

## What gets installed as root

`bin/install-system` adds the engine as a **system** unit, because only there
can it be held to the VPN (see below), and enables your own helper unit from
login. The engine is enabled at boot only with `--enable`; `--dry-run` only
prints. `bin/uninstall-system` takes it all out again. It installs:

| File | What it is |
|---|---|
| `/etc/systemd/system/echo-torrent-engine.service` | the engine, as you, restricted to `surfshark0`, and shut into its own folders (see below) |
| `/usr/lib/echo-torrent/engine-lock` | the engine's second lock: loads an nftables table before it starts, closes what it leaves behind when it stops |
| `/etc/systemd/system/echo-torrent-engine-lock.service` | puts that table back if it is removed or changed; runs while the engine does, which stops without it |
| `/etc/echo-torrent/folders.json` | the folders the engine was let into, for Echo to read |
| `/etc/echo-torrent/resolv.conf` | the VPN's name servers, seen by the daemon only |
| `/etc/NetworkManager/dispatcher.d/90-echo-torrent-engine` | restarts a running engine when the tunnel comes up |
| `/etc/polkit-1/rules.d/49-echo-torrent-engine.rules` | lets you start, stop and restart that one unit |

### What protects what

- **VPN kill switch.** The kernel drops every packet of the engine that isn't on
  the tunnel, whatever its settings say. Loopback is shut too, so what a torrent
  names can't reach services on this machine or your own networks. With the VPN off the engine
  still runs: the list, moves and removals work, and nothing connects.
- **The second lock.** systemd's restriction alone is not enough: at every
  `daemon-reload` (any package update does one) it looks the name `surfshark0`
  up again, and it is gone as soon as the service stops, while the kernel may
  still be sending what the engine had queued. So an nftables table (`inet
  echo_torrent`, matching the engine's cgroup) lets its packets leave only by
  the tunnel that was there when it started, and what is still queued is thrown
  away at stop. The engine doesn't start without it, and stops if the unit
  watching it does. A table that is flushed away or changed is put back for
  that same tunnel; if another interface holds the name, the engine is
  restarted where NetworkManager connected it (as after any reconnect) and
  otherwise stopped, and Echo says why. A new address of the VPN's server is
  let by. To know the tunnel again, Echo gives the interface an alias. Other
  tables are not touched. A WireGuard tunnel's own encrypted packets are let by
  to its peer's address and port alone, which `wg` (wireguard-tools) names.
  Another program may still use the tunnel's address by another interface; only
  what no program holds any more is shut in. Not covered: an interface that
  takes the name `surfshark0` and is there when the engine *starts* (or
  restarts) is taken for the tunnel by both locks, and between a firewall flush
  and the table's return only systemd's restriction holds. Echo does not
  protect against programs with admin rights: they can take over the
  interface's number and name, or change the lock itself.
- **Your files.** The engine sees an empty home, `/run` and `/tmp`, and a
  read-only system, and can't reach abstract sockets. It can write its own settings folder, the staging folder,
  the download folder and the film library. It can't see your keys, settings,
  browser profiles or other processes, or reach the session bus, your systemd,
  the system bus or services on this machine or your own networks. A folder on a
  drive under `/media`, `/mnt` or `/run/media` means **the whole drive**, so
  that ejecting, replugging and moving films keep working.
- **Changing folders.** `bin/install-system` writes the folders into root's
  unit after checking them. After changing `downloadDir`, `moviesDir` or `mount`,
  restart Echo: it says the engine isn't allowed there and offers "Allow
  folders", which runs the installer again (as does `echo-torrent update --finish`,
  or `bin/install-system` from the source). Folders in
  a hidden folder of your home, reached through a link, or elsewhere than your
  home or `/media`, `/mnt`, `/run/media`, `/srv` are refused.
- **No freeze on exFAT.** Drives without sparse files get a big file written
  out before the torrent starts (by `echo-torrent prepare`), so the daemon never
  stops answering to do it.
- **Unplugged drives.** What was on the drive is stopped; when the same drive is
  back, what was running is checked and resumed. The helper does this with or
  without a window: `bin/install-system` enables it from login, and Echo starts
  it if it isn't running. The engine starts without the drive too, with what
  was on it paused.
- **Ejecting.** The eject button (window, bar widget or `echo-torrent eject`)
  pauses what is on the drive, waits until nothing has a file open there
  (restarting the engine if it won't let go), unmounts it through udisks as you
  and says it is safe to unplug. If another program is using the drive, it says
  which and leaves the drive mounted. It ejects the one drive named on the
  button; if another partition of the same disk is still mounted, it names it
  and doesn't call the disk safe to unplug. What was running resumes when the
  drive is back.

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

**Finishing an update.** The parts that need root (the engine's unit and what
goes with it) are never changed by an update on its own. When a new Echo
carries different ones, Echo says so and offers "Finish update", which runs
`bin/install-system` in a terminal, where it lists what it writes and asks.
Until then Echo doesn't call itself up to date. The same
step, offered as "Allow folders", follows a change of download folder or film
library that the engine's unit doesn't cover. An update cut off by a crash or
a power cut is verified, or the old version put back, the next time Echo or its
helper starts.

Before anything runs as root, "Finish update" checks the downloaded system
files against the signed release again, runs exactly the bytes it checked, and
`bin/install-system` shows how each root-owned file would change before it asks.

