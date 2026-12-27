# The `echo-torrent` package for Arch

A source package: the user's machine builds the app and the engine. It takes
Echo from a release tag signed with the key in `share/echo-release.pub`, checked
in `prepare()`, and Transmission from its release tarball, checked by SHA-256.
That tarball is the official repository at the commit `engine/version.cmake`
pins (compared file by file: it leaves out only dot files and two test
frameworks that aren't built).

It installs under `/usr`, starts and enables nothing, and never updates itself:
it is built with `ECHO_TORRENT_PACKAGE_UPDATE`, which switches Echo's own
installer off. `pacman -R` runs `remove-system` first.

## Licences, and what sharing a built package brings

Echo is MIT. The engine is Transmission, GPL-2.0 or GPL-3.0. Publishing this
recipe shares no GPL code and no binary: each user's machine fetches the source
and builds it. The licence texts and notice are installed in
`/usr/share/licenses/echo-torrent/`.

Whoever hands a **built** package to someone else (a binary repository, a `-bin`
package, a copy of the `.pkg.tar.zst`) distributes a GPL program and must, under
GPL-3.0 section 6 (or GPL-2.0 section 3):

- keep the licence texts and `engine/NOTICE` with it (the package already has
  them), and
- give the engine's complete corresponding source: the Transmission release
  tarball named above (submodules included), with `engine/build-engine.cmake`
  and this PKGBUILD, which build it. Offer it beside the binary, from the same
  place; a link to Transmission's own server is not enough if that copy goes
  away. Under GPL-2.0, ship it with the binary or give a written offer valid for
  three years.

The engine links the system's OpenSSL, which Transmission's licence allows.
Echo's own code is a separate program and stays MIT.

## For each release

1. The source says the new version (`src/main.cpp`, `src/updater.cpp`,
   the widgets' `manifest.json`).
2. `bin/release X.Y.Z`, then push the tag (`docs/releasing.md`).
3. `packaging/arch/stamp X.Y.Z`: sets `pkgver`, the engine's version and
   checksum, and writes `.SRCINFO`.
4. Build it from a clean machine with `makepkg -s`, and run `namcap` on the
   PKGBUILD and the built package.

A new engine release needs a new Echo release that pins it, then steps 2 to 4.
Echo's users are told of one, but only get it with the package: an engine
security fix has to be released the same day. A rebuild after a library change
(a new soname of libevent, OpenSSL or Qt) is the user's `paru -S --rebuild
echo-torrent`; raise `pkgrel` so that helpers do it.

## Publishing to the AUR (the maintainer, once)

Nothing here publishes anything. It needs the maintainer's own account.

- [ ] Make an account at <https://aur.archlinux.org/register> and add an SSH
      public key to it (a key of its own is best).
- [ ] Check the name is still free: <https://aur.archlinux.org/packages/echo-torrent>.
- [ ] Have the signed tag `v1.0.0` pushed, and do "For each release" above.
- [ ] `git -c init.defaultBranch=master clone ssh://aur@aur.archlinux.org/echo-torrent.git`
      (empty at first; the AUR takes `master` only).
- [ ] Copy `PKGBUILD`, `echo-torrent.install` and `.SRCINFO` into it, and add a
      `LICENSE` for the recipe itself (the AUR asks for
      [0BSD](https://rfc.archlinux.org/0040-license-package-sources/)).
- [ ] Set the commit's author to the name and noreply address you want public.
- [ ] `git add PKGBUILD echo-torrent.install .SRCINFO LICENSE`, commit, `git push`.
- [ ] Install it once from the AUR with `paru -S echo-torrent`.

Later releases: copy the changed files, commit, push.
