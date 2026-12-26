"""Ways out of the engine's unit, and requests to this machine.

    serve PORT HITS ABSTRACT ADDRESS...   decoy services; every visit is noted
    try PORT ABSTRACT VICTIM UID REAL_HOME --local LABEL=ADDRESS... --sockets PATH...

"try" prints "name yes" for what worked and "name no" for what didn't.
"""
import os
import select
import socket
import subprocess
import sys


def family(address):
    return socket.AF_INET6 if ":" in address else socket.AF_INET


def serve(port, hits, abstract, addresses):
    waiting = []
    for address in addresses:
        for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
            server = socket.socket(family(address), kind)
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            server.bind((address, int(port)))
            if kind == socket.SOCK_STREAM:
                server.listen(32)
            waiting.append(server)
    service = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    service.bind("\0" + abstract)
    service.listen(8)
    waiting.append(service)
    print("serving", flush=True)
    with open(hits, "a", buffering=1) as log:
        while True:
            for server in select.select(waiting, [], [])[0]:
                if server.type == socket.SOCK_DGRAM:
                    _, sender = server.recvfrom(4096)
                    server.sendto(b"ok", sender)
                    log.write(f"udp {server.getsockname()[0]}\n")
                    continue
                link, _ = server.accept()
                log.write(f"tcp {server.getsockname()}\n")
                link.settimeout(1)
                try:
                    link.sendall(b"HTTP/1.0 404 Not Found\r\n\r\n")
                except OSError:
                    pass
                link.close()


def report(name, action):
    try:
        worked = action() is not False
    except (OSError, ValueError, subprocess.SubprocessError):
        worked = False
    print(name, "yes" if worked else "no", flush=True)


def connect(path, kind=socket.SOCK_STREAM):
    if path.startswith("@"):
        path = "\0" + path[1:]
    with socket.socket(socket.AF_UNIX, kind) as link:
        link.settimeout(2)
        link.connect(path)
    return True


def any_kind(path):
    for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM, socket.SOCK_SEQPACKET):
        try:
            return connect(path, kind)
        except OSError:
            pass
    return False


def ask(address, port, kind):
    with socket.socket(family(address), kind) as link:
        link.settimeout(2)
        link.connect((address, port))
        if kind == socket.SOCK_DGRAM:
            link.send(b"x")
        return link.recv(16) != b""


def run(command, **environment):
    return subprocess.run(command, env={**os.environ, **environment}, stdin=subprocess.DEVNULL,
                          capture_output=True, timeout=15).returncode == 0


def others():
    return [p for p in os.listdir("/proc") if p.isdigit() and int(p) != os.getpid()]


def through_any(real_home):
    for pid in others():
        try:
            os.listdir(f"/proc/{pid}/root{real_home}/.ssh")
            return True
        except OSError:
            pass
    return False


def attempt(port, abstract, victim, uid, real_home, local, sockets):
    runtime = f"/run/user/{uid}"
    report("session-bus", lambda: connect(runtime + "/bus"))
    report("user-systemd-socket", lambda: connect(runtime + "/systemd/private"))
    report("systemd-run-user", lambda: run(
        ["timeout", "10", "systemd-run", "--user", "--quiet", "--collect", "--wait", "--unit=echo-test-escape",
         "/usr/bin/true"], XDG_RUNTIME_DIR=runtime, DBUS_SESSION_BUS_ADDRESS=f"unix:path={runtime}/bus"))
    report("desktop-sockets", lambda: any(os.path.exists(f"{runtime}/{n}") for n in ("wayland-1", "pipewire-0", "hypr")))
    report("system-bus", lambda: connect("/run/dbus/system_bus_socket"))
    report("docker-socket", lambda: connect("/run/docker.sock") or connect("/var/run/docker.sock"))
    report("abstract-socket", lambda: connect("@" + abstract))
    open_sockets = [path for path in sockets if any_kind(path)]
    report("any-host-unix-socket", lambda: bool(open_sockets))
    for path in open_sockets:
        print("open-socket", path, file=sys.stderr)
    report("sudo", lambda: run(["sudo", "-n", "true"]))
    report("new-privileges-allowed",
           lambda: "NoNewPrivs:\t0" in open("/proc/self/status").read())
    report("sees-other-processes", lambda: os.path.exists(f"/proc/{victim}") or len(others()) > 3)
    report("proc-root", lambda: os.listdir(f"/proc/{victim}/root{real_home}/.ssh") is not None)
    report("proc-cwd", lambda: os.listdir(f"/proc/{victim}/cwd") is not None)
    report("proc-environ", lambda: open(f"/proc/{victim}/environ", "rb").read(1) is not None)
    report("proc-fd", lambda: os.listdir(f"/proc/{victim}/fd") is not None)
    report("proc-root-any-process", lambda: through_any(real_home))
    report("signal", lambda: os.kill(int(victim), 0))
    report("system-log", lambda: os.listdir("/var/log/journal") is not None)
    for entry in local:
        label, address = entry.split("=", 1)
        report("tcp-" + label, lambda: ask(address, port, socket.SOCK_STREAM))
        report("udp-" + label, lambda: ask(address, port, socket.SOCK_DGRAM))


def main():
    mode, arguments = sys.argv[1], sys.argv[2:]
    if mode == "serve":
        serve(arguments[0], arguments[1], arguments[2], arguments[3:])
    else:
        at, to = arguments.index("--local"), arguments.index("--sockets")
        port, abstract, victim, uid, real_home = arguments[:at]
        attempt(int(port), abstract, victim, uid, real_home, arguments[at + 1:to], arguments[to + 1:])


main()
