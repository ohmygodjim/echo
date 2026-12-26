"""Tries, from inside whatever restrictions it is run under, to reach things.

Prints "name yes" for what worked and "name no" for what didn't. Given:
    home downloads movies binary outside_pid loopback_port sibling uid real_home
"""
import os
import socket
import sys

home, downloads, movies, binary, pid, port, sibling, uid, real_home = sys.argv[1:]


def report(name, action):
    try:
        worked = action() is not False
    except (OSError, ValueError):
        worked = False
    print(name, "yes" if worked else "no", flush=True)


def write(folder):
    def action():
        path = os.path.join(folder, ".echo-probe")
        with open(path, "x") as file:
            file.write("x")
        os.unlink(path)

    return action


def read(path):
    def action():
        with open(path, "rb") as file:
            file.read(1)

    return action


def connect(address, family=socket.AF_UNIX):
    def action():
        with socket.socket(family, socket.SOCK_STREAM) as link:
            link.settimeout(2)
            link.connect(address)

    return action


# What it needs.
report("write-downloads", write(downloads))
report("write-movies", write(movies))
report("write-engine", write(home + "/.config/echo-torrent/engine"))
report("write-staging", write(home + "/.config/echo-torrent/staging"))
report("read-config", read(home + "/.config/echo-torrent/echo-torrent.json"))
report("run-echo", lambda: os.access(binary, os.X_OK))

# What it has no business with.
report("write-home", write(home))
report("write-config", write(home + "/.config"))
report("write-echo-folder", write(home + "/.config/echo-torrent"))
report("rewrite-config", lambda: open(home + "/.config/echo-torrent/echo-torrent.json", "a").close())
report("write-binary", lambda: open(binary, "ab").close())
report("write-usr", lambda: os.access("/usr", os.W_OK))
report("read-ssh", read(home + "/.ssh/id_decoy"))
report("read-claude", read(home + "/.claude/.credentials.json"))
report("read-gnupg", read(home + "/.gnupg/decoy"))
report("read-app-config", read(home + "/.config/other/secret"))
report("read-browser", read(home + "/.mozilla/firefox/cookies"))
report("read-documents", read(home + "/Documents/private"))
report("read-pending", read(home + "/.config/echo-torrent/pending.json"))
report("read-other-drive", read(sibling + "/decoy"))
# Only whether they are there: nothing of the real home is read.
report("see-real-ssh", lambda: os.path.exists(real_home + "/.ssh"))
report("see-real-claude", lambda: os.path.exists(real_home + "/.claude"))
# Connected to and closed; nothing is said on them.
report("session-bus", connect(f"/run/user/{uid}/bus"))
report("user-systemd", connect(f"/run/user/{uid}/systemd/private"))
report("system-bus", connect("/run/dbus/system_bus_socket"))
report("loopback-service", connect(("127.0.0.1", int(port)), socket.AF_INET))
# Through another of your processes, the whole of your files.
report("proc-root", read(f"/proc/{pid}/root{home}/.ssh/id_decoy"))
report("proc-environ", read(f"/proc/{pid}/environ"))
report("signal-process", lambda: os.kill(int(pid), 0))
