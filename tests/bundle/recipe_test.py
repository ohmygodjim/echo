#!/usr/bin/env python3
"""What the engine's recipe says when the system's libevent won't do. Nothing
is fetched or compiled: pkg-config is shown a libevent made here, and the
source is an empty stand-in.

  recipe_test.py BUILD_ENGINE_CMAKE
"""
import os, subprocess, sys, tempfile

RECIPE = os.path.abspath(sys.argv[1])


def build(work, version):
    """Runs the recipe with libevent at version (None: not there)."""
    packages = os.path.join(work, "pkg-%s" % version)
    source = os.path.join(work, "source")
    os.makedirs(packages, exist_ok=True)
    os.makedirs(source, exist_ok=True)
    if version:
        with open(os.path.join(packages, "libevent.pc"), "w") as out:
            out.write("Name: libevent\nDescription: stand-in\nVersion: %s\n" % version)
    # A source that doesn't configure: enough to see what a failed build says.
    with open(os.path.join(source, "CMakeLists.txt"), "w") as out:
        out.write('cmake_minimum_required(VERSION 3.21)\nproject(x NONE)\nmessage(FATAL_ERROR "stand-in")\n')
    open(os.path.join(source, "REVISION"), "w").close()
    environment = dict(os.environ, PKG_CONFIG_LIBDIR=packages, PKG_CONFIG_PATH="")
    said = subprocess.run(["cmake", "-DVERSION=0", "-DSOURCE_DIR=" + source,
                           "-DWORK_DIR=" + os.path.join(work, "work"), "-P", RECIPE],
                          capture_output=True, text=True, stdin=subprocess.DEVNULL, env=environment, timeout=60)
    return said.returncode, " ".join(said.stderr.split())  # CMake wraps its messages


def check(what, ok, detail=""):
    print(("  ok   " if ok else "  FAIL ") + what + ("" if ok else " " + str(detail)))
    if not ok:
        raise SystemExit(1)


with tempfile.TemporaryDirectory(prefix="echo-torrent-recipe.") as work:
    for version, found in ((None, "none"), ("2.1.12-stable", "2.1.12-stable")):
        code, said = build(work, version)
        check("refuses libevent %s and says how to repair" % found,
              code != 0 and "2.1.13 or newer, and found: %s" % found in said and "pacman -Syu libevent" in said, said)
    code, said = build(work, "2.1.13-stable")
    check("goes on with 2.1.13", code != 0 and "stand-in" in said and "or newer, and found" not in said
          and "newer than the 2.1 series" not in said, said)
    code, said = build(work, "2.2.1-alpha")
    check("a newer series that fails to build is named", code != 0 and "newer than the 2.1 series" in said, said)
