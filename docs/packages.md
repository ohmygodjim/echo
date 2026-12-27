# 1.0: who changes what

1.0 is built in packages that can be worked on at the same time. Each file
belongs to one of them; change another's only by agreeing it first. The shared
interface (`src/types.h`, `src/backend.h`, `src/lockstate.h`, `src/rootside.h`,
`src/appnames.h`, the QML singletons' headers and [contract.md](contract.md))
is in place: extend it, don't reshape it. `tests/contract_tests.cpp` must keep
passing.

| Package | Its files |
|---|---|
| Desktop independence: portal theme, language, folder picker, open folder, terminal fallback | `src/theme.*`, `src/translator.*`, `src/portalfilepicker.*`, `src/filepicker.h`, `src/engine.*`, `src/torrents.*` |
| Detection and the provider table | new `src/vpndetect.*`, `src/providers.*`, `tests/detect_tests.cpp`, `tests/fixtures/vpn/` |
| Root lock: helper, units, watcher, polkit | `share/system/`, new `tests/lock_tests.cpp` |
| Engine and live state: dynamic bind, evidence for `lockState`, probe, removable drives | `src/lockstate.*`, `src/enginepolicy.*`, `src/vpnmonitor.*`, `src/rpcbackend.*`, `src/rpcactions.cpp`, `src/rpcclient.*`, `src/rpcoptions.*`, `src/probe.*`, `src/confine.*`, `tests/engine_tests.cpp`, `tests/rpc_tests.cpp` |
| Setup and folders, films off, drives beyond `/media` | `src/setup.*`, `src/drive.*`, `src/held.*`, `src/keeper.*`, `src/keepernames.cpp`, `src/names.*`, `src/movies.*`, `src/prepare.*`, `tests/daemon_tests.cpp`, `tests/prepare_tests.cpp`, `tests/names_tests.cpp` |
| Install, updater, packaging, uninstall | `bin/`, `src/updater.*`, `CMakeLists.txt`, `engine/`, `packaging/`, `share/` outside `system/`, `tests/updater_tests.cpp`, new `tests/install_tests.cpp`, `tests/bundle/` |
| Tray and widget | new `src/tray.*`, `widget/`, `tests/widget_tests.cpp` |
| VM leak tests | `tests/system/`, new `tests/vm/`, `.github/` |
| Window | `qml/` |

Shared by several:

- `src/i18n/*.json`: only append keys.
- `src/rpcbackend.*`, `src/rpcactions.cpp`: the setup calls there
  (`runSetup` and the folder setters) are refusals until the setup package
  fills them; it may replace those bodies and the engine package leaves them.
- `src/backend.h`, `src/fakebackend.*`, `src/cli.*`, `docs/contract.md`: add
  what your package needs, change nothing another relies on.
- `tests/prepare_tests.cpp`: the lines covering the unit and the dispatcher move
  to `lock_tests.cpp` as the lock package's first commit, before the setup
  package starts.

What the real backend does not do yet, and whose it is:

- `applyLock()` only restarts onto the same VPN (root lock).
- Nothing writes `tunnel.json` yet, and there is no watcher unit, so `lockState`
  is never `on` (root lock; [contract.md](contract.md) says what is needed).
- Setup, folder changes and folder picking refuse (setup).
- `filmsEnabled` is read from the settings, but the helper does not yet leave
  films alone when it is off (setup).
