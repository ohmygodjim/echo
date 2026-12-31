# The Echo contract

The line between the engine side (`src/`) and the window (`qml/`). The C++
headers are the exact version: `src/backend.h`, `src/types.h` and the header of
each singleton. Change them and this file together.

```
qml/  ->  Engine Torrents Details Vpn Movies Setup  <- Session ->  Backend
                                                             |- FakeBackend (ECHO_APP_FAKE)
                                                             `- RpcBackend  (echo-torrent-engine)
```

The singletons hold state and the rules common to every engine. A backend only
takes commands and reports snapshots.

## QML: `import Echo`

Bytes are bytes, rates bytes per second, times seconds, progress 0 to 1.

### Engine
| Member | Notes |
|---|---|
| `state` | `Engine.Stopped`, `Starting`, `Ready`, `Preparing`, `Error` |
| `prepareProgress` | while `Preparing`, 0 to 1 if it can be told honestly, else -1 |
| `stateText` | translated, ready to show |
| `downRate`, `upRate`, `freeBytes`, `driveMounted`, `driveName` | |
| `vpnBlocked` | the engine runs but can reach nobody: the VPN is off, or the tunnel was made anew and the engine not restarted since. Everything local still works. With the VPN on again, `startEngine()` restarts it |
| signal `driveReturned(driveName)` | the download drive is back after being gone; what ran on it is being resumed |
| `altSpeed` | writable; changes once the engine confirms |
| `driveRemovable` | a drive that can be unplugged is there |
| `addMagnet(text)`, `addFile(url)`, `pauseAll()`, `resumeAll()`, `startEngine()`, `stopEngine()` | |
| `browseTorrent()` | the desktop portal's file dialog; what is chosen is added, then `torrentFileChosen` |
| signal `actionFinished(action, ok, message)` | **every** action in the app reports here, once; `message` is translated, for a toast |

`Preparing` as the engine's state: the daemon is busy blank-filling a file and may not answer for
minutes. The list stays, its numbers are zeroed, and the torrents concerned
have the state `preparing`. `Starting` also covers "alive but not answering
yet". The engine is `Stopped` only when its process is gone.

`action` is one of `add pause resume pauseAll resumeAll verify remove
openFolder altSpeed startEngine stopEngine file option connectVpn move rename undoRename`.

`openFolder` answers when the drive does: its `actionFinished` can come seconds
after the call.

### Torrents (list model)
Roles: `hash name state progress sizeBytes doneBytes downRate upRate eta
errorText folder finished peers magnet pending filed preparedBytes prepareTotal
prepareRate prepareEta prepareAhead`. `filed` is true once the
files are in the film library. `video` is true when it holds a video file; only
then is Move to Movies offered. `eta` is -1 when unknown. `state` is a
string: `downloading seeding paused queued checking preparing error`.

**Filling.** On a drive without sparse files (exFAT, FAT), every torrent has its
files written out before it starts, whatever their size (the wanted ones, and a
skipped one that shares its last piece with a wanted one), so that the engine
never stops answering while the system zero-fills. Its state is
`preparing` while it waits or is written, and the engine stays `Ready`.
`preparedBytes` of `prepareTotal`, `prepareRate` (bytes per second),
`prepareEta` (seconds, -1 unknown) and `prepareAhead` (files queued before it,
0 for the one being written, -1 when not queued). `pause` and `remove` stop the
writing at once; `resume` leaves a filling torrent to the helper; `verify` is
refused. A failure shows as `error` with `errorText`, and `resume` tries again.

`pending` is true for something opened that the engine hasn't taken yet (it was
stopped, starting, preparing or silent). Its `state` is `queued`, its numbers
are zero, and `hash` is the info hash, or `pending-N` for a link without one.
`remove` forgets it; `pause`, `resume` and `verify` are refused. It is added
once the engine is ready, tied to the VPN and the drive is there, and only then
does its `add` report to `actionFinished`. It is kept in
`~/.config/echo-torrent/pending.json`, so closing the window forgets nothing. The
command line lists what waits and never sends it.

The helper sends what waits too, so it goes with no window open, by the same
rules (`RpcBackend::deliver`). Only the holder of `pending.send.lock` sends or
forgets an entry. One the engine refuses the helper keeps, with the reason
(state `error`), and doesn't send again; opening it again retries.

`count`, `get(hash)`, `pause(hash)`, `resume(hash)`, `verify(hash)`,
`remove(hash, trashFiles)`, `openFolder(hash)`, `magnet(hash)`.

Names, errors, comments and peers come from strangers: the backend strips
control and direction-override characters, and the window must still show them
as `Text.PlainText`. `folder` and `magnet` are raw.

A refresh never resets the model. Rows keep their order, new ones are appended.

**In a delegate use `required property var model` and `model.state`**: every
`Item` already has a `state` property, which a `required property string state`
would collide with.

### TorrentFilter (proxy, make your own)
`TorrentFilter { filter: TorrentFilter.Active; search: field.text }`, with
`count`. Filters: `All`, `Active` (moving data, checking or preparing),
`Downloading` (preparing included), `Seeding`, `Paused`. Queued and errored
torrents show under All.
Search matches the name, ignoring case. It keeps the source order.

### Details
Set `hash` (empty to stop). Everything is emptied at once on a change and fills
when the engine answers.

- `info`: `hash name folder sizeBytes uploadedBytes ratio addedAt comment
  creator pieceCount pieceSize isPrivate magnet`
- `files` (model, `count`): `fileIndex name size progress wanted priority`
  (-1 low, 0 normal, 1 high)
- `peers` (model, `count`): `address client progress downRate upRate`
- `options`: `downloadLimited downloadLimit uploadLimited uploadLimit`
  (limits in kB/s, as Transmission has them), `seedRatioMode`
  (`global custom unlimited`), `seedRatioLimit sequential honorsSessionLimits`
- `setFileWanted(fileIndex, wanted)`, `setFilePriority(fileIndex, priority)`,
  `setOption(key, value)`

### Vpn
`connected`, `connecting`, `location`, `locked`, `exposed`, `statusText`,
`connectVpn()`, and:

| Member | Notes |
|---|---|
| `lockState` | `none down applying on noTraffic mismatch failed`. **Only `on` means protected**: nothing else may say "VPN On", "Protected" or be green |
| `applying`, `applyMessage` | a change of lock is under way |
| `configured` | a VPN is locked into the engine's unit |
| `providerName`, `interfaceName` | what the root side holds; `providerName` is empty for a generic tunnel |
| `selectedInterface`, `pendingApply` | what was picked and not yet applied. Not a protection indicator |
| `canConnect`, `connectError` | whether `connectVpn()` can do anything for this VPN, and why it last failed |
| `detected`, `scanning`, `detect()` | tunnels found: `interface provider kind connected carriesPublicRoute usable unusableReason canConnect location approved onDemand` |
| `selectInterface(iface)`, `validateInterface(iface)` | the check is advisory, instant and runs nothing |
| `applyLock()`, signal `applyFinished(ok, message)` | from a click only |

`lockState` is decided in one place (`src/lockstate.h`), from evidence in which
nothing unknown counts in favour. `none`: nothing locked. `down`: locked, and
the tunnel is absent, carries no public route, or the engine is not yet proven
to be on it (stopped included). `mismatch`: the lock holds another interface
than the one with that name now. `noTraffic`: it matches and nothing comes
back. `failed`: the helper or the engine's start failed. `on`: the locked index
is the current one, the engine runs with every socket on it, the route test and
the last probe passed.
`exposed` is separate, wins, and is never `on`.

**What `on` rests on**, each asked for again as it goes, and none taken from
the app's own memory:

| Proof | From |
|---|---|
| the locked index is the interface's index now | the record, and the kernel |
| the nftables table is loaded for it | `table` in the record |
| the engine's unit is held to that interface alone | `systemctl show`, `RestrictNetworkInterfaces` |
| the running engine is the start the root side verified | the unit's `InvocationID` and the record's `invocation`; its `MainPID` |
| the watcher runs | `ActiveState` of `echo-torrent-watch.service` |
| every socket of the engine is on the tunnel | `/proc` |
| public addresses are routed into it | a route lookup (`src/vpndetect.h`) |
| something comes back through it | the probe's report, under 75 s old |

The record counts only if root alone can write it and its folder. The probe
(`src/tunnelprobe.h`) is a small process `echo-torrent confine` leaves in the
engine's unit, so it is under the same restrictions; it asks the engine's own
name servers for the root zone's name servers over the locked interface, every
30 s, and serves its report on `probe.sock` in the unit's runtime directory.
Readers verify the peer via `SO_PEERCRED`, `SO_PEERPIDFD`, and
`/proc/<pid>/cgroup` so only the engine's own unit can answer.

### Detection
`detected` lists tunnels by kernel kind (`wireguard`, `ovpn`, L3 `tun`),
whatever their names, and approved ones that are away. One is `usable` when
four public IPv4 addresses are all routed into it, asked of the kernel as the
user, so that policy rules count. Changes arrive over netlink (links,
addresses, routes, rules). Before anything is locked, `selectedInterface` is the
only usable tunnel, if there is exactly one and it isn't a mesh of the user's
own machines. Provider names are for show: NordVPN, Mullvad, Proton VPN, PIA,
Surfshark, Tailscale, wg-quick, NetworkManager, else empty.

### Setup
`needsSetup applying applyMessage lastError downloadDir downloadDirOnRemovable
downloadDirNeedsPrealloc filmsEnabled filmsDir foldersPendingApply
engineRestartNeeded lockUpdate`; `setDownloadDir(path)`, `setFilmsEnabled(on)`,
`setFilmsDir(path)`, `browseDownloadDir()`, `browseFilmsDir()`,
`runSetup(interface, provider, downloadDir, filmsEnabled, filmsDir)`,
`applyFolders()`; signals `setupFinished` and `foldersFinished` (each
`(ok, message)`),
`downloadDirChosen(path)`, `filmsDirChosen(path)` (report only: the window then
calls the setter). While `needsSetup`, nothing is written until `runSetup`
succeeds, and its arguments are what counts. `lockUpdate` is true when a
`0.1.3` legacy lock is present and should be migrated via **Update lock**,
keeping torrents, folders, and settings. An install with valid settings and
an approved lock doesn't need setup and keeps its settings. Films are on only
where the settings say so.

`applyLock()` on the locked VPN restarts the engine when the tunnel was made
anew, and asks for a new approval when something else holds its name.

The running engine is judged by the internet sockets it really has, as one of
three:

- **tied** (`locked`): every socket is on a tunnel address or loopback, the
  peer port is served on the tunnel, and LPD and port forwarding are off.
- **exposed** (`exposed`): a socket on any port is bound elsewhere, a wildcard
  included, or LPD or port forwarding is on. The window warns and offers Stop
  Engine.
- **unknown** (neither): not looked at yet, the process can't be looked into,
  restarted and not yet answering, or no peer socket to judge by. Never shown
  as locked.

Nothing is added or resumed unless the engine is tied, or (the VPN-off case) its
`settings.json` is tied and no socket outside the tunnel is seen. It is looked at
again at the moment of sending. `resume` then fails with the reason; adds wait
in the list and go once the engine is verified. Pause, stop and remove are
always allowed. A daemon that is only silent keeps its verdict.

`connected` means the tunnel's interface exists and holds its address.

The VPN need not be up for the engine to run: its service is restricted to
the tunnel by the kernel (RPC is a Unix socket). `Engine.vpnBlocked` says when that leaves
it reaching nobody.

`connectVpn()` is called **only from an explicit click**, never on start, a
state change or a retry. The real backend runs one program with its arguments,
no shell and no input, killed after 90 s: `vpnConnectCommand` from
`echo-torrent.json` if set, else `nmcli connection up uuid …` for a
NetworkManager profile, else `nordvpn connect` or `mullvad connect`. Nothing
else is guessed, and `canConnect` is whether there is such a command. A failure
is told in plain words, without repeating a provider's output. `vpnStateFile`
only names the location shown.

### Movies
- `suggest(hash, folderName = "")` returns `{folderName, targetPath, exists,
  note}`, or `{}` for an unknown hash. Pass the edited name to preview it.
- `move(hash, folderName)`; signals `moved(hash, targetPath)` and
  `moveFailed(hash, message)`; `movingHash` while one runs.
- signal `suggestionChanged(hash)`: `suggest` would now answer differently. The
  resolution and HDR tags come from ffprobe, so they can arrive after the first
  call; a window showing a suggestion the user hasn't edited should ask again.
- A folder name may not hold `" * / : < > ? \ |` or control characters, or end
  in a dot.
