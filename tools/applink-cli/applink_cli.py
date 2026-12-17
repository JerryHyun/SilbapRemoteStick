#!/usr/bin/env python3
"""Command-line test client for the stick's app link protocol, version 2.

Stdlib only. Transports: Wi-Fi TCP (HMAC-tagged, NOT encrypted), USB setup
serial channel, and loopback (a host binary on stdin/stdout).
"""
import argparse
import hashlib
import hmac
import os
import secrets
import select
import socket
import struct
import subprocess
import sys
import zlib

PROTO_VERSION = 2
HEADER = struct.Struct("<BBHBBH")
MAX_BODY = 1024
MAX_CHUNK = 1019
WIFI_PORT = 7301
TAG_LEN = 16
TIMEOUT = 10.0

OP_HELLO, OP_INFO, OP_OPEN_PAIRING = 0x01, 0x02, 0x05
OP_LIST, OP_STAT, OP_DELETE, OP_MOVE = 0x10, 0x11, 0x12, 0x13
OP_SEND_BEGIN, OP_SEND_COMMIT, OP_SEND_ABORT = 0x20, 0x22, 0x23
OP_TEST_FILE, OP_SEND_CHUNK, OP_APP_KEY_SET = 0x24, 0x25, 0x32
OP_NOTIFY = 0x7F

RESULTS = {
    0: "OK", 1: "BAD_FRAME", 2: "UNSUPPORTED", 3: "VERSION", 4: "NOT_PAIRED",
    5: "PAIRING_CLOSED", 7: "WRONG_LINK", 10: "BUSY_MACHINE",
    11: "BUSY_OTHER_DEVICE", 12: "BUSY_STICK", 20: "NO_CARD",
    21: "CARD_NEEDS_PREP", 22: "CARD_ERROR", 23: "NO_SPACE", 30: "BAD_PATH",
    31: "NOT_FOUND", 32: "EXISTS", 33: "BAD_CURSOR", 34: "READ_ONLY", 35: "IN_USE",
    40: "XFER_UNKNOWN", 41: "XFER_INCOMPLETE", 42: "CRC_MISMATCH",
    50: "INTERNAL",
}
R = {v: k for k, v in RESULTS.items()}
HINTS = {
    "BUSY_MACHINE": "The machine wrote to the stick a moment ago. Wait, then run the command again by hand.",
    "WRONG_LINK": "Not allowed on Wi-Fi. Use Bluetooth or the USB cable.",
    "NOT_PAIRED": "This link is not paired. Pair first, or use a saved key with --key-file.",
    "PAIRING_CLOSED": "The pairing window is closed. Hold the stick button for 2 seconds.",
    "BUSY_OTHER_DEVICE": "Another device is sending or changing files.",
    "CARD_NEEDS_PREP": "The card is not usable as it is.",
}
COLOURS = ["red", "orange", "yellow", "green", "cyan", "blue", "purple", "pink"]
DISK_KINDS = {0: "none", 1: "card", 2: "internal"}
CARD_STATES = {0: "no card", 1: "ok", 2: "unreadable", 3: "exFAT or NTFS",
               4: "FAT without partition table", 5: "other partition table",
               6: "too big", 7: "file system broken"}
WIFI_STATES = {0: "off", 1: "connecting", 2: "online"}
CONFLICT = {"fail": 0, "replace": 1, "number": 2}


def result_name(code):
    return RESULTS.get(code, "UNKNOWN(%d)" % code)


class CliError(Exception):
    """Any failure that ends the command with a message and exit code 1."""


class LinkError(CliError):
    pass


class ProtocolError(CliError):
    pass


class ResultError(CliError):
    def __init__(self, status, body=b"", what=""):
        self.status = status
        self.body = body
        name = result_name(status)
        msg = "%s%s" % (what + ": " if what else "", name)
        if status == R["VERSION"] and body:
            msg += " (stick speaks version %d)" % body[0]
        if name in HINTS:
            msg += ". " + HINTS[name]
        super().__init__(msg)


# ---------------------------------------------------------------- encoding

def enc_str(s):
    b = s.encode("utf-8")
    if len(b) > 255:
        raise CliError("string too long: %r" % s[:20])
    return bytes([len(b)]) + b


