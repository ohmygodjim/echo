# Echo 1.0 UI ↔ Backend Contract

This document defines the minimal, backward-compatible extensions the Echo 1.0 UI
expects from the C++ backend and CLI status JSON. Existing QML singleton names,
properties, invokables, and signals stay unchanged unless noted below.

## 1. `Vpn` singleton extensions (`src/vpn.h`)

Keep all existing properties (`connected`, `connecting`, `location`, `locked`,
`statusText`, `exposed`) and `connectVpn()` unchanged.

- `connected` alone never means protected: show `"VPN On"` only when `lockState == "on"`.
- `connectVpn()` acts on the locked provider, or before setup on the selected one.

### New properties (`NOTIFY changed`)

| Property | Type | Meaning |
| --- | --- | --- |
| `lockState` | `QString` | From root-written state checked live: `none`, `down`, `applying`, `on`, `noTraffic`, `mismatch`, `failed`. |
| `applying` | `bool` | A lock change is in progress (distinct from `Setup.applying`). |
| `applyMessage` | `QString` | Progress text while applying (e.g. `"Applying VPN lock…"`). |
| `configured` | `bool` | `false` on first run until a VPN interface is locked into the engine unit. |
| `providerName` | `QString` | Recognised provider name, or `""`. `kind` (`wireguard`/`ovpn`/`tun`) labels generic ones. |
| `interfaceName` | `QString` | Interface the **root side** has locked (from `tunnel.json`), never app intent. |
| `selectedInterface` | `QString` | Chosen interface pending root apply; equals `interfaceName` when in sync. |
| `pendingApply` | `bool` | `selectedInterface != interfaceName`; not persisted. It is **not** a protection indicator. The old lock holds until the engine is stopped for the change. |
| `canConnect` | `bool` | `true` only when Echo has a safe connect command for the active provider; `false` for unmanaged or GUI-only tunnels. |
| `connectError` | `QString` | Plain-language last connect error (e.g. `"Could not connect NordVPN — check sign-in."`), cleared on next attempt or connect. |
| `scanning` | `bool` | `true` while `detect()` is scanning. |
| `detected` | `QVariantList` | Candidate tunnels returned by `detect()`. |

`lockState` semantics:
- `none`: nothing approved (also when only Meshnet/Tailscale without exit node is present; they appear in `detected` as unusable).
- `down`: approved, tunnel absent or no public route.
- `applying`: lock change in progress.
- `on`: locked ifindex equals the current one, the firewall layer is active, engine up with it, route test and last probe pass.
- `noTraffic`: lock matches, probe fails.
- `mismatch`: tunnel present but the lock holds another index or fails identity (reconnect being restarted, name taken), or another program cleared firewall rules.
- `failed`: helper, firewall rule, or engine start failed, nothing can get out (also when firewall rules cannot be restored). Cancel returns to the previous state.
- `unverified`: tunnel is connected and not exposed while awaiting lock verification. The UI shows a calm neutral checking state (never green, never `"Protected"` / `"VPN On"`, never red alarm, bulk Pause/Resume hidden, tray crossed). While bridging older backends, `lockState === "down" && configured && connected && !exposed` with the engine running is also displayed as `unverified`.
- `exposed` stays separate and wins over `lockState`.
- Display labels: raw `"wg-quick"` is shown as `"WireGuard"` and `"NetworkManager"` as `"WireGuard"` / `"OpenVPN"` / `"VPN"` (preferring `profile` when present).
- Tailscale exit nodes (`provider === "Tailscale" && usable`) are never auto-selected or collapsed into the single-VPN card; the user must choose them manually.

The backend **must** list only kind `wireguard`, `ovpn` (OpenVPN DCO), or L3 `tun` (judged by kernel kind,
not name). Physical, bridge, veth, TAP, dummy, and loopback never appear.
Tailscale without an exit node, Meshnet-only `nordlynx`, and split tunnels appear
with `usable: false` and a reason.

Each map in `detected` has these keys:

