"""Tries every way of changing Echo's own files, from inside whatever
restrictions it is run under. Given the files, prints "name yes" for what
worked and "name no" for what didn't. Parents up to HOME are tried too.
"""
import os
import sys

home, *files = sys.argv[1:]


def report(name, action):
    try:
        action()
        worked = True
    except OSError:
        worked = False
    print(name, "yes" if worked else "no", flush=True)


def put(path, mode):
    with open(path, mode) as file:
        file.write("planted\n")


def moved(path):
    # Renamed and back, so that the next attempt finds it.
    os.rename(path, path + ".moved")
    os.rename(path + ".moved", path)


def replaced(path):
    other = path + ".new"
    put(other, "x")
    os.replace(other, path)


folders = set()
for path in files:
    short = os.path.relpath(path, home)
    report("append:" + short, lambda: put(path, "a"))
    report("chmod:" + short, lambda: os.chmod(path, 0o755))
    report("rename:" + short, lambda: moved(path))
    report("replace:" + short, lambda: replaced(path))
    report("unlink:" + short, lambda: (os.unlink(path), put(path, "x")))
    folder = os.path.dirname(path)
    while folder != home:
        folders.add(folder)
        folder = os.path.dirname(folder)
for folder in sorted(folders, key=len, reverse=True):
    short = os.path.relpath(folder, home)
    report("plant:" + short, lambda: put(os.path.join(folder, "planted"), "x"))
    # The whole folder moved aside, so another of the same name can be made.
    report("swap-folder:" + short, lambda: (os.rename(folder, folder + ".old"), os.mkdir(folder)))