class Reader:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def take(self, n):
        if self.pos + n > len(self.data):
            raise ProtocolError("response body too short")
        b = self.data[self.pos:self.pos + n]
        self.pos += n
        return b

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack("<H", self.take(2))[0]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def u64(self):
        return struct.unpack("<Q", self.take(8))[0]

    def str(self):
        n = self.u8()
        try:
            return self.take(n).decode("utf-8")
        except UnicodeDecodeError:
            raise ProtocolError("string is not UTF-8")


def encode_frame(op, seq, body=b"", status=0, ver=PROTO_VERSION, flags=0):
    if len(body) > MAX_BODY:
        raise CliError("frame body too long")
    return HEADER.pack(ver, op, seq, status, flags, len(body)) + body


def decode_frame(data):
    if len(data) < HEADER.size:
        raise ProtocolError("short frame")
    ver, op, seq, status, flags, ln = HEADER.unpack_from(data)
    if len(data) != HEADER.size + ln:
        raise ProtocolError("frame length does not match header")
    return {"ver": ver, "op": op, "seq": seq, "status": status,
            "flags": flags, "body": data[HEADER.size:]}


def hello_request():
    return struct.pack("<BBI", PROTO_VERSION, PROTO_VERSION, 0) + enc_str("cli")


def parse_hello(body):
    r = Reader(body)
    return {"version": r.u8(), "caps": r.u32(), "fw": r.str(), "id": r.str(),
            "colour": r.u8(), "name": r.str(), "window": r.u8()}


def parse_info(body):
    r = Reader(body)
    return {"disk": r.u8(), "card": r.u8(), "total": r.u64(), "free": r.u64(),
            "generation": r.u32(), "bonds": r.u8(), "busy": r.u8(),
            "busy_platform": r.str(), "wifi": r.u8()}


def list_request(folder, cursor):
    return enc_str(folder) + cursor + b"\x00"


def parse_list(body):
    r = Reader(body)
    gen = r.u32()
    total = r.u32()
    cursor = r.take(8)
    count = r.u8()
    entries = []
    for _ in range(count):
        name = r.str()
        size = r.u32()
        kind = r.u8()
        entries.append({"name": name, "size": size, "folder": kind == 1})
    return {"generation": gen, "total": total, "cursor": cursor,
            "entries": entries}


def parse_stat(body):
    r = Reader(body)
    return {"exists": r.u8() != 0, "size": r.u32(), "generation": r.u32()}


def delete_request(paths):
    return bytes([len(paths)]) + b"".join(enc_str(p) for p in paths)


def parse_delete(body, count):
    r = Reader(body)
    gen = r.u32()
    free = r.u64()
    return {"generation": gen, "free": free,
            "results": [r.u8() for _ in range(count)]}


def move_request(items):
    return bytes([len(items)]) + b"".join(enc_str(a) + enc_str(b) for a, b in items)


def parse_move(body, count):
    r = Reader(body)
    gen = r.u32()
    return {"generation": gen, "results": [r.u8() for _ in range(count)]}


def begin_request(path, size, crc, conflict):
    return enc_str(path) + struct.pack("<IIB", size, crc, conflict)


def parse_begin(body):
    r = Reader(body)
    return {"xfer": r.u8(), "max_chunk": r.u16(), "window": r.u16(),
            "resume": r.u32()}


def parse_receipt(body):
    r = Reader(body)
    return {"folder": r.str(), "name": r.str(), "original": r.str(),
            "changed": r.u8() != 0, "reason": r.u8(), "size": r.u32(),
            "crc": r.u32()}


def reason_text(reason):
    parts = []
    if reason & 1:
        parts.append("name existed (conflict)")
    if reason & 2:
        parts.append("not representable on FAT (characters mapped, trailing dots or spaces removed)")
    if reason & 4:
        parts.append("shortened")
    return ", ".join(parts)


# -------------------------------------------------------------- transports

def _read_header_frame(read_exact):
    head = read_exact(HEADER.size)
    ln = HEADER.unpack(head)[5]
    if ln > MAX_BODY:
        raise ProtocolError("frame body too long (%d)" % ln)
    return head + (read_exact(ln) if ln else b"")


