#!/usr/bin/env python3
import contextlib
import hashlib
import hmac
import io
import os
import socket
import struct
import sys
import tempfile
import threading
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import applink_cli as A  # noqa: E402

KEY = bytes(range(32))


def s(x):
    b = x.encode()
    return bytes([len(b)]) + b


class FrameTests(unittest.TestCase):
    def test_roundtrip(self):
        f = A.encode_frame(0x10, 7, b"abc")
        self.assertEqual(f[:8], bytes([2, 0x10, 7, 0, 0, 0, 3, 0]))
        d = A.decode_frame(f)
        self.assertEqual((d["ver"], d["op"], d["seq"], d["status"], d["body"]),
                         (2, 0x10, 7, 0, b"abc"))
        r = A.decode_frame(A.encode_frame(0x90, 0x1234, b"", status=31))
        self.assertEqual((r["seq"], r["status"]), (0x1234, 31))

    def test_bad_length(self):
        with self.assertRaises(A.ProtocolError):
            A.decode_frame(A.encode_frame(1, 1, b"ab")[:-1])
        with self.assertRaises(A.ProtocolError):
            A.decode_frame(b"\x02")

    def test_hello_request(self):
        self.assertEqual(A.hello_request(), bytes([2, 2, 0, 0, 0, 0, 3]) + b"cli")

    def test_parse_hello(self):
        body = bytes([2]) + struct.pack("<I", 1) + s("1.2") + s("AB23") + bytes([5]) + s("Kitchen") + bytes([1])
        h = A.parse_hello(body)
        self.assertEqual((h["version"], h["fw"], h["id"], h["colour"], h["name"], h["window"]),
                         (2, "1.2", "AB23", 5, "Kitchen", 1))
        with self.assertRaises(A.ProtocolError):
            A.parse_hello(body[:-3])

    def test_parse_info(self):
        body = (bytes([1, 1]) + struct.pack("<QQIB", 1000, 400, 9, 2) + bytes([0]) + s("") + bytes([2]))
        i = A.parse_info(body)
        self.assertEqual((i["disk"], i["total"], i["free"], i["generation"], i["bonds"], i["wifi"]),
                         (1, 1000, 400, 9, 2, 2))

    def test_list(self):
        body = (struct.pack("<II", 5, 2) + b"\x01" * 8 + bytes([2])
                + s("a.jef") + struct.pack("<IB", 123, 0) + s("EMB") + struct.pack("<IB", 0, 1))
        p = A.parse_list(body)
        self.assertEqual(p["generation"], 5)
        self.assertEqual(p["total"], 2)
        self.assertEqual(p["cursor"], b"\x01" * 8)
        self.assertEqual(p["entries"], [{"name": "a.jef", "size": 123, "folder": False},
                                        {"name": "EMB", "size": 0, "folder": True}])
        self.assertEqual(A.list_request("EMB", b"\0" * 8), s("EMB") + b"\0" * 8 + b"\0")

    def test_stat(self):
        p = A.parse_stat(bytes([1]) + struct.pack("<II", 77, 3))
        self.assertEqual(p, {"exists": True, "size": 77, "generation": 3})

    def test_delete_move(self):
        self.assertEqual(A.delete_request(["a", "bc"]), bytes([2]) + s("a") + s("bc"))
        d = A.parse_delete(struct.pack("<IQ", 4, 99) + bytes([0, 31]), 2)
        self.assertEqual((d["generation"], d["free"], d["results"]), (4, 99, [0, 31]))
        self.assertEqual(A.move_request([("a", "")]), bytes([1]) + s("a") + s(""))
        m = A.parse_move(struct.pack("<I", 8) + bytes([32]), 1)
        self.assertEqual((m["generation"], m["results"]), (8, [32]))

    def test_begin(self):
        self.assertEqual(A.begin_request("x.jef", 10, 0xDEADBEEF, 2),
                         s("x.jef") + struct.pack("<IIB", 10, 0xDEADBEEF, 2))
        b = A.parse_begin(bytes([3]) + struct.pack("<HHI", 1019, 8192, 0))
        self.assertEqual(b, {"xfer": 3, "max_chunk": 1019, "window": 8192, "resume": 0})

    def test_receipt(self):
        body = s("EMB/Embf") + s("a (2).jef") + s("a.jef") + bytes([1, 1]) + struct.pack("<II", 5, 6)
        rc = A.parse_receipt(body)
        self.assertEqual((rc["folder"], rc["name"], rc["original"], rc["changed"], rc["reason"], rc["size"], rc["crc"]),
                         ("EMB/Embf", "a (2).jef", "a.jef", True, 1, 5, 6))
        self.assertIn("existed", A.reason_text(1))
        self.assertIn("FAT", A.reason_text(2))
        self.assertIn("shortened", A.reason_text(4))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertTrue(A.check_receipt(rc, 5, 6))
            self.assertFalse(A.check_receipt(rc, 5, 7))
            self.assertFalse(A.check_receipt(rc, 6, 6))

    def test_result_names(self):
        self.assertEqual(A.result_name(10), "BUSY_MACHINE")
        self.assertEqual(A.result_name(7), "WRONG_LINK")
        self.assertEqual(A.result_name(200), "UNKNOWN(200)")
        e = A.ResultError(3, bytes([1]))
        self.assertIn("version 1", str(e))