- `autoRename` (writable, on by default): rename finished films automatically.
- `note`: the newest rename or offer not yet dismissed, `{}` for none.
  `renameInfo(hash)` gives the same for one torrent: `{hash, state, from, to,
  reason, single, manual, dismissed}`, `state` one of `renamed offer undone`.
  Signal `renamesChanged`.
- `rename(hash, name)`, `undoRename(hash)`, `dismissRename(hash)`. The first two
  end in `actionFinished` (`rename`, `undoRename`).

### Renaming finished films

The helper does every rename (`keepernames.cpp`), the clicked ones included, so
it happens with the window closed. The name is `Title (year) (2160p) (DV)`, the
tags read from the video itself. A folder torrent's folder is renamed by the
engine; a single file is moved by the engine into a new folder beside it.
Nothing is copied, deleted or written over.

- Only what finishes after the helper first looked, and while the switch is on.
- By itself only for one video holding 80% of the video bytes, at least 50
  minutes by ffprobe, with a title and a year (1900 to next year). Never for
  TV markers, discs split in parts, images, programs, or more
  than a fifth audio or books (`names.cpp`).
- Offered instead when it looks like one film but: no year, a disc folder, much
  other video, "Episode N", a name that says collection, trilogy or
  anthology (with several videos: left alone), ffprobe failed, or the name is
  taken. A title known to end in a year (`movienames.cpp`) with no other year
  has no release year.
