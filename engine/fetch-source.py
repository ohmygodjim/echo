#!/usr/bin/env python3
"""Puts the source of Transmission at one exact commit into a fresh folder,
straight from the official git repository.

  python3 -I fetch-source.py --commit ID --cache DIR --dest DIR [--release VERSION]
  python3 -I fetch-source.py --resolve VERSION

DEST must not exist yet. It gets the commit's tree and, at the commits recorded
in that tree, its submodules, from the addresses listed below and no others;
then REVISION, and no .git, so that building it runs no git. CACHE keeps the
git objects, so that a commit fetched once builds offline.

--release: a release not pinned in version.cmake yet. Its tag must still name
ID, and ID must be signed by a key in keys/. Prints who signed: "github" or
"maintainer". Transmission's maintainers don't sign their current releases;
"github" says the commit was made on GitHub, not who approved it.

--resolve: prints the commit that release's tag names now.

Exit status: 0 done, 1 couldn't fetch or check, 2 signature, 3 not what was
asked for (commit, submodule), 5 the tag names another commit.

Shared by the build, bin/update-engine and the app's updater.
"""
import os, re, shutil, signal, subprocess, sys, tempfile

REPO = "https://github.com/transmission/transmission"
# Where a submodule may come from. A release that adds one is refused until
# it is added here.
SUBMODULES = frozenset(["https://github.com/publicsuffix/list"]  # inside libpsl
                       + ["https://github.com/%s.git" % name for name in (
                           "google/googletest", "transmission/dht", "transmission/fast_float", "transmission/fmt",
                           "transmission/libb64", "transmission/libdeflate", "transmission/libevent",
                           "transmission/libnatpmp", "transmission/libpsl", "transmission/libutp",
                           "transmission/miniupnp", "transmission/rapidjson", "transmission/rpavlik-cmake-modules",
                           "transmission/small", "transmission/utfcpp", "transmission/wide-integer")])
# The libraries' own test frameworks, by where they sit: never fetched. The
# release tarball doesn't carry them either.
UNUSED = frozenset([("https://github.com/transmission/utfcpp.git", "extern/ftest"),
                    ("https://github.com/transmission/rapidjson.git", "thirdparty/gtest")])
PROTOCOLS = ("https",)
KEYS = os.path.join(os.path.dirname(os.path.realpath(__file__)), "keys")
# Whose signature on a release commit is accepted, by primary key.
PINNED = {
    # https://github.com/web-flow.gpg: what GitHub signs merges with.
    "968479A1AFF927E37D1A566BB5690EEEBB952194": "github",
    # https://github.com/ckerr.gpg: a maintainer, who signed 4.0.6.
    "3AE6DA457E2DFFE0C684D01B86CE40F971A50453": "maintainer",
}


class Refused(Exception):
    code = 3


class Unsigned(Refused):
    code = 2


class Moved(Refused):
    code = 5


class Failed(Exception):
    pass


class Git:
    """git with nobody's settings: not the system's, not the user's, nothing
    from the environment, no hooks, and no question ever."""

    def __init__(self, home):
        self.environment = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.environment.update(
            HOME=home, XDG_CONFIG_HOME=home, GNUPGHOME=os.path.join(home, "gnupg"), LC_ALL="C",
            GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_SYSTEM=os.devnull, GIT_CONFIG_NOSYSTEM="1",
            GIT_ATTR_NOSYSTEM="1", GIT_NO_REPLACE_OBJECTS="1", GIT_TERMINAL_PROMPT="0", GIT_ASKPASS="",
            SSH_ASKPASS="")
        self.settings = []
        for setting in ["core.hooksPath=/dev/null", "core.fsmonitor=false", "core.autocrlf=false", "core.eol=lf",
                        "core.attributesFile=/dev/null", "advice.detachedHead=false", "gc.auto=0",
                        "fetch.fsckObjects=true", "http.sslVerify=true", "gpg.format=openpgp", "gpg.program=gpg",
                        "protocol.allow=never"] + ["protocol.%s.allow=always" % p for p in PROTOCOLS]:
            self.settings += ["-c", setting]

    def run(self, *arguments, timeout=900):
        try:
            return subprocess.run(["git"] + self.settings + list(arguments), capture_output=True, text=True,
                                  stdin=subprocess.DEVNULL, env=self.environment, timeout=timeout)
        except subprocess.TimeoutExpired:
            raise Failed("git %s took too long" % arguments[0])

    def __call__(self, *arguments, timeout=900):
        result = self.run(*arguments, timeout=timeout)
        if result.returncode != 0:
            said = result.stderr.strip().splitlines()
            raise Failed("git %s: %s" % (" ".join(arguments[:3]), said[-1] if said else result.returncode))
        return result.stdout