class WifiTransport:
    """TCP port 7301, handshake and 16-byte HMAC tags (protocol.md 3.2).
    Frames are authenticated but NOT encrypted."""

    def __init__(self, host, key, port=WIFI_PORT, timeout=TIMEOUT):
        if len(key) != 32:
            raise CliError("the key file must hold exactly 32 bytes")
        try:
            self.sock = socket.create_connection((host, port), timeout=timeout)
        except OSError as e:
            raise LinkError("cannot connect to %s:%d: %s" % (host, port, e))
        self.sock.settimeout(timeout)
        self.tx = 0
        self.rx = 0
        try:
            self._handshake(key)
        except (OSError, LinkError):
            self.close()
            raise

    def _handshake(self, key):
        nc = secrets.token_bytes(16)
        self.sock.sendall(b"HLW1" + nc)
        head = self._read(20)
        if head[:4] != b"HLW1":
            raise LinkError("handshake failed: bad stick greeting")
        ns = head[4:]
        self.sock.sendall(hmac.new(key, b"client" + nc + ns, hashlib.sha256).digest())
        proof = self._read(32)
        want = hmac.new(key, b"stick" + ns + nc, hashlib.sha256).digest()
        if not hmac.compare_digest(proof, want):
            raise LinkError("handshake failed: the stick's proof is wrong (wrong key?)")
        self.session = hmac.new(key, b"session" + nc + ns, hashlib.sha256).digest()

    def _read(self, n):
        buf = b""
        while len(buf) < n:
            try:
                chunk = self.sock.recv(n - len(buf))
            except socket.timeout:
                raise LinkError("timed out waiting for the stick")
            except OSError as e:
                raise LinkError("link error: %s" % e)
            if not chunk:
                raise LinkError("the stick closed the connection (wrong key, or a bad tag)")
            buf += chunk
        return buf

    def _tag(self, direction, counter, frame):
        return hmac.new(self.session, direction + struct.pack("<Q", counter) + frame,
                        hashlib.sha256).digest()[:TAG_LEN]

    def send(self, frame):
        tag = self._tag(b"A", self.tx, frame)
        self.tx += 1
        try:
            self.sock.sendall(frame + tag)
        except OSError as e:
            raise LinkError("link error: %s" % e)

    def recv_frame(self):
        frame = _read_header_frame(self._read)
        tag = self._read(TAG_LEN)
        if not hmac.compare_digest(tag, self._tag(b"S", self.rx, frame)):
            self.close()
            raise LinkError("bad tag on a frame from the stick; link closed")
        self.rx += 1
        return frame

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


class _FdTransport:
    """Shared read-with-timeout over a file descriptor."""
    rfd = -1
    timeout = TIMEOUT

    def _read(self, n):
        buf = b""
        while len(buf) < n:
            ready, _, _ = select.select([self.rfd], [], [], self.timeout)
            if not ready:
                raise LinkError("timed out waiting for the stick")
            try:
                chunk = os.read(self.rfd, n - len(buf))
            except OSError as e:
                raise LinkError("link error: %s" % e)
            if not chunk:
                raise LinkError("the link closed")
            buf += chunk
        return buf

    def recv_frame(self):
        return _read_header_frame(self._read)


class SerialTransport(_FdTransport):
    """USB setup channel: a CDC-ACM port opened raw, frames as they are."""

    def __init__(self, path, timeout=TIMEOUT):
        import termios
        import tty
        self.timeout = timeout
        try:
            self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        except OSError as e:
            raise LinkError("cannot open %s: %s" % (path, e))
        self.rfd = self.fd
        try:
            tty.setraw(self.fd)
            attrs = termios.tcgetattr(self.fd)
            attrs[2] |= termios.CLOCAL | termios.CREAD
            attrs[6][termios.VMIN] = 1
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
            termios.tcflush(self.fd, termios.TCIOFLUSH)
        except (termios.error, OSError) as e:
            os.close(self.fd)
            raise LinkError("cannot set up %s as a raw serial port: %s" % (path, e))

    def send(self, frame):
        try:
            view = memoryview(frame)
            while view:
                n = os.write(self.fd, view)
                view = view[n:]
        except OSError as e:
            raise LinkError("link error: %s" % e)

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass


class LoopbackTransport(_FdTransport):
    """Spawns the host binary and speaks plain frames on its stdin/stdout."""

    def __init__(self, binary, root, timeout=TIMEOUT):
        self.timeout = timeout
        cmd = [binary]
        if root:
            cmd += ["--root", root]
        try:
            self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE,
                                         stdout=subprocess.PIPE, bufsize=0)
        except OSError as e:
            raise LinkError("cannot start %s: %s" % (binary, e))
        self.rfd = self.proc.stdout.fileno()

    def send(self, frame):
        try:
            self.proc.stdin.write(frame)
            self.proc.stdin.flush()
        except OSError as e:
            raise LinkError("link error: %s" % e)

    def close(self):
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.proc.stdout.close()


