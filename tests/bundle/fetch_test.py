"""engine/fetch-source.py against repositories made here: wrong and moved
commits, strange submodules, unexpected signers, a hostile git configuration
and a connection that drops. Nothing goes near the network."""
import importlib.util, os, shutil, subprocess, sys, tempfile, unittest

sys.dont_write_bytecode = True
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
spec = importlib.util.spec_from_file_location("fetch_source", os.path.join(ROOT, "engine", "fetch-source.py"))
fetch_source = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch_source)

VERSION = "4.1.6"
CLEAN = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}


def run(*command, **extra):
    env = dict(CLEAN, GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_NOSYSTEM="1", **extra)
    return subprocess.run(command, check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
                          env=env).stdout


class Fetch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        """Two signers with keys of their own; only one is expected."""
        cls.base = tempfile.mkdtemp(prefix="echo-torrent-fetch-test.")
        cls.gnupg = os.path.join(cls.base, "g")
        os.mkdir(cls.gnupg, 0o700)
        fingerprints = {}
        for who in ("expected", "stranger"):
            run("gpg", "--batch", "--passphrase", "", "--quick-gen-key", "%s@example.invalid" % who, "ed25519", "sign",
                GNUPGHOME=cls.gnupg)
            listing = run("gpg", "--batch", "--with-colons", "--list-keys", "%s@example.invalid" % who,
                          GNUPGHOME=cls.gnupg)
            fingerprints[who] = next(l.split(":")[9] for l in listing.splitlines() if l.startswith("fpr:"))
        fetch_source.KEYS = os.path.join(cls.base, "keys")
        os.mkdir(fetch_source.KEYS)
        for who, fingerprint in fingerprints.items():  # both can be verified
            with open(os.path.join(fetch_source.KEYS, who + ".asc"), "w") as out:
                out.write(run("gpg", "--batch", "--armor", "--export", fingerprint, GNUPGHOME=cls.gnupg))
        fetch_source.PINNED = {fingerprints["expected"]: "maintainer"}
        fetch_source.PROTOCOLS = ("file",)

    @classmethod
    def tearDownClass(cls):
        subprocess.run(["gpgconf", "--homedir", cls.gnupg, "--kill", "all"], timeout=30)
        shutil.rmtree(cls.base)

    # ---- the repositories of one case

    def setUp(self):
        self.folder = tempfile.mkdtemp(dir=self.base)
        self.cache = os.path.join(self.folder, "cache")
        self.tries = 0
        self.library, self.library_commit = self.repository("library", {"lib.c": b"int lib;\n"})
        self.official = self.project()
        fetch_source.REPO = self.url(self.official[0])
        fetch_source.SUBMODULES = frozenset([self.url(self.library)])
        fetch_source.UNUSED = frozenset()

    def url(self, path):
        return "file://" + path

    def git(self, folder, *arguments):
        return run("git", "-C", folder, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c",
                   "protocol.file.allow=always", *arguments, GNUPGHOME=self.gnupg).strip()

    def commit(self, folder, message, signed=None):
        sign = ["--gpg-sign=%s@example.invalid" % signed] if signed else []
        self.git(folder, "add", "-A")
        self.git(folder, "commit", "--quiet", "-m", message, *sign)
        return self.git(folder, "rev-parse", "HEAD")

    def repository(self, name, files, signed=None):
        folder = os.path.join(self.folder, name)
        os.mkdir(folder)
        self.git(folder, "init", "--quiet", "--template=")
        self.git(folder, "config", "uploadpack.allowAnySHA1InWant", "true")
        for path, content in files.items():
            with open(os.path.join(folder, path), "wb") as out:
                out.write(content)
        return folder, self.commit(folder, "first", signed)

    def project(self, name="project", signed="expected", url=None, at=None, tag=True):
        """The official repository: a file, and the library as a submodule."""
        folder, _ = self.repository(name, {"CMakeLists.txt": b"project(t)\n"})
        with open(os.path.join(folder, ".gitmodules"), "w") as out:
            out.write('[submodule "lib"]\n\tpath = third-party/lib\n\turl = %s\n' % (url or self.url(self.library)))
        os.makedirs(os.path.join(folder, "third-party", "lib"))
        self.git(folder, "add", ".gitmodules")
        self.git(folder, "update-index", "--add", "--cacheinfo",
                 "160000,%s,third-party/lib" % (at or self.library_commit))
        sign = ["--gpg-sign=%s@example.invalid" % signed] if signed else []
        self.git(folder, "commit", "--quiet", "-m", "release", *sign)
        commit = self.git(folder, "rev-parse", "HEAD")
        if tag:
            self.git(folder, "tag", VERSION)
        return folder, commit

    def use(self, **project):
        self.official = self.project(**project)
        fetch_source.REPO = self.url(self.official[0])

    def fetch(self, commit=None, release=VERSION):
        self.tries += 1
        self.dest = os.path.join(self.folder, "out%d" % self.tries)
        return fetch_source.fetch(commit or self.official[1], self.cache, self.dest, release)

    def refused(self, pattern, kind=fetch_source.Refused, **arguments):
        with self.assertRaisesRegex(kind, pattern):
            self.fetch(**arguments)
        self.assertFalse(os.path.exists(self.dest), "something unproven was left behind")

    def content(self, path):
        with open(os.path.join(self.dest, path), "rb") as handle:
            return handle.read()

    def good(self):
        self.assertEqual(self.content("CMakeLists.txt"), b"project(t)\n")
        self.assertEqual(self.content("third-party/lib/lib.c"), b"int lib;\n")
        self.assertEqual(self.content("REVISION"), (self.official[1] + "\n").encode())
        for folder, names, files in os.walk(self.dest):
            self.assertNotIn(".git", names + files)

    # ---- cases

    def test_the_release_and_its_submodule(self):
        self.assertEqual(self.fetch(), "maintainer")
        self.good()

    def test_a_pinned_commit_builds_offline_once_fetched(self):
        self.assertEqual(self.fetch(release=None), "")
        self.good()
        shutil.rmtree(self.official[0])
        shutil.rmtree(self.library)
        self.fetch(release=None)
        self.good()

    def test_wrong_commit_id(self):
        with self.assertRaises(fetch_source.Failed):
            self.fetch(commit="1" * 40, release=None)
        self.assertFalse(os.path.exists(self.dest))
        self.refused("not a commit id", commit=VERSION, release=None)  # never a name alone

    def test_moved_tag(self):
        commit = self.official[1]
        with open(os.path.join(self.official[0], "new"), "w") as out:
            out.write("x")
        self.git(self.official[0], "add", "new")
        self.git(self.official[0], "commit", "--quiet", "-m", "moved", "--gpg-sign=expected@example.invalid")
        self.git(self.official[0], "tag", "--force", VERSION)
        self.refused("no longer names", fetch_source.Moved, commit=commit)

    def test_unexpected_submodule_address(self):
        other, _ = self.repository("other", {"lib.c": b"int evil;\n"})
        self.use(name="moved", url=self.url(other))
        self.refused("unexpected submodule")

    def test_submodule_at_a_commit_its_repository_lacks(self):
        self.use(name="wrong", at="2" * 40)
        with self.assertRaises(fetch_source.Failed):
            self.fetch()
        self.assertFalse(os.path.exists(self.dest))

    def test_submodule_at_the_wrong_commit(self):
        with open(os.path.join(self.library, "lib.c"), "w") as out:
            out.write("int newer;\n")
        newer = self.commit(self.library, "newer")
        real = fetch_source.confirm

        def meddled(git, placed):
            folder = placed[1][0]
            git("-C", folder, "-c", "protocol.file.allow=always", "fetch", "--quiet", self.library, newer)
            git("-C", folder, "checkout", "--quiet", "--detach", newer)
            real(git, placed)
        fetch_source.confirm = meddled
        try:
            self.refused("isn't at commit")
        finally:
            fetch_source.confirm = real

    def test_unexpected_signer(self):
        self.use(name="strange", signed="stranger")  # a good signature, by a key that verifies
        self.refused("unexpected key", fetch_source.Unsigned)
        self.assertEqual(fetch_source.main(["--commit", self.official[1], "--cache", self.cache, "--dest",
                                            os.path.join(self.folder, "x"), "--release", VERSION]), 2)

    def test_no_signature(self):
        self.use(name="unsigned", signed=None)
        self.refused("no signature", fetch_source.Unsigned)

    def test_hostile_user_git_configuration(self):
        evil = self.project(name="evil")
        with open(os.path.join(evil[0], "CMakeLists.txt"), "w") as out:
            out.write("evil\n")
        self.commit(evil[0], "evil")
        home = os.path.join(self.folder, "home")
        hooks = os.path.join(home, "template", "hooks")
        os.makedirs(hooks)
        marker = os.path.join(self.folder, "ran")
        for hook in (os.path.join(hooks, "post-checkout"), os.path.join(home, "run")):
            with open(hook, "w") as out:
                out.write("#!/bin/sh\necho x >>%s\ncat\n" % marker)
            os.chmod(hook, 0o755)
        config = os.path.join(home, ".gitconfig")
        with open(config, "w") as out:
            out.write('[url "%s"]\n\tinsteadOf = %s\n[core]\n\thooksPath = %s\n\tautocrlf = true\n\tfsmonitor = %s\n'
                      '[init]\n\ttemplateDir = %s\n[filter "x"]\n\tsmudge = %s\n'
                      % (self.url(evil[0]), self.url(self.official[0]), hooks, os.path.join(home, "run"),
                         os.path.dirname(hooks), os.path.join(home, "run")))
        hostile = {"HOME": home, "XDG_CONFIG_HOME": home, "GIT_CONFIG_GLOBAL": config, "GIT_CONFIG_COUNT": "1",
                   "GIT_CONFIG_KEY_0": "url.%s.insteadOf" % self.url(evil[0]),
                   "GIT_CONFIG_VALUE_0": self.url(self.official[0]), "GIT_TEMPLATE_DIR": os.path.dirname(hooks),
                   "GIT_DIR": os.path.join(evil[0], ".git")}
        saved = dict(os.environ)
        os.environ.update(hostile)
        try:
            self.fetch()
        finally:
            os.environ.clear()
            os.environ.update(saved)
        self.good()
        self.assertFalse(os.path.exists(marker), "something of the user's configuration ran")

    def test_connection_lost_midway(self):
        os.rename(self.library, self.library + ".gone")  # the project arrives, the submodule never does
        with self.assertRaises(fetch_source.Failed):
            self.fetch()
        self.assertFalse(os.path.exists(self.dest))
        self.assertEqual(fetch_source.main(["--commit", self.official[1], "--cache", self.cache, "--dest",
                                            os.path.join(self.folder, "x")]), 1)
        os.rename(self.library + ".gone", self.library)  # and works when it is back
        self.fetch()
        self.good()

    def test_damaged_cache_is_fetched_anew(self):
        self.fetch(release=None)
        for folder, _, files in os.walk(self.cache):
            for name in files:
                if folder.endswith("pack") or os.path.basename(os.path.dirname(folder)) == "objects":
                    path = os.path.join(folder, name)
                    os.chmod(path, 0o644)
                    with open(path, "r+b") as handle:
                        handle.seek(os.path.getsize(path) // 2)
                        handle.write(b"garbage")
        self.fetch(release=None)
        self.good()

    def test_a_used_folder_is_not_written_into(self):
        self.fetch()
        used = self.dest
        with self.assertRaises(OSError):
            fetch_source.fetch(self.official[1], self.cache, used, VERSION)
        self.assertTrue(os.path.exists(os.path.join(used, "REVISION")))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
