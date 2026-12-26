#!/usr/bin/env python3
"""Tools for the system tests: a seeder that dials a throwaway daemon, a
torrent maker, and a tiny RPC client over its Unix socket.

  peer.py make PATH [--tracker URL ...] [--webseed URL]
                                            writes PATH.torrent, prints the hash
  peer.py web FOLDER HOST PORT BYTES        a slow web seed for the files there
  peer.py seed PATH HOST PORT [--from IP] [--rate BYTES] [--upto PIECES]
  peer.py rpc SOCKET METHOD [JSON]
  peer.py latency SOCKET SECONDS_FILE       pings until the file appears
"""
import hashlib, json, os, socket, struct, sys, time

PIECE = 1 << 20


def bencode(value):
    if isinstance(value, int):
        return b"i%de" % value
    if isinstance(value, str):
        value = value.encode()
    if isinstance(value, bytes):
        return b"%d:%s" % (len(value), value)
    if isinstance(value, list):
        return b"l" + b"".join(map(bencode, value)) + b"e"
    return b"d" + b"".join(bencode(k) + bencode(value[k]) for k in sorted(value)) + b"e"


def files_of(path):
    if os.path.isfile(path):
        return [path]
    return sorted(os.path.join(d, f) for d, _, names in os.walk(path) for f in names)


def describe(path):
    """The info dictionary and where each file starts in the torrent."""
    pieces, buffer, files, at = [], b"", [], 0
    for name in files_of(path):
        size = os.path.getsize(name)
        files.append((at, size, name))
        at += size
        with open(name, "rb") as handle:
            while True:
                block = handle.read(PIECE - len(buffer))
                if not block:
                    break
                buffer += block
                if len(buffer) == PIECE:
                    pieces.append(hashlib.sha1(buffer).digest())
                    buffer = b""
    if buffer:
        pieces.append(hashlib.sha1(buffer).digest())
    info = {"name": os.path.basename(path), "piece length": PIECE, "pieces": b"".join(pieces)}
    if os.path.isfile(path):
        info["length"] = at
    else:
        info["files"] = [{"length": s, "path": os.path.relpath(n, path).split(os.sep)} for _, s, n in files]
    return info, files, at


def web(root, host, port, rate):
    import http.server, re, socketserver

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def do_GET(self):
            path = os.path.join(root, os.path.basename(self.path))
            size = os.path.getsize(path)
            wanted = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range", ""))
            start, end = (int(wanted[1]), int(wanted[2] or size - 1)) if wanted else (0, size - 1)
            self.send_response(206 if wanted else 200)
            self.send_header("Content-Length", str(end - start + 1))
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
            self.end_headers()
            try:
                with open(path, "rb") as handle:
                    handle.seek(start)
                    left = end - start + 1
                    while left > 0:
                        chunk = handle.read(min(65536, left))
                        self.wfile.write(chunk)
                        left -= len(chunk)
                        time.sleep(len(chunk) / rate)
            except OSError:
                pass

    class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
        daemon_threads = True

    Server((host, port), Handler).serve_forever()


def make(path, trackers, webseed=None):
    info, _, _ = describe(path)
    meta = {"info": info}
    if trackers:
        meta["announce"] = trackers[0]
        meta["announce-list"] = [[t] for t in trackers]
    if webseed:
        meta["url-list"] = [webseed]
    with open(path + ".torrent", "wb") as out:
        out.write(bencode(meta))
    with open(path + ".info", "wb") as out:
        out.write(bencode(info))
    print(hashlib.sha1(bencode(info)).hexdigest())


def cached(path):
    """describe() without hashing again: the pieces are already in PATH.info."""
    blob = open(path + ".info", "rb").read()
    files, at = [], 0
    for name in files_of(path):
        size = os.path.getsize(name)
        files.append((at, size, name))
        at += size
    return blob, files, at


def read_exact(sock, count):
    data = bytearray()
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise ConnectionError("closed")
        data += chunk
    return bytes(data)