class FakeStick(threading.Thread):
    """Wi-Fi stick written from protocol.md 3.2. Answers HELLO only."""

    def __init__(self, key=KEY, corrupt_reply=False):
        super().__init__(daemon=True)
        self.key = key
        self.corrupt_reply = corrupt_reply
        self.srv = socket.socket()
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.closed_on_bad_tag = False
        self.frames = []

    def rd(self, c, n):
        buf = b""
        while len(buf) < n:
            ch = c.recv(n - len(buf))
            if not ch:
                raise EOFError
            buf += ch
        return buf

    def tag(self, S, d, ctr, frame):
        return hmac.new(S, d + struct.pack("<Q", ctr) + frame, hashlib.sha256).digest()[:16]

    def run(self):
        c, _ = self.srv.accept()
        c.settimeout(5)
        try:
            hello = self.rd(c, 20)
            assert hello[:4] == b"HLW1"
            nc = hello[4:]
            ns = bytes(range(100, 116))
            c.sendall(b"HLW1" + ns)
            proof = self.rd(c, 32)
            if not hmac.compare_digest(proof, hmac.new(self.key, b"client" + nc + ns, hashlib.sha256).digest()):
                c.close()
                return
            c.sendall(hmac.new(self.key, b"stick" + ns + nc, hashlib.sha256).digest())
            S = hmac.new(self.key, b"session" + nc + ns, hashlib.sha256).digest()
            rx = tx = 0
            while True:
                head = self.rd(c, 8)
                ln = struct.unpack_from("<H", head, 6)[0]
                frame = head + self.rd(c, ln)
                tag = self.rd(c, 16)
                if not hmac.compare_digest(tag, self.tag(S, b"A", rx, frame)):
                    self.closed_on_bad_tag = True
                    c.close()
                    return
                rx += 1
                self.frames.append(frame)
                req = A.decode_frame(frame)
                body = (bytes([2]) + struct.pack("<I", 1) + s("fw") + s("WXYZ") + bytes([3]) + s("Stick") + bytes([0]))
                notif = A.encode_frame(0x7F, 0, bytes([9, 1, 2]))
                c.sendall(notif + self.tag(S, b"S", tx, notif))
                tx += 1
                resp = A.encode_frame(req["op"] | 0x80, req["seq"], body)
                t = self.tag(S, b"S", tx, resp)
                if self.corrupt_reply:
                    t = bytes(16)
                tx += 1
                c.sendall(resp + t)
        except (EOFError, OSError):
            pass
        finally:
            c.close()
            self.srv.close()


class WifiTests(unittest.TestCase):
    def test_handshake_and_frames(self):
        st = FakeStick()
        st.start()
        t = A.WifiTransport("127.0.0.1", KEY, port=st.port, timeout=5)
        c = A.Client(t)
        _, body = c.request(A.OP_HELLO, A.hello_request())  # skips the notification
        self.assertEqual(A.parse_hello(body)["id"], "WXYZ")
        _, body = c.request(A.OP_HELLO, A.hello_request())  # counters advance
        self.assertEqual(A.parse_hello(body)["colour"], 3)
        c.close()
        self.assertEqual(len(st.frames), 2)

    def test_wrong_key(self):
        st = FakeStick(key=bytes(32))
        st.start()
        with self.assertRaises(A.LinkError):
            A.WifiTransport("127.0.0.1", KEY, port=st.port, timeout=5)

    def test_bad_tag_from_client_closes_link(self):
        st = FakeStick()
        st.start()
        t = A.WifiTransport("127.0.0.1", KEY, port=st.port, timeout=5)
        t.tx += 5  # wrong counter -> wrong tag
        c = A.Client(t)
        with self.assertRaises(A.LinkError):
            c.request(A.OP_HELLO, A.hello_request())
        st.join(3)
        self.assertTrue(st.closed_on_bad_tag)
        t.close()

    def test_bad_tag_from_stick_closes_link(self):
        st = FakeStick(corrupt_reply=True)
        st.start()
        t = A.WifiTransport("127.0.0.1", KEY, port=st.port, timeout=5)
        c = A.Client(t)
        with self.assertRaises(A.LinkError) as cm:
            c.request(A.OP_HELLO, A.hello_request())
        self.assertIn("bad tag", str(cm.exception))
        c.close()