def tag_commit(git, version):
    ref = "refs/tags/" + version
    found = {}
    for line in git("ls-remote", "--tags", "--", REPO, ref, ref + "^{}", timeout=60).splitlines():
        commit, _, name = line.partition("\t")
        found[name] = commit
    commit = found.get(ref + "^{}") or found.get(ref)  # an annotated tag's "^{}" is the commit
    if not commit:
        raise Failed("there is no release tag " + version)
    return commit


def stock(git, cache, url, commit):
    """The cached bare repository that holds commit, fetched if it doesn't."""
    repository = os.path.join(cache, re.sub(r"[^A-Za-z0-9.-]+", "_", url.split("://", 1)[-1]).strip("_"))
    if os.path.isdir(repository) and git.run("-C", repository, "fsck", "--no-dangling").returncode != 0:
        shutil.rmtree(repository)  # damaged: fetched anew
    if not os.path.isdir(repository):
        git("init", "--quiet", "--bare", "--template=", repository)
    if git.run("-C", repository, "cat-file", "-e", commit + "^{commit}").returncode != 0:
        git("-C", repository, "fetch", "--quiet", "--no-tags", "--depth", "1", url, commit)
    git("-C", repository, "update-ref", "refs/pin/" + commit, commit)
    return repository


def links(git, folder):
    """The submodules the checked-out tree records: {path: commit}."""
    found = {}
    for entry in git("-C", folder, "ls-tree", "-r", "-z", "--full-tree", "HEAD").split("\0"):
        if entry.startswith("160000 "):
            meta, path = entry.split("\t", 1)
            found[path] = meta.split()[2]
    return found


def addresses(git, folder):
    """{path: url} from the tree's .gitmodules."""
    modules = os.path.join(folder, ".gitmodules")
    if not os.path.isfile(modules):
        return {}
    values = {}
    for entry in git("config", "--file", modules, "--list", "-z").split("\0"):
        key, _, value = entry.partition("\n")
        if key.startswith("submodule."):
            name, _, what = key[len("submodule."):].rpartition(".")
            values.setdefault(name, {})[what] = value
    return {v["path"]: v.get("url") for v in values.values() if "path" in v}


def put(git, cache, url, commit, folder, placed, depth=0):
    """url's commit, checked out in folder, and its submodules in theirs.
    Appends (folder, commit) for each to placed."""
    repository = stock(git, cache, url, commit)
    git("init", "--quiet", "--template=", folder)
    git("-C", folder, "-c", "protocol.file.allow=always", "fetch", "--quiet", "--no-tags", "--depth", "1",
        repository, "refs/pin/" + commit)
    git("-C", folder, "checkout", "--quiet", "--detach", commit)
    placed.append((folder, commit))
    recorded = {path: at for path, at in links(git, folder).items() if (url, path) not in UNUSED}
    if not recorded:
        return
    if depth > 2:
        raise Refused("submodules nested too deeply")
    urls = addresses(git, folder)
    for path in recorded:  # all of them, before anything more is fetched
        if urls.get(path) not in SUBMODULES:
            raise Refused("unexpected submodule at %s: %r" % (path, urls.get(path)))
    for path, at in sorted(recorded.items()):
        put(git, cache, urls[path], at, os.path.join(folder, path), placed, depth + 1)