# ------------------------------------------------------------------ client

class Client:
    def __init__(self, transport):
        self.t = transport
        self.seq = 0

    def request(self, op, body=b"", ok_statuses=(0,)):
        """Send one request; return (status, body). Raise ResultError for
        any status not in ok_statuses."""
        self.seq = self.seq % 0xFFFF + 1
        self.t.send(encode_frame(op, self.seq, body))
        while True:
            f = decode_frame(self.t.recv_frame())
            if f["op"] == OP_NOTIFY:
                continue  # unknown or unneeded notification kinds are ignored
            if f["seq"] != self.seq:
                continue  # stale answer to an earlier request
            if f["op"] != (op | 0x80):
                raise ProtocolError("unexpected response op 0x%02x" % f["op"])
            if f["status"] not in ok_statuses:
                raise ResultError(f["status"], f["body"])
            return f["status"], f["body"]

    def close(self):
        self.t.close()


# ---------------------------------------------------------------- commands

def norm_folder(folder):
    return (folder or "").strip("/")


def join(folder, name):
    return folder + "/" + name if folder else name


def list_folder(client, folder, restarts=3):
    """All entries of a folder. Restart from the top on BAD_CURSOR or when
    the generation changes between pages (at most `restarts` times)."""
    for _ in range(restarts + 1):
        entries, cursor, gen, ok = [], b"\x00" * 8, None, True
        while True:
            try:
                _, body = client.request(OP_LIST, list_request(folder, cursor))
            except ResultError as e:
                if e.status == R["BAD_CURSOR"]:
                    ok = False
                    break
                raise
            page = parse_list(body)
            if gen is not None and page["generation"] != gen:
                ok = False
                break
            gen = page["generation"]
            entries += page["entries"]
            cursor = page["cursor"]
            if cursor == b"\x00" * 8:
                break
        if ok:
            return entries, gen
    raise CliError("the folder kept changing while listing; try again")


def cmd_hello(client, args):
    _, body = client.request(OP_HELLO, hello_request())
    h = parse_hello(body)
    colour = COLOURS[h["colour"]] if h["colour"] < len(COLOURS) else "unknown(%d)" % h["colour"]
    print("Stick ID: %s" % h["id"])
    print("Colour: %s" % colour)
    print("Name: %s" % h["name"])
    print("Firmware: %s (protocol version %d)" % (h["fw"], h["version"]))
    print("Pairing window: %s" % ("open" if h["window"] else "closed"))
    try:
        _, body = client.request(OP_INFO)
    except ResultError as e:
        if e.status in (R["NOT_PAIRED"], R["PAIRING_CLOSED"]):
            print("More details need a paired link (%s)." % result_name(e.status))
            return 0
        raise
    i = parse_info(body)
    print("Bonds: %d" % i["bonds"])
    print("Disk: %s, card state: %s" % (DISK_KINDS.get(i["disk"], str(i["disk"])),
                                        CARD_STATES.get(i["card"], str(i["card"]))))
    print("Space: %d bytes free of %d" % (i["free"], i["total"]))
    print("Disk generation: %d" % i["generation"])
    if i["busy"]:
        print("Busy: another device is sending%s" %
              (" (%s)" % i["busy_platform"] if i["busy_platform"] else ""))
    print("Wi-Fi: %s" % WIFI_STATES.get(i["wifi"], str(i["wifi"])))
    return 0


def cmd_list(client, args):
    root = norm_folder(args.folder)
    pending = [root]
    total = 0
    while pending:
        folder = pending.pop(0)
        entries, _ = list_folder(client, folder)
        subs = []
        for e in entries:
            path = join(folder, e["name"])
            total += 1
            if e["folder"]:
                print("folder %10s  %s/" % ("-", path))
                subs.append(path)
            else:
                print("file   %10d  %s" % (e["size"], path))
        if args.recursive:
            pending = subs + pending
    print("%d entries" % total)
    return 0


