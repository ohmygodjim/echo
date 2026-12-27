# The bundled engine and the updater

Echo builds and runs its own engine, `echo-torrent-engine`: Transmission 4.1.5,
commit `004527f8d1e96dd853a041fa56a88f699201ed79`, installed as
`<prefix>/lib/echo-torrent/echo-torrent-engine`.

## Where it is

| What | Where |
|---|---|
| The pin | `engine/version.cmake` (version and commit) |
| Fetching and checking the source | `engine/fetch-source.py`, used by the build, `bin/update-engine` and the app |
| Accepted release signers | `engine/keys/` and `PINNED` in `fetch-source.py` |
| Building | `engine/build-engine.cmake` |
| "Can it run?" | `engine/health.{h,cpp}` |
| Update checks and installs | `src/updater.{h,cpp}`, the `Updates` QML singleton, `echo-torrent update` |
| Release signing | `bin/release`, `share/echo-release.pub`; `verifyRelease`/`verifiedSystemFiles` in `src/updater.cpp`; [releasing.md](releasing.md) |
| Root files after an update | `bin/install-system` records `/etc/echo-torrent/system-revision`; Echo compares it with `lib/echo-torrent/system` |

## Install

`cmake --install build --prefix ~/.local`, then `bin/install-system` again: the
unit's `ExecStart` has to change from the system daemon to Echo's engine, and
the run records which system files are installed. A change to
`bin/install-system` or `share/system/` makes every installed Echo ask for it
again.
`echo-torrent` refuses to treat any other daemon as its engine.

## For whoever packages it

The Arch package is in [`packaging/arch/`](../packaging/arch/README.md). The
build switches it uses: `ECHO_TORRENT_PACKAGE_UPDATE` (no self-update),
`ECHO_TORRENT_ENGINE_SOURCE` (build the unpacked release, no network) and
`BUILD_TESTING=OFF`.

- Runtime: `curl`, `openssl`, `libevent` (2.1.13 or newer), `gcc-libs`,
  `glibc`. No Transmission package.
- Building the engine, also when the app updates it: `cmake`, `gcc`, `git`,
  `gnupg`, `python`. Echo's own update needs `git` and `openssh` (`ssh-keygen`).
- A package build with no network fills a folder with
  `python3 -I engine/fetch-source.py --commit <ENGINE_COMMIT> --cache <folder> --dest <new folder>`
  beforehand and passes `-DECHO_TORRENT_ENGINE_CACHE=<folder>`.
- A new submodule, or a moved one, in a new release is refused until it is
  added to `SUBMODULES` in `fetch-source.py`.

## The unit's hardening around the engine

Done in the unit: `TRANSMISSION_WEB_HOME=/nonexistent` (no installed
Transmission's web page), `SyslogIdentifier=echo-torrent-engine`, and
`ReadOnlyPaths=` over the engine and app, which are in your own folders.

## Changes in 4.1.5 that Echo depends on

Sparse preallocation now tries `ftruncate` first (the drive-fill test covers
exFAT), and a failed write stops the torrent (the drive and unplug tests).
Re-run on any new engine: `tests/bundle/engine_test.py` (in `bin/test`),
`tests/bundle/independence.sh`, `tests/bundle/upgrade.sh OLD_ENGINE` (a real
swap by the updater) and `tests/system/{killswitch,fill,unplug,settings}.sh`.

## Licence

Transmission is GPL-2.0 or GPL-3.0 (parts MIT or BSD). The engine is a separate
program that Echo talks to over a socket, and Echo's own code stays under its
own licence. See [THIRD-PARTY.md](../THIRD-PARTY.md) for what anyone shipping
the engine's binary has to include.
