# Development

```bash
bin/build
bin/test                                   # C++ tests and qmllint, offscreen
ECHO_APP_FAKE=normal ./build/echo-torrent            # the window, with invented data
ECHO_APP_FAKE=normal ./build/echo-torrent status --json
```

The first build fetches Transmission and its submodules at the pinned commit
into `~/.cache/echo-torrent/engine-src/`; later builds, clean ones included, work
offline. `ECHO_APP_FAKE` swaps the engine for invented data.

Scenarios: `empty normal preparing filling drive-returns vpn-down vpn-back
drive-missing engine-stopped error exposed pending many renamed rename-offer`.
See [contract.md](contract.md). A window already running takes over
later launches; set `ECHO_APP_SERVICE=echotorrent.App.Dev` to run beside it.

| Key | Action |
|---|---|
| Ctrl+O | Add a torrent |
| Ctrl+F | Filter by name |
| Up, Down | Select |
| Space | Pause or resume |
| Ctrl+I | Inspector |
| Ctrl+M | Move to Movies |
| Delete | Remove |
| Esc | Close or clear |
| ? | Show the shortcuts |
| Ctrl+Q | Quit and stop downloads (closing the window keeps them going) |

`bin/test` runs a throwaway copy of the built engine on 127.0.0.1. C++ and tests live in `src/` and `tests/`,
QML in `qml/`; new files in any of them need no change to `CMakeLists.txt` (tests are `tests/*_tests.cpp`).
A new visible string goes in `src/i18n/en.json`, or `bin/test` fails.

`tests/system/` holds the runs that need `sudo`. `sandbox.sh`, `fill.sh`,
`names.sh` and `settings.sh` run in a network namespace of their own and on a
throwaway folder or exFAT image; they need a `surfshark0` on the host, which is
only read. `killswitch.sh`, `unplug.sh` and `noexec.sh` install Echo
into `/usr`, add a user and set up the lock, so they run **only in a throwaway
virtual machine** (`sudo env ECHO_TEST_VM=1 tests/system/killswitch.sh`; see
`realrig.sh`). They need `tcpdump`, `wireguard-tools`, `dnsmasq`, `jq` and
`mkfs.exfat`. `tests/bundle/` holds the engine's own: `independence.sh BUILD` (no
Transmission file reachable) and `upgrade.sh OLD_ENGINE` (a real
engine swap), both without root.

