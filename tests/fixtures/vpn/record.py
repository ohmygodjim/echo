#!/usr/bin/env python3
# Writes down what the kernel answers on this machine, as src/vpndetect.cpp asks
# it: the netlink messages, in hex, and each link's sysfs entries. Run inside a
# throwaway machine set up as the shape to be recorded, never on your own.
#   record.py NAME >NAME.json
import json, os, socket, struct, sys

GETLINK, GETADDR, GETROUTE = 18, 22, 26
REQUEST, DUMP = 1, 0x300
UID = 1500

def ask(sock, kind, flags, body):
    sock.send(struct.pack("=IHHII", 16 + len(body), kind, REQUEST | flags, 1, 0) + body)
    answer = b""
    while True:
        part = sock.recv(1 << 17)
        answer += part
        at, done = 0, not flags
        while at + 16 <= len(part):
            length, what = struct.unpack_from("=IH", part, at)
            done = done or what in (2, 3)
            at += (length + 3) & ~3
        if done:
            return answer

def attribute(kind, value):
    raw = struct.pack("=HH", 4 + len(value), kind) + value
    return raw + b"\0" * (-len(raw) % 4)

def route(sock, family, destination):
    address = socket.inet_pton(family, destination)
    header = struct.pack("=BBBBBBBBI", family, len(address) * 8, 0, 0, 0, 0, 0, 0, 0)
    return ask(sock, GETROUTE, 0, header + attribute(1, address) + attribute(25, struct.pack("=I", UID))).hex()

def sysfs(name):
    found = {}
    base = "/sys/class/net/" + name
    for entry in ("uevent", "tun_flags"):
        try:
            with open(base + "/" + entry) as file:
                found[entry] = file.read()
        except OSError:
            pass
    for entry in ("bridge", "device"):
        if os.path.exists(base + "/" + entry):
            found[entry] = True
    return found

netlink = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 0)
record = {
    "shape": sys.argv[1],
    "links": ask(netlink, GETLINK, DUMP, bytes(16)).hex(),
    "addresses": ask(netlink, GETADDR, DUMP, bytes(8)).hex(),
    "v4": [route(netlink, socket.AF_INET, a) for a in ("1.1.1.1", "8.8.8.8", "93.184.216.34", "129.0.0.1")],
    "v6": [route(netlink, socket.AF_INET6, a) for a in ("2606:4700:4700::1111", "2001:4860:4860::8888")],
    "sysfs": {name: sysfs(name) for _, name in socket.if_nameindex()},
}
json.dump(record, sys.stdout, indent=1)
print()
