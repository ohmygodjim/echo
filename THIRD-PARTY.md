# Third-party notices

## Transmission (the engine)

This repository holds no Transmission code. The build fetches the official
release pinned in `engine/version.cmake` from
<https://github.com/transmission/transmission>, unmodified, and builds it as
`echo-torrent-engine`, a separate program that Echo talks to over a socket.

Transmission is GPL-2.0 or GPL-3.0 (some files MIT or BSD). `cmake --install`
puts [engine/NOTICE](engine/NOTICE), the licence texts from `engine/licenses/`
and those of the libraries built into the engine in
`share/licenses/echo-torrent/engine/`.

A release that ships the engine's binary must also include that notice and the
licence texts, and make the corresponding source available: the pinned commit,
the submodules it records, and `engine/build-engine.cmake` and
`engine/fetch-source.py`, which build it.

## Omarchy app templates

Starter files come from the Omarchy app templates (Omacut, Monologue and the
other Omarchy apps), Copyright (c) David Heinemeier Hansson, under the MIT
licence in [LICENSE](LICENSE).