def print_receipt(rc):
    print("Stored in folder: %s" % (rc["folder"] or "(root)"))
    print("Stored name: %s" % rc["name"])
    print("Original name: %s" % rc["original"])
    if rc["changed"]:
        print("Name changed: yes (%s)" % (reason_text(rc["reason"]) or "reason %d" % rc["reason"]))
    else:
        print("Name changed: no")
    print("Size: %d bytes" % rc["size"])
    print("CRC-32: %08x" % rc["crc"])


def check_receipt(rc, size, crc):
    ok = True
    if rc["size"] != size:
        print("MISMATCH: stick stored %d bytes, local file has %d" % (rc["size"], size))
        ok = False
    if rc["crc"] != crc:
        print("MISMATCH: stick CRC-32 %08x, local file %08x" % (rc["crc"], crc))
        ok = False
    if ok:
        print("Receipt matches the local file (size and CRC-32).")
    return ok


def cmd_send(client, args):
    try:
        with open(args.local, "rb") as f:
            data = f.read()
    except OSError as e:
        raise CliError("cannot read %s: %s" % (args.local, e))
    name = args.as_name or os.path.basename(args.local)
    if args.to is not None:
        folder = norm_folder(args.to)
    else:
        folder = "EMB/Embf" if name.lower().endswith(".jef") else ""
    path = join(folder, name)
    size = len(data)
    crc = zlib.crc32(data) & 0xFFFFFFFF
    _, body = client.request(OP_SEND_BEGIN, begin_request(path, size, crc, CONFLICT[args.on_conflict]),
                             )
    b = parse_begin(body)
    xfer = b["xfer"]
    chunk = max(1, min(b["max_chunk"], MAX_CHUNK))
    print("Sending %s (%d bytes) to %s" % (args.local, size, path))
    try:
        offset = min(b["resume"], size)
        offset = send_bytes(client, xfer, data, offset, chunk)
        for attempt in range(4):
            try:
                _, body = client.request(OP_SEND_COMMIT, bytes([xfer]))
                break
            except ResultError as e:
                if e.status == R["XFER_INCOMPLETE"] and len(e.body) >= 4 and attempt < 3:
                    have = struct.unpack("<I", e.body[:4])[0]
                    print("Stick is missing bytes after %d; sending the rest." % have)
                    send_bytes(client, xfer, data, min(have, size), chunk)
                    continue
                raise
    except CliError:
        try:
            client.request(OP_SEND_ABORT, bytes([xfer]), ok_statuses=tuple(RESULTS))
        except CliError:
            pass
        raise
    rc = parse_receipt(body)
    print_receipt(rc)
    return 0 if check_receipt(rc, size, crc) else 1


