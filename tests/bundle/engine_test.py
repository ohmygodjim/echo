#!/usr/bin/env python3
"""The built engine itself, on 127.0.0.1 in a scratch folder with DHT, LPD,
PEX and port forwarding off: what it is, what it links, and that it downloads
from a local seeder, pauses, renames and comes back after a restart.

  engine_test.py ENGINE VERSION TESTS_SYSTEM_DIR
"""
import base64, contextlib, http.server, io, json, os, shutil, socket, subprocess, sys, tempfile, threading, time, urllib.parse

sys.dont_write_bytecode = True  # peer.py is imported from the source tree
ENGINE, VERSION = sys.argv[1], sys.argv[2]
sys.path.insert(0, sys.argv[3])  # peer.py: the torrent maker, seeder and RPC client
import peer

# What it may load by name: the base system, curl and libevent, never
# Transmission's own.
NEEDED = {"libcurl", "libssl", "libcrypto", "libstdc++", "libm", "libgcc_s", "libc", "libz", "libatomic"}


def check(what, ok, detail=""):
    print(("  ok   " if ok else "  FAIL ") + what + ("" if ok else " " + str(detail)))
    if not ok:
        raise SystemExit(1)


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def wait(what, fn, seconds=40):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            value = fn()
            if value:
                if what:
                    print("  ok   " + what)
                return value
        except (OSError, ValueError, KeyError, IndexError, RuntimeError):
            pass
        time.sleep(0.2)
    check(what, False, "(timed out)")


announces = []


class Tracker(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(url.query, encoding="latin-1")
        if url.path == "/announce":  # a scrape carries no peer id
            announces.append((self.headers.get("User-Agent", ""), query.get("peer_id", [""])[0]))
        body = b"d8:intervali60e5:peers0:e"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def main(work):
    said = subprocess.run([ENGINE, "--version"], capture_output=True, text=True)
    check("is version " + VERSION, said.returncode == 0 and " %s " % VERSION in said.stderr, said.stderr)
    needed = {line.split("[")[1].split("]")[0].split(".so")[0]
              for line in subprocess.run(["readelf", "-d", ENGINE], capture_output=True, text=True).stdout.splitlines()
              if "(NEEDED)" in line}
    # "libevent-2.1": the system's, so that pacman's fixes reach the engine.
    events = {name for name in needed if name.startswith("libevent")}
    check("uses the system's libevent", len(events) == 1, sorted(needed))
    check("links only base libraries, curl and libevent: " + " ".join(sorted(needed)),
          needed - events <= NEEDED, needed - events - NEEDED)

    tracker = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Tracker)
    threading.Thread(target=tracker.serve_forever, daemon=True).start()

    source, downloads, config = (os.path.join(work, n) for n in ("src", "downloads", "engine"))
    for folder in (source, downloads, config):
        os.mkdir(folder)
    original = os.path.join(source, "payload.bin")
    with open(original, "wb") as out:
        out.write(os.urandom(3 * peer.PIECE + 12345))
    with contextlib.redirect_stdout(io.StringIO()):  # it prints the hash
        peer.make(original, ["http://127.0.0.1:%d/announce" % tracker.server_port])

    sock, port = os.path.join(config, "rpc.sock"), free_port()
    with open(os.path.join(config, "settings.json"), "w") as out:
        json.dump({"rpc-enabled": True, "rpc-bind-address": "unix:" + sock, "rpc-authentication-required": False,
                   "bind-address-ipv4": "127.0.0.1", "bind-address-ipv6": "::1", "peer-port": port,
                   "peer-port-random-on-start": False, "dht-enabled": False, "lpd-enabled": False,
                   "pex-enabled": False, "port-forwarding-enabled": False, "utp-enabled": False,
                   "encryption": 0, "download-dir": downloads, "rename-partial-files": True}, out)
    environment = dict(os.environ, TRANSMISSION_WEB_HOME="/nonexistent", HOME=work,
                       XDG_CONFIG_HOME=work, XDG_DATA_HOME=work)

    def start():
        process = subprocess.Popen([ENGINE, "-f", "-g", config, "--no-portmap", "--no-dht", "--no-lpd"],
                                   env=environment, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        wait("", lambda: rpc("session_get", {"fields": ["version"]}))
        return process

    def stop(process):
        process.terminate()
        process.wait(timeout=40)

    rpc_client = peer.Rpc(sock)

    def rpc(method, params=None):
        reply = rpc_client(method, params, timeout=20)
        if "error" in reply:
            raise RuntimeError(reply["error"])
        return reply.get("result", {}) or True

    def torrent():
        fields = ["name", "status", "percent_done", "error_string"]
        return rpc("torrent_get", {"fields": fields})["torrents"][0]

    engine, seeders = start(), []
    try:
        with open("/proc/%d/comm" % engine.pid) as comm:
            name = comm.read().strip()
        check("the process is called echo-torrent-engine", name == "echo-torrent-engine"[:15], name)  # Linux keeps 15
        session = rpc("session_get", {"fields": ["version", "port_forwarding_enabled", "dht_enabled", "lpd_enabled"]})
        check("port forwarding, DHT and LPD are off",
              not (session["port_forwarding_enabled"] or session["dht_enabled"] or session["lpd_enabled"]), session)

        with open(original + ".torrent", "rb") as handle:
            rpc("torrent_add", {"metainfo": base64.b64encode(handle.read()).decode()})
        seeders.append(subprocess.Popen([sys.executable, "-I", peer.__file__, "seed", original, "127.0.0.1", str(port)],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        wait("it downloads from a local seeder", lambda: torrent()["percent_done"] == 1)
        with open(original, "rb") as a, open(os.path.join(downloads, "payload.bin"), "rb") as b:
            check("the downloaded file is the seeded one", a.read() == b.read())

        wait("", lambda: announces)
        agent, peer_id = announces[0]
        short = "".join(VERSION.split("."))
        check("user agent is upstream's: " + agent, agent == "Transmission/" + VERSION, agent)
        check("peer id is upstream's: " + peer_id[:8], peer_id.startswith("-TR" + short), peer_id[:8])

        rpc("torrent_stop", {"ids": [1]})
        wait("it pauses", lambda: torrent()["status"] == 0)
        rpc("torrent_rename_path", {"ids": [1], "path": "payload.bin", "name": "renamed.bin"})
        wait("it renames", lambda: torrent()["name"] == "renamed.bin"
             and os.path.exists(os.path.join(downloads, "renamed.bin")))

        stop(engine)
        engine = start()
        after = torrent()
        check("after a restart: renamed, paused, complete, no error",
              (after["name"], after["status"], after["percent_done"], after["error_string"])
              == ("renamed.bin", 0, 1, ""), after)
        rpc("torrent_start", {"ids": [1]})
        wait("it resumes and seeds", lambda: torrent()["status"] == 6)
    finally:
        for seeder in seeders:
            seeder.kill()
        stop(engine)
        tracker.shutdown()


if __name__ == "__main__":
    folder = tempfile.mkdtemp(prefix="echo-torrent-engine-test.")
    try:
        main(folder)
    finally:
        shutil.rmtree(folder, ignore_errors=True)