- `interface` (`QString`)
- `provider` (`QString`)
- `kind` (`QString`) — `"wireguard"` or `"tun"`
- `connected` (`bool`)
- `carriesPublicRoute` (`bool`) — route lookup (Nord uses policy routing)
- `usable` (`bool`)
- `unusableReason` (`QString`)
- `canConnect` (`bool`)
- `location` (`QString`)
- `approved` (`bool`) — `true` if switching needs no password; `false` needs password once
- `onDemand` (`bool`) — `true` for on-demand tunnels that may be absent while down

Approved tunnels that are down are listed (`connected: false`). The list refreshes
on link and route changes without another `detect()`.

### New invokables

- `void detect()`
- `void selectInterface(QString iface)` — the provider is derived, never supplied.
- `QString validateInterface(QString iface)` — advisory only, instant, no subprocess: name syntax `[A-Za-z0-9_=+.-]{1,15}`, and kind if it exists. A well-formed absent name returns `""` (on demand). The root side decides; refusals arrive in `applyFinished`.
- `void applyLock()`

### New signal

- `void applyFinished(bool ok, QString message)`

## 2. `Setup` singleton (`src/setup.h`, exposed to QML as `Setup`)

Handles first-run setup, folder selection, and optional Films library settings.

### Properties (`NOTIFY changed`)

| Property | Type | Meaning |
| --- | --- | --- |
| `needsSetup` | `bool` | `true` until VPN lock and engine setup are complete. |
| `applying` | `bool` | `true` while root unit/folder setup is running. |
| `applyMessage` | `QString` | Progress text (e.g. `"Locking Echo to NordVPN and starting engine…"`). |
| `lastError` | `QString` | Non-empty on failure or cancel, or why a folder was refused. Say `"no system files were changed"` only when that is true; if a rollback failed, say so. |
| `downloadDir` | `QString` | Defaults to `~/Downloads`. |
| `downloadDirOnRemovable` | `bool` | `true` only on a removable or external mount (udisks-ejectable or USB). |
| `downloadDirNeedsPrealloc` | `bool` | `true` only on exFAT/FAT filesystems. |
| `filmsEnabled` | `bool` | Defaults to `false` on fresh 1.0 installs. |
| `filmsDir` | `QString` | Empty until enabled and chosen. |
| `foldersPendingApply` | `bool` | `true` when folders changed and need an `"Allow folders"` root update. |
| `engineRestartNeeded` | `bool` | `true` when a folder changed within the approved area and needs an engine restart. |

### Invokables

- `void setDownloadDir(QString path)`
- `void setFilmsEnabled(bool on)`
- `void setFilmsDir(QString path)`
- `void browseDownloadDir()`
- `void browseFilmsDir()`
- `void runSetup(QString vpnInterface, QString vpnProvider, QString downloadDir, bool filmsEnabled, QString filmsDir)`
- `void applyFolders()` — replaces the updater's Allow folders for folders.

While `needsSetup`, setters and browse change memory only. Nothing is written to
disk until `runSetup` succeeds; its arguments are authoritative.

### Signals

- `void changed()`
- `void setupFinished(bool ok, QString message)`
- `void foldersFinished(bool ok, QString message)`
- `void downloadDirChosen(QString path)` — report only; the window then calls the setter.
- `void filmsDirChosen(QString path)` — report only; the window then calls the setter.

### Passwords

`runSetup`: one. `applyLock`: one for a new VPN, none for an approved one.
`applyFolders`: one only when access widens. Narrowing (films off, smaller
folder) asks nothing and the old grant stays until the next privileged run.
Cancel (`pkexec` 126/127) → `ok: false`, previous state, nothing written. No
polkit agent or no packaged helper → message with the terminal command.

## 3. `Engine` semantics for internal SSD vs removable drive (`src/engine.h`)

Keep all existing properties (`driveRemovable`, `driveMounted`, `driveName`,
`ejecting`, etc.) unchanged.

- Report `driveRemovable = false` when neither downloads nor films are on a
  removable drive (defined as udisks-ejectable or USB).