- Waits for: all wanted files under their final names, no fill, move or
  engine update, the drive there, and, for a torrent that runs, the VPN check.
- `ffprobe` is only run shut in by `bwrap` (`movienames.cpp`): that one file,
  `/usr`, no network, 2 GiB, 20 s of CPU, 30 s in all. Without it, or if it
  fails, the name is only offered.
- A rename cut short is dropped if its download folder is deleted; an
  unplugged drive is waited for.
- `names.json` (beside `prepare.json`) holds the records, the window's requests
  and a journal of the rename under way. The disk is believed: a rename cut
  short, or one the engine lost in a crash, is finished or rolled back.
- A running torrent is stopped and started after, so that the engine writes the
  new name down. A paused one stays paused.

### Theme
`accent`, `accentForeground`, `background`, `foreground`, `colors` (every key of
`colors.toml`), `light`, `radius` (Hyprland's rounding), `textSize` (`[font]
base-size` of `shell.toml`), `omarchyTheme` (the colours are an Omarchy
theme's), `animations` (Hyprland's `animations:enabled`,
which `omarchy toggle animations` turns off), `reducedMotion` (animations off,
or the desktop asks for less motion: nothing should move). All live. The font
is `monospace`, which is Omarchy's.

## Writing a backend

Implement `Backend` in `src/` (start from `rpcbackend.{h,cpp}`).

- Never block. Answer through signals.
- `setVisible(false)` asks for slower polling.
- `start()` leads to `engineChanged`, `vpnChanged`, `setupChanged`,
  `torrentsChanged` and then
  `ready()`, once, even when the engine is stopped or unreachable. The command
  line waits for `ready()` (10 s) and prints or acts on what it has by then.
- Every action ends in exactly one `actionFinished`. `moveMovie` also ends in
  `movieMoved`. `movieSuggestionChanged` is optional.
- `torrentsChanged` and `detailsChanged` carry whole snapshots.
- Hashes are lowercase hex.
- `suggestMovie` is synchronous: answer from what is already known, nothing slow.
- The command line runs in its own process with its own backend, so the engine,
  not the window, holds the truth.
- Tests use `FakeBackend`, a stand-in server, or a throwaway daemon of their
  own, never the user's.

## Command line

Parsed before any GUI starts.

```
echo-torrent [open] [MAGNET|FILE.torrent ...]
echo-torrent status [--json]          (always JSON)
echo-torrent pause HASH | resume HASH | pause-all | resume-all
echo-torrent self-test                    from the engine's unit: is it really shut in?
echo-torrent engine-check                 may the engine be started?
echo-torrent prepare                      the helper: fills files, watches drives
echo-torrent --help | --version
```

Exit 0, or 1 with the reason on stderr.

`engine-check` is for the engine's service to run first (`ExecStartPre`). It
refuses unless Echo's `settings.json` is safe (below), the download drive is
mounted and the download folder is there. Run by the service, unsafe settings
are first set right. The VPN need not be up. Run by the service, it also
moves the settings' RPC socket into the service's runtime directory and records
which interface the tunnel is. It needs no display and no running engine. The
Start Engine button asks the same, without the last part.

`prepare` is run by `echo-torrent-prepare.service` (a user unit), started by
the window if it isn't running. One at
a time, and it survives the window closing. With no engine and nothing queued it
sleeps until the engine's folder appears, a job is queued or a drive comes or
goes; an idle engine is asked every 15 seconds, one with something running on a
removable drive every 3. Under `ECHO_APP_CONFIG_DIR` it instead leaves half a
minute after there is nothing to do.

`status`:

```json
{"engine": "ready", "engineText": "Ready",
 "vpn": {"connected": true, "locked": true, "exposed": false, "blocked": false, "location": "Amsterdam",
         "statusText": "…", "lockState": "on", "configured": true, "provider": "Surfshark",
         "interface": "surfshark0", "pendingApply": false},
 "driveMounted": true, "driveName": "Library", "driveRemovable": true, "down": 0, "up": 0, "active": 0,
 "torrents": [{"hash": "…", "name": "…", "state": "seeding", "progress": 1,
               "sizeBytes": 1363148800, "doneBytes": 1363148800,
               "down": 0, "up": 0, "eta": -1, "pending": false, "preparedBytes": 0, "prepareTotal": 0,
               "prepareRate": 0, "prepareEta": -1, "prepareAhead": -1, "error": ""}]}
```

`engine` is `stopped starting ready preparing error`; `active` counts what the
Active filter shows.

A torrent's `sizeBytes` and `doneBytes` are whole bytes, and `doneBytes` out of
`sizeBytes` agrees with `progress`. Both count the files wanted, plus anything
already downloaded of the others. `sizeBytes` is 0 while the size isn't known
(a magnet without its file list, or one the engine doesn't have yet). While
`state` is `checking`, `doneBytes` follows the check, as `progress` does.

`blocked` is true whenever the engine runs and `lockState` isn't `on`. `status`
never waits on a traffic probe.

## The root side

The app asks `/usr/lib/echo-torrent/echo-lock` through `pkexec`
(`src/rootside.h`). The helper treats every value as hostile and checks it
again; the user is `PKEXEC_UID`, never an argument; no value reaches a shell.

```
echo-lock setup --interface=IF --downloads=DIR [--films=DIR]
echo-lock approve --interface=IF
echo-lock folders --downloads=DIR [--films=DIR]
```

Switching between approved VPNs is `echo-torrent-use@<user>:<id>.service`
(no password; polkit lets a user start their own only). `IF` is
`[A-Za-z0-9_=+.-]{1,15}`, not `.`, `..` or starting with `-`. `DIR` is absolute
and clean, with no control characters and no hidden component.

Each user has their own engine (`echo-torrent-engine@<user>`), approvals
(`/etc/echo-torrent/<user>/`), record and table (`echo_torrent_<uid>`), and
socket. Nothing one user can ask for names another.

`/run/echo-torrent/<user>/tunnel.json`, world-readable, written by root:

```json
{"schema": 1, "name": "nordlynx", "kind": "wireguard", "identity": "key",
 "ifindex": 7, "v4": "10.5.0.2", "dns": ["103.86.96.100"], "state": "locked",
 "table": true, "invocation": "…32 hex digits…", "reason": ""}
```

`kind` is `wireguard`, `ovpn` or `tun`, `state` is `locked` or `failed`.
`identity` is `key`, `nm` or `unchecked` (below). `invocation` is the engine
start the check was made for. `table` says whether the engine's nftables table
is loaded, which only root can see: `on` needs it `true`. While the tunnel is
away `ifindex` is 0 and `v4` empty. A record whose `ifindex` isn't the
interface's current one is stale and never gives `on`. `reason`, when present,
is why the engine was stopped or refused, to be shown as plain text.

### What it protects against

Accidents, VPN clients and unprivileged programs: a VPN that drops, returns,
moves or is replaced, a firewall that is flushed or added to, a program that
makes an interface under the VPN's name (as a user can through
NetworkManager). **Not against root or a program with `CAP_NET_ADMIN`**: it
can make an interface with any number and name, change the table or delete it,
and no lock on the same machine can stand against that.

### What an approval is held to

The interface's name and kind, and:

- **WireGuard**: its own public key. Nobody can give an interface that key
  without the private one. The name, a NetworkManager profile, a firewall mark
  or a running provider daemon prove nothing, so none of them is taken instead:
  a provider that changes its key (some do at each connection) needs one new
  approval, with the password.
- **OpenVPN and other tun made by NetworkManager**: the profile's UUID.
- **Other tun**: no identity to check (`unchecked`, said at approval). Only a
  privileged program can make such an interface, outside NetworkManager.

What remains possible: a local user allowed to edit a NetworkManager profile
that was approved can change where it leads. A privileged VPN client decides by
itself where its unchecked tunnel leads.

### Folders

In the user's home (not hidden, never the home itself) or in a folder on a
drive under `/media`, `/mnt`, `/run/media/<user>` or `/srv` (never the whole
drive), with no link on the way and nothing on the way that others can change.
An approval is the file system (its UUID; type and source for one without, as a
network share) and the place on it, not the device: a drive plugged in again
works, another one at the same path does not. `echo-lock verify` compares them
at each start and `echo-torrent confine` holds the engine's own view to what
was compared.

### The lock's life

Two layers hold: the unit's `RestrictNetworkInterfaces` (kernel, per cgroup;
the shipped unit names an interface nothing can have) and the user's nftables
table, pinned to the tunnel's index and the engine's cgroup.

| State | Who changes it | If whoever is changing it is killed there |
|---|---|---|
| Nothing approved: the unit can't start | `setup` | Nothing was written before the password. Part written: put back on a failure; after a kill, the unit still names only what is approved or nothing |
| A change (approve, switch, folders): engine stopped, files replaced one at a time, reload, start | the helper, one change at a time (`flock`) | Engine stays stopped or starts through every check below. Each file is replaced whole; a drop-in only ever adds to the shipped restriction |
| Starting: self-test, `verify` (its own unit, restarted never joined), `confirm`, settings check | systemd | No engine. `confirm` wants a record with this start's `invocation`, written last by `verify`, and a table naming this cgroup |
| Running on the tunnel | watcher | Watcher gone: every engine stops with it (`BindsTo=`); its next start brings back those that ran |
| Server moved (same tunnel): table loaded anew in one step, engine stays | watcher | Table and pin differ: next round stops and restarts the engine |
| Tunnel off, down or not the way out: engine up, table drops all of it | watcher (shuts first, records second) | Old table holds: its index is the only way out, and it is gone or approved |
| Tunnel back, made anew, or changed address: stop, write, reload, start | watcher | Stopped or checked again; the watcher's restart starts what ran |
| Something else under the name: shut in, `failed`, only the password approves it | watcher, `verify` | Every start checks again and loads a table that drops all |
| Table changed or flushed: record says so, table shut, engine stopped and started again | watcher | As above |
| The watcher couldn't check: engine stopped, marked to come back, `reason` set | watcher | Tried again each half minute |
| Engine stopped or crashed: its open connections closed; table kept | systemd (`drop`) | Table drops what was left to send |

Under no state does the engine run on a table made for another start: `verify`
compares the start's number and cgroup before and after its work.

The engine's unit starts through `echo-torrent confine`, which starts the
traffic probe. Root steps in the unit (`+`) still see its empty `/run`, so
systemd's two sockets are bound in read-only, and the user's record folder
(root's, which the engine can't write).

## Updates and packaged copies

`Updates.packaged` is true in a copy built with `ECHO_TORRENT_PACKAGE_UPDATE`
(the package manager's command). Such a copy installs no update:
`install("echo")` and `install("engine")` go to `Ready` with the command in
`progressText`. Its `system` item has `latest` `""` (system files old),
`"folders"`, or `"restart"` (the engine has run since before an upgrade);
"Finish update" handles all three, the last without a password.
`update --check --json` adds `packaged` and `howToUpdate`.

## Single instance

The first window owns `echotorrent.App` on the session bus. A later launch
calls `open(targets, activationToken)` on `/echotorrent/App` and exits.
`ECHO_APP_SERVICE` overrides the name for tests and side-by-side development.

## Fake scenarios (`ECHO_APP_FAKE`)

| Name | What it shows |
|---|---|
| `empty` | ready, no torrents |
| `normal` | eight torrents in every state, moving numbers, a very long and two right-to-left names, one film to file |
| `preparing` | engine preparing |
| `filling` | one file being filled, one queued behind it |
| `drive-returns` | the drive is gone, then comes back and says so |
| `vpn-down` | VPN off, nothing moving; `connectVpn()` fixes it |
| `drive-missing` | download drive gone |
| `engine-stopped` | `startEngine()` brings up `normal` |
| `error` | the engine failed |
| `exposed` | a running engine not tied to the VPN |
| `vpn-back` | the VPN is on again but the engine must be restarted; `startEngine()` does |
| `pending` | engine stopped, one torrent waiting for it |
| `renamed` | `normal` with the film renamed, to be undone |
| `rename-offer` | `normal` with a name offered for the film |
| `first-run-one` / `-many` / `-none` | nothing set up; one VPN, four (one unusable, one of kind `ovpn`), none |
| `only-meshnet`, `only-tailscale` | nothing set up, and the one tunnel can't be used |
| `vpn-nord` | locked to NordVPN |
| `vpn-unmanaged` | a generic `wg0` that is off and Echo can't connect |
| `vpn-pending` | locked to Surfshark, NordVPN picked; `applyLock()` switches |
| `vpn-applying`, `vpn-mismatch`, `vpn-notraffic`, `vpn-failed` | that `lockState` |
| `vpn-unfiltered` | `failed`: the engine runs without its nftables table |
| `vpn-cancelled` | like `vpn-pending`; every password step is cancelled |
| `folders-pending` | folders wait to be allowed |
| `ssd-minimal` | an internal disk, films off |

The fake keeps its state per process and touches no file, daemon or network.

## The real engine

| What | Where |
|---|---|
| Echo's settings, optional | `~/.config/echo-torrent/echo-torrent.json`: `downloadDir`, `moviesDir`, `mount`, `filmsEnabled`, `vpnConnectCommand`, `vpnStateFile` |
| The daemon's `-g` directory | `~/.config/echo-torrent/engine/` (never `~/.config/transmission`) |
| RPC | the Unix socket named by that `settings.json`: `/run/echo-torrent-engine/rpc.sock` |
| Engine | `echo-torrent-engine@.service`, a system unit (`share/system/`) |
| Its folders | `/etc/echo-torrent/folders.json`, written by `echo-lock` |
| Helper | `echo-torrent-prepare.service`, a user unit |
| Helper's queue and drive notes | `~/.config/echo-torrent/prepare.json` |
| Its progress | `$XDG_RUNTIME_DIR/echo-torrent/prepare.json` |
| Magnets waiting for metadata on exFAT | `~/.config/echo-torrent/staging/` |

- `downloadDir` defaults to `~/Downloads`. `moviesDir` defaults to `Movies` at
  the root of the download drive, or `~/Videos/Movies` without one. `mount` is
  the mount point that must be present; by default it is read from a folder
  under `/run/media`, `/media` or `/mnt`. A missing download folder is never
  created; the film library is, by the first move. A `echo-torrent.json` that can't be
  read, or a folder in it that isn't an absolute path, stops adding, moving and
  starting the engine rather than falling back to the defaults.
- After a move a running torrent is stopped and started again: the daemon only
  writes its new folder to disk then, or minutes later.
- **Drives.** Told by the mount table and the filesystem's UUID, not by whether a
  path exists. On loss everything on the drive is stopped and what was running
  or incomplete is noted; finished films and paused torrents are not. When the
  same filesystem is back those noted are verified and resumed. Nothing is
  written to a mount point with nothing mounted on it.
- **Filling** only ever appends from a file's current end to its final size. It
  never truncates, never writes below the current size, leaves alone a file that
  exists under its final name, refuses links, and checks before every batch that
  the file is still the one it opened. Free space is checked first.
- **What the engine reaches.** The unit shuts it into the folders
  `echo-lock` checked ([how-it-works.md](how-it-works.md)). Echo refuses to start the engine, add or
  move when `downloadDir` or `moviesDir` is outside them, and offers the
  in-app "Allow folders" action. The updater offers it too: a `system` item whose
  `latest` is `folders`, shown as "Allow folders" (empty: the system files are
  old, "Finish update"). The engine's answers are not trusted either: Echo and the helper
  write, move and trash only inside the download folder or drive, the film
  library and staging.
- The unit starts the daemon as `echo-torrent confine ENGINE ...`, which has
  Landlock shut abstract Unix sockets and signals to other programs, then runs
  it. It runs nothing if it can't.
- `settings.json` is written by the window's first run (or `startEngine()`).
  Without it the unit does not start.
- **Safe settings** (`enginepolicy.h`): JSON the daemon certainly parses, every
  key once in either spelling (`lpd-enabled`, `lpd_enabled`), a `unix:` RPC
  address, socket mode `0600`, the tunnel's bind addresses, local discovery and
  port forwarding off in so many words, and no password, proxy, script, watched
  folder or announced address. Unsafe ones are repaired, not only refused, so
  nobody has to edit the file: by `startEngine()` and by the unit's check, only
  while no daemon runs. Safety keys get Echo's values, the rest is kept, a file
  that can't be parsed is replaced, and the old one stays beside it as
  `settings.json.before-repair-<time>`.
- The sockets are read from `/proc/<pid>`, so the engine must run as the same
  user with no extra capabilities, or it stays unknown and nothing starts.
- Bind addresses and preallocation are in `src/enginepolicy.h`.
- `ECHO_APP_CONFIG_DIR` moves Echo's directory, for trying things against a
  daemon of your own; systemd is then left alone, Start Engine runs
  `echo-torrent-engine` itself and the helper is started directly. Such a daemon
  has no kill switch.
- A torrent that never downloaded anything loses only its entry, even with
  "trash files": whatever has its files' names was there before. The daemon
  renames a same-named file that doesn't match to `.part` on adding it; removing
  such a torrent gives the name back.
- Removing with the files stops the torrent, moves its files to the trash and
  only then removes it. Transmission's own permanent delete is never used.
  Files another torrent also uses are kept, and so is everything on a drive
  with no trash, or behind a linked folder below the download folder.
- Filing a film refuses, before asking anything of the daemon, a name already
  there in any letter case, another drive, files another torrent uses, and a
  torrent whose folder holds the library. The film's folder is made just before
  the daemon is asked, so nothing that turns up meanwhile is written over.
