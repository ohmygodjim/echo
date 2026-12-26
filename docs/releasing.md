# Releases

Installed copies of Echo only take a release that is a tag signed with the
release key, whose public half is `share/echo-release.pub`.

```bash
bin/release X.Y.Z          # signs vX.Y.Z and checks it; never pushes
git push origin vX.Y.Z
```

`bin/release` reads the private key from the file named by `--key`, else by
`ECHO_RELEASE_KEY_FILE`, else by `git config echo.releaseKey`. There is no
default. The private key is in no repository.

- Signing protects against someone who gets into the GitHub account or a token:
  they can push code and tags, but installed copies refuse them.
- It does not protect against someone already on the machine that signs, or on
  the machine Echo is installed on.
- To change keys, commit the new public half and sign that release with the old
  key: `bin/release X.Y.Z --key OLD`.
- If the key is lost or stolen, installed copies trust only the old one. Make a
  new key (`ssh-keygen -t ed25519`), commit its public half, and on each machine
  install by hand from a checkout you have looked over (`cmake --install`, then
  `bin/install-system`).

A fork needs its own key in `share/echo-release.pub` and its own repository
address (the `ECHO_TORRENT_REMOTE` CMake setting).