class ListRestartTests(unittest.TestCase):
    class Scripted:
        def __init__(self, replies):
            self.replies = list(replies)
            self.sent = []

        def send(self, frame):
            self.sent.append(A.decode_frame(frame))

        def recv_frame(self):
            status, body = self.replies.pop(0)
            req = self.sent[-1]
            return A.encode_frame(req["op"] | 0x80, req["seq"], body, status=status)

        def close(self):
            pass

    @staticmethod
    def page(gen, names, cursor):
        body = struct.pack("<II", gen, 2) + cursor + bytes([len(names)])
        for n in names:
            body += s(n) + struct.pack("<IB", 1, 0)
        return (0, body)

    def test_restart_on_generation_change_and_bad_cursor(self):
        z = b"\0" * 8
        c1 = b"\1" * 8
        t = self.Scripted([
            self.page(1, ["a"], c1), self.page(2, ["b"], z),      # generation changed: restart
            self.page(3, ["a"], c1), (33, b""),                   # BAD_CURSOR: restart
            self.page(4, ["a"], c1), self.page(4, ["b"], z),
        ])
        entries, gen = A.list_folder(A.Client(t), "")
        self.assertEqual([e["name"] for e in entries], ["a", "b"])
        self.assertEqual(gen, 4)

    def test_gives_up(self):
        t = self.Scripted([(33, b"")] * 4)
        with self.assertRaises(A.CliError):
            A.list_folder(A.Client(t), "")


class SendFlowTests(unittest.TestCase):
    def test_chunk_resend_from_contiguous(self):
        sent = []

        class T:
            def __init__(self):
                self.last = None
                self.first = True

            def send(self, frame):
                self.last = A.decode_frame(frame)
                sent.append(self.last)

            def recv_frame(self):
                req = self.last
                off = struct.unpack_from("<I", req["body"], 1)[0]
                n = len(req["body"]) - 5
                have = off + n
                if self.first:  # pretend the stick lost this chunk
                    self.first = False
                    have = off
                return A.encode_frame(req["op"] | 0x80, req["seq"], struct.pack("<I", have))

            def close(self):
                pass

        data = bytes(range(256)) * 12
        end = A.send_bytes(A.Client(T()), 1, data, 0, 1000)
        self.assertEqual(end, len(data))
        self.assertEqual(len(sent), 5)  # 1000 (lost), 1000, 1000, 1000, 72


def host_binary():
    p = os.environ.get("APPLINK_HOST")
    return p if p and os.path.exists(p) else None


@unittest.skipUnless(host_binary(), "APPLINK_HOST does not point at a binary")
class LoopbackTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name
        self.src = os.path.join(self.root + ".src")
        os.makedirs(self.src, exist_ok=True)

    def tearDown(self):
        self.tmp.cleanup()
        import shutil
        shutil.rmtree(self.src, ignore_errors=True)

    def run_cli(self, *argv):
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = A.main(["--loopback", host_binary(), "--root", self.root] + list(argv))
        return code, out.getvalue(), err.getvalue()

    def test_scenario(self):
        code, out, _ = self.run_cli("hello")
        self.assertEqual(code, 0, out)
        self.assertIn("Stick ID:", out)

        code, out, _ = self.run_cli("list")
        self.assertEqual(code, 0)

        local = os.path.join(self.src, "test.dat")
        with open(local, "wb") as f:
            f.write(os.urandom(50 * 1024))

        code, out, err = self.run_cli("send", local, "--to", "")
        self.assertEqual(code, 0, out + err)
        self.assertIn("Receipt matches", out)
        self.assertIn("Name changed: no", out)

        code, out, _ = self.run_cli("list")
        self.assertIn("test.dat", out)
        self.assertIn(str(50 * 1024), out)

        code, out, _ = self.run_cli("check", "test.dat", "--size", str(50 * 1024))
        self.assertEqual(code, 0, out)

        code, out, err = self.run_cli("send", local, "--to", "")
        self.assertEqual(code, 1)
        self.assertIn("EXISTS", err)

        code, out, err = self.run_cli("send", local, "--to", "", "--on-conflict", "number")
        self.assertEqual(code, 0, out + err)
        self.assertIn("test (2).dat", out)
        self.assertIn("name existed", out)

        code, out, err = self.run_cli("move", "--to", "EMB/Embf", "test.dat")
        self.assertEqual(code, 0, out + err)
        code, out, _ = self.run_cli("list", "-R")
        self.assertIn("EMB/Embf/test.dat", out)

        code, out, _ = self.run_cli("delete", "EMB/Embf/test.dat", "nothing-here.dat")
        self.assertEqual(code, 1)
        self.assertIn("OK: EMB/Embf/test.dat", out)
        self.assertIn("NOT_FOUND: nothing-here.dat", out)


if __name__ == "__main__":
    unittest.main()