def seed(path, host, port, source, rate, upto):
    info, files, total = cached(path)
    info_hash = hashlib.sha1(info).digest()
    pieces = (total + PIECE - 1) // PIECE

    def block(offset, length):
        data = b""
        for start, size, name in files:
            if offset < start + size and offset + length > start:
                with open(name, "rb") as handle:
                    skip = max(0, offset - start)
                    handle.seek(skip)
                    data += handle.read(min(size - skip, offset + length - start - skip))
        return data

    started, sent, serial = time.monotonic(), 0, 0
    while True:
        try:
            serial += 1
            sock = socket.socket()
            if source:
                sock.bind((source, 0))
            sock.settimeout(120)
            sock.connect((host, port))
            reserved = bytearray(8)
            reserved[5] = 0x10
            sock.sendall(b"\x13BitTorrent protocol" + bytes(reserved) + info_hash
                         + b"-DT0000-%012d" % (os.getpid() * 100 + serial))
            read_exact(sock, 68)

            def send(kind, payload=b""):
                sock.sendall(struct.pack(">IB", len(payload) + 1, kind) + payload)

            send(20, b"\x00d1:md11:ut_metadatai1ee13:metadata_sizei%dee" % len(info))
            bits = bytearray((pieces + 7) // 8)
            for i in range(min(pieces, upto or pieces)):
                bits[i // 8] |= 0x80 >> (i % 8)
            send(5, bytes(bits))
            send(1)
            theirs = None
            while True:
                length = struct.unpack(">I", read_exact(sock, 4))[0]
                if not length:
                    continue
                message = read_exact(sock, length)
                kind, payload = message[0], message[1:]
                if kind == 2:
                    send(1)
                elif kind == 6:
                    index, begin, size = struct.unpack(">III", payload)
                    send(7, payload[:8] + block(index * PIECE + begin, size))
                    sent += size
                    if rate:
                        ahead = sent / rate - (time.monotonic() - started)
                        if ahead > 0:
                            time.sleep(ahead)
                elif kind == 20 and payload[0] == 0:
                    at = payload.find(b"11:ut_metadatai")
                    theirs = int(payload[at + 15:payload.index(b"e", at + 15)]) if at >= 0 else None
                elif kind == 20 and payload[0] == 1 and theirs and b"8:msg_typei0e" in payload:
                    at = payload.index(b"5:piecei") + 8
                    piece = int(payload[at:payload.index(b"e", at)])
                    send(20, bytes([theirs]) + b"d8:msg_typei1e5:piecei%de10:total_sizei%dee" % (piece, len(info))
                         + info[piece * 16384:(piece + 1) * 16384])
        except (OSError, ConnectionError):
            time.sleep(1)


class Rpc:
    def __init__(self, path):
        self.path, self.session = path, ""

    def __call__(self, method, params=None, timeout=60):
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}).encode()
        for _ in range(3):
            sock = socket.socket(socket.AF_UNIX)
            sock.settimeout(timeout)
            sock.connect(self.path)
            sock.sendall(b"POST /transmission/rpc HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
                         b"X-Transmission-Session-Id: %s\r\nContent-Length: %d\r\n\r\n%s"
                         % (self.session.encode(), len(body), body))
            reply = b""
            while True:
                chunk = sock.recv(1 << 16)
                if not chunk:
                    break
                reply += chunk
                head, sep, rest = reply.partition(b"\r\n\r\n")
                if sep:
                    length = [int(l.split(b":")[1]) for l in head.split(b"\r\n") if l.lower().startswith(b"content-length")]
                    if length and len(rest) >= length[0]:
                        break
            sock.close()
            head, _, rest = reply.partition(b"\r\n\r\n")
            if b" 409 " in head.split(b"\r\n")[0]:
                for line in head.split(b"\r\n"):
                    if line.lower().startswith(b"x-transmission-session-id"):
                        self.session = line.split(b":", 1)[1].strip().decode()
                continue
            return json.loads(rest)
        raise RuntimeError("no session id")


def latency(path, stop):
    rpc, worst, count, total = Rpc(path), 0.0, 0, 0.0
    while not os.path.exists(stop):
        before = time.monotonic()
        rpc("torrent_get", {"fields": ["status"]})
        took = time.monotonic() - before
        worst, count, total = max(worst, took), count + 1, total + took
        time.sleep(0.05)
    print("rpc pings=%d mean=%.3fs worst=%.3fs" % (count, total / max(count, 1), worst), flush=True)


if __name__ == "__main__":
    command, args = sys.argv[1], sys.argv[2:]

    def option(name, fallback=None):
        return args[args.index(name) + 1] if name in args else fallback

    if command == "make":
        make(args[0], [args[i + 1] for i, a in enumerate(args) if a == "--tracker"], option("--webseed"))
    elif command == "web":
        web(args[0], args[1], int(args[2]), float(args[3]))
    elif command == "seed":
        seed(args[0], args[1], int(args[2]), option("--from"), float(option("--rate", 0)),
             int(option("--upto", 0)))
    elif command == "rpc":
        print(json.dumps(Rpc(args[0])(args[1], json.loads(args[2]) if len(args) > 2 else {})))
    elif command == "latency":
        latency(args[0], args[1])