def confirm(git, placed):
    """Every repository is sound, is at its commit and holds nothing else."""
    for folder, commit in placed:
        if git("-C", folder, "rev-parse", "HEAD").strip() != commit:
            raise Refused("%s isn't at commit %s" % (folder, commit))
        git("-C", folder, "fsck", "--no-dangling")
        if git("-C", folder, "status", "--porcelain", "--untracked-files=all", "--ignore-submodules=all"):
            raise Refused("%s differs from commit %s" % (folder, commit))


def signer(git, folder):
    """Who signed the commit checked out in folder, checked here and now."""
    home = git.environment["GNUPGHOME"]
    os.mkdir(home, 0o700)
    with open(os.path.join(home, "gpg.conf"), "w") as out:
        out.write("no-autostart\n")
    keys = sorted(os.path.join(KEYS, name) for name in os.listdir(KEYS) if name.endswith(".asc"))
    subprocess.run(["gpg", "--batch", "--quiet", "--import"] + keys, check=True, capture_output=True,
                   stdin=subprocess.DEVNULL, env=git.environment, timeout=60)
    result = git.run("-C", folder, "verify-commit", "--raw", "HEAD", timeout=60)
    status = [line.split()[1:] for line in result.stderr.splitlines() if line.startswith("[GNUPG:] ")]
    words = [fields[0] for fields in status]
    valid = [fields[-1] for fields in status if fields[0] == "VALIDSIG"]
    if (result.returncode != 0 or words.count("GOODSIG") != 1 or len(valid) != 1
            or set(words) & {"BADSIG", "ERRSIG", "EXPSIG", "EXPKEYSIG", "REVKEYSIG"}):
        raise Unsigned("the release commit has no signature that can be verified")
    if valid[0] not in PINNED:
        raise Unsigned("the release commit is signed by an unexpected key: %s" % valid[0])
    return PINNED[valid[0]]


def fetch(commit, cache, dest, release=None):
    """Writes the source into dest. With release, returns who signed it."""
    if not re.match(r"[0-9a-f]{40}\Z", commit):
        raise Refused("not a commit id: %r" % commit[:50])
    who = ""
    os.makedirs(cache, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="echo-torrent-fetch.") as home:
        git = Git(home)
        if release and tag_commit(git, release) != commit:
            raise Moved("tag %s no longer names commit %s" % (release, commit))
        os.mkdir(dest, 0o700)  # fails if it is there: nothing of anyone's is in it
        try:
            placed = []
            put(git, os.path.abspath(cache), REPO, commit, os.path.abspath(dest), placed)
            confirm(git, placed)
            if release:
                who = signer(git, placed[0][0])
            for folder, _ in placed:
                shutil.rmtree(os.path.join(folder, ".git"))
            # What the release's tarball carries: the build takes its revision from it.
            with open(os.path.join(dest, "REVISION"), "w") as out:
                out.write(commit + "\n")
        except BaseException:
            shutil.rmtree(dest, ignore_errors=True)  # nothing half-made or unproven is left
            raise
    return who


def main(arguments):
    signal.alarm(1500)  # never for ever, whoever runs it
    options = dict(zip(arguments[::2], arguments[1::2]))
    try:
        for version in [options[k] for k in ("--release", "--resolve") if k in options]:
            if not re.match(r"\d{1,6}\.\d{1,6}\.\d{1,6}\Z", version):
                raise Refused("not a release version")
        if len(arguments) == 2 and "--resolve" in options:
            with tempfile.TemporaryDirectory(prefix="echo-torrent-fetch.") as home:
                print(tag_commit(Git(home), options["--resolve"]))
        elif len(arguments) == 2 * len(options) and {"--commit", "--cache", "--dest"} <= set(options) <= {
                "--commit", "--cache", "--dest", "--release"}:
            who = fetch(options["--commit"], options["--cache"], options["--dest"], options.get("--release"))
            if who:
                print(who)
        else:
            print(__doc__, file=sys.stderr)
            return 1
        return 0
    except Refused as problem:
        print("fetch-source: %s" % problem, file=sys.stderr)
        return problem.code
    except (Failed, OSError, ValueError, subprocess.SubprocessError) as problem:
        print("fetch-source: %s" % problem, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