def send_bytes(client, xfer, data, offset, chunk):
    size = len(data)
    stalls = 0
    next_mark = 25
    while offset < size:
        part = data[offset:offset + chunk]
        _, body = client.request(OP_SEND_CHUNK, bytes([xfer]) + struct.pack("<I", offset) + part)
        have = Reader(body).u32()
        expected = offset + len(part)
        if have >= expected:
            offset = min(have, size)
            stalls = 0
        else:
            stalls = stalls + 1 if have <= offset else 0
            if stalls > 5:
                raise CliError("the stick is not accepting data at offset %d" % offset)
            offset = have
        if size >= 65536 and offset * 100 // size >= next_mark and offset < size:
            print("  %d%% sent" % (offset * 100 // size))
            next_mark += 25
    return offset


def cmd_delete(client, args):
    paths = [p.strip("/") for p in args.paths]
    rounds = [paths[i:i + 32] for i in range(0, len(paths), 32)]
    bad = 0
    free = None
    for n, group in enumerate(rounds, 1):
        if len(rounds) > 1:
            print("Deleting round %d of %d (%d paths)" % (n, len(rounds), len(group)))
        _, body = client.request(OP_DELETE, delete_request(group))
        res = parse_delete(body, len(group))
        free = res["free"]
        for p, code in zip(group, res["results"]):
            print("%s: %s" % (result_name(code), p))
            bad += code != 0
    print("Free space: %d bytes" % free)
    return 1 if bad else 0


def cmd_move(client, args):
    to = norm_folder(args.to)
    paths = [p.strip("/") for p in args.paths]
    bad = 0
    for i in range(0, len(paths), 32):
        group = paths[i:i + 32]
        _, body = client.request(OP_MOVE, move_request([(p, to) for p in group]))
        res = parse_move(body, len(group))
        for p, code in zip(group, res["results"]):
            note = " (a file with that name is already in the target)" if code == R["EXISTS"] else ""
            print("%s: %s -> %s%s" % (result_name(code), p, to or "(root)", note))
            bad += code != 0
    return 1 if bad else 0


def cmd_check(client, args):
    path = args.path.strip("/")
    _, body = client.request(OP_STAT, enc_str(path))
    s = parse_stat(body)
    if not s["exists"]:
        print("%s does not exist." % path)
        return 1
    print("%s exists, %d bytes (disk generation %d)." % (path, s["size"], s["generation"]))
    if args.size is not None and args.size != s["size"]:
        print("MISMATCH: expected %d bytes." % args.size)
        return 1
    return 0


def cmd_key_set(client, args):
    if not args.key_file:
        raise CliError("key-set needs --key-file")
    key = secrets.token_bytes(32)
    tmp = args.key_file + ".new"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(key)
        os.chmod(tmp, 0o600)
        client.request(OP_APP_KEY_SET, key)
        os.replace(tmp, args.key_file)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    print("Key set on the stick and saved to %s (mode 0600)." % args.key_file)
    return 0


COMMANDS = {"hello": cmd_hello, "key-set": cmd_key_set, "list": cmd_list,
            "send": cmd_send, "delete": cmd_delete, "move": cmd_move,
            "check": cmd_check}


# -------------------------------------------------------------------- main

def build_parser():
    p = argparse.ArgumentParser(
        prog="applink_cli",
        description="Test client for the HoopLoop Remote Stick app link (protocol version 2). "
                    "Wi-Fi frames carry an HMAC tag but are NOT encrypted: use it on a home network only. "
                    "Bluetooth is not included.")
    p.add_argument("--host", help="stick address for Wi-Fi, e.g. stick-ab12.local (port 7301)")
    p.add_argument("--key-file", help="32-byte app key file (Wi-Fi), or where key-set saves it")
    p.add_argument("--serial", help="USB setup serial port, e.g. /dev/cu.usbmodem1 or /dev/ttyACM0")
    p.add_argument("--loopback", metavar="PATH", help="host binary (build/host/applink_host) to talk to over stdin/stdout")
    p.add_argument("--root", help="folder the loopback host uses as the card root")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("hello", help="HELLO, then INFO when the link allows it")
    sub.add_parser("key-set", help="make a new app key, set it over USB, save it to --key-file")
    s = sub.add_parser("list", help="list a folder")
    s.add_argument("folder", nargs="?", default="")
    s.add_argument("-R", "--recursive", action="store_true")
    s = sub.add_parser("send", help="send a file")
    s.add_argument("local")
    s.add_argument("--to", help="target folder (default EMB/Embf for .jef, else root)")
    s.add_argument("--as", dest="as_name", help="name on the stick")
    s.add_argument("--on-conflict", choices=list(CONFLICT), default="fail")
    s = sub.add_parser("delete", help="delete files or folders")
    s.add_argument("paths", nargs="+")
    s = sub.add_parser("move", help="move files into a folder")
    s.add_argument("--to", required=True, help="target folder (\"\" = root)")
    s.add_argument("paths", nargs="+")
    s = sub.add_parser("check", help="STAT a path: exists, and size")
    s.add_argument("path")
    s.add_argument("--size", type=int)
    return p


def open_transport(args):
    if args.loopback:
        return LoopbackTransport(args.loopback, args.root)
    if args.cmd == "key-set":
        if not args.serial:
            raise CliError("key-set needs --serial (Wi-Fi refuses it with WRONG_LINK)")
        return SerialTransport(args.serial)
    if args.host:
        if not args.key_file:
            raise CliError("Wi-Fi needs --key-file")
        try:
            with open(args.key_file, "rb") as f:
                key = f.read()
        except OSError as e:
            raise CliError("cannot read key file: %s" % e)
        return WifiTransport(args.host, key)
    if args.serial:
        return SerialTransport(args.serial)
    raise CliError("choose a link: --host, --serial or --loopback")


def main(argv=None):
    args = build_parser().parse_args(argv)
    client = None
    try:
        client = Client(open_transport(args))
        return COMMANDS[args.cmd](client, args)
    except ResultError as e:
        print("Error: %s" % e, file=sys.stderr)
        return 1
    except CliError as e:
        print("Error: %s" % e, file=sys.stderr)
        return 1
    finally:
        if client:
            client.close()


if __name__ == "__main__":
    sys.exit(main())