- `driveMounted` and `driveName` stay truthful (a missing internal or network
  mount must still show).
- The UI hides Eject and the drive-name footer prefix by `driveRemovable`; the
  missing-drive banner follows `driveMounted`.

## 4. `Theme` fallback (`src/theme.h`)

Keep the existing QML API identical and add:

- `bool omarchyTheme` (`NOTIFY changed`) — `true` when reading Omarchy
  `colors.toml`; `false` when using the built-in dark/light fallback driven by
  the XDG Desktop Portal `org.freedesktop.appearance` `color-scheme` setting and
  `QStyleHints::colorScheme()`.
- Support `ECHO_APP_THEME_MODE=dark|light` as an environment override for
  testing.
- Default corner radius is `6px` on non-Omarchy desktops when Hyprland rounding
  is unavailable (rather than stark `0px`).

## 5. Widget `status --json` additions (`echo-torrent status --json`)

Backward-compatible additions under `vpn`:

- `vpn.lockState` (`string`, default inferred from `locked`/`connected`)
- `vpn.configured` (`bool`, default `true`)
- `vpn.provider` (`string`)
- `vpn.interface` (`string`)
- `vpn.pendingApply` (`bool`, default `false`)

`connected`, `locked`, `exposed`, `location`, and `statusText` keep their
meaning; `blocked` is `true` whenever the engine runs and `lockState != "on"`.
Defaults are what a reader assumes when absent. `status` never waits on a
traffic probe (it reads the last cached result). The CLI command is
`echo-torrent` (or `$ECHO_APP_BIN`).

Existing `driveRemovable` and `driveName` fields govern hiding Eject and the
drive-name prefix when `!driveRemovable`; `driveMounted` governs the missing-drive
banner.

## 6. Fake backend scenarios (`ECHO_APP_FAKE=...`)

`Vpn` and `Setup` extensions go through `Backend` so the fake can drive them.

| Scenario | State |
| --- | --- |
| `first-run-one` | 1 usable VPN: NordVPN (`nordlynx`), connected. |
| `first-run-many` | NordVPN connected + Surfshark off + 1 unusable split-tunnel/non-exit-node entry. |
| `first-run-none` | 0 VPNs detected. |
| `vpn-nord` | Locked to NordVPN London, `canConnect: true`, `lockState: "on"`. |
| `vpn-unmanaged` | Generic `wg0` off, `canConnect: false`, `lockState: "down"`. |
| `vpn-pending` | Locked to Surfshark, `selectedInterface: "nordlynx"`, `pendingApply: true`. |
| `vpn-applying` | `lockState: "applying"`, `applying: true`. |
| `vpn-mismatch` | `lockState: "mismatch"`. |
| `vpn-notraffic` | `lockState: "noTraffic"`. |
| `vpn-failed` | `lockState: "failed"`. |
| `vpn-cancelled` | Cancel returns to previous state with `ok: false`. |
| `only-meshnet` | Only Meshnet-only `nordlynx` present (`usable: false`), `lockState: "none"`. |
| `only-tailscale` | Only non-exit-node `tailscale0` present (`usable: false`), `lockState: "none"`. |
| `folders-pending` | `foldersPendingApply: true`. |
| `ssd-minimal` | `driveRemovable: false`, `driveName: ""`, `filmsEnabled: false`. |

## 7. Security & privacy invariants the UI relies on

- Never offer a "No VPN" bypass.
- `"VPN On"`, `"Protected"`, and green only when `lockState == "on"`.
- Everything the window sends (interface, folders, films flag) is re-checked by
  the root helper; provider names and hints are ignored there. The user is taken
  from `PKEXEC_UID`, never an argument. No value reaches a shell.
- With films off the backend also renames and moves nothing.
- IPv6 is always blocked in 1.0; no state for it, one line of text in Settings.
- The UI never runs root commands directly; privileged changes always delegate
  through `Setup.runSetup`, `Vpn.applyLock`, or `Setup.applyFolders`.
