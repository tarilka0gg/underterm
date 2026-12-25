"""Random and hostile bytes for a real keeper, from both sides at once: what a program prints, and what clients send.

    python3 fuzz.py [SECONDS [SEED]]

A round is a session of a few seconds. A program prints pieces of everything terminals know, broken and mixed; clients that
are strangers send random bytes, messages that lie, and nothing at all, read or do not read, come and go. One client behaves:
its frames are checked against the list of what a frame may contain. At the end of the round the keeper must be the same
process, the good client and one that comes now must show the same, and the program must be answered."""

import os
import random
import select
import struct
import sys
import time
import traceback
import zlib
from base64 import b64encode

from client import FOCUS, HELLO, INPUT, PASTE, PICTURE, RESIZE, ROWS, SANITIZED, Bad, Client, Session, status

FINAL = "@ABCDEFGHIJKLMPSTXZ`abcdefghilmnpqrstux{|}~"
TEXTS = ("a", "word ", "x" * 90, "漢字", "e\u0301", "\u0301", "\U0001f468\u200d\U0001f469\u200d\U0001f467", "\u2764\ufe0f", "\U0001f1fa\U0001f1e6", "\U0010eeee",
         "\U0010eeee\u0305\u0305\u030d", "\u202eabc", "\u200b", "\ufeff", "\u0600\u0628", "\u1100\u1161\u11a8", "\r\n", "\n", "\r", "\t", "\b", "\a", "\v", "\x0e", "\x0f", "\x18", "\x1a")


class Printer:
    def __init__(self, rand):
        self.rand = rand

    def number(self):
        return self.rand.choice(("", "0", "1", "2", "3", "7", "24", "25", "80", "999", "65535", "65536", "4294967295", "99999999999999", "-1", str(self.rand.randrange(3000))))

    def csi(self):
        r = self.rand
        final = r.choice(FINAL)
        return "\033[" + r.choice(("", "", "", "?", ">", "=", "<", "!", "?")) + r.choice(";;;:").join(
            self.number() for _ in range(r.choice((0, 1, 1, 2, 2, 3, 5, 40)))) + r.choice(("", "", "", "", " ", "$", "'", "\"", "*")) + final

    def mode(self):
        return "\033[?%d%s" % (self.rand.choice((1, 3, 5, 6, 7, 9, 12, 25, 45, 47, 69, 1000, 1002, 1003, 1004, 1006, 1007, 1015, 1016, 1047, 1048, 1049, 2004, 2026, 2027, 2031, 2048)),
                               self.rand.choice("hhl"))

    def looks(self):
        r = self.rand
        return "\033[" + ";".join(r.choice((str(r.randrange(110)), "38;5;%d" % r.randrange(300), "48;2;%d;%d;%d" % tuple(r.randrange(300) for _ in range(3)),
                                            "4:%d" % r.randrange(8), "58:2::1:2:3", "38:2:1:2:3", "38;2", "0")) for _ in range(r.randrange(1, 6))) + "m"

    def osc(self):
        r = self.rand
        return "\033]" + r.choice((
            "0;title", "2;" + "t" * r.randrange(2000), "2;évil\1\2", "4;%s;?" % self.number(), "4;%s;#%06x" % (self.number(), r.randrange(1 << 24)), "4;1;rgb:1/22/333",
            "10;?", "11;?", "12;?", "10;red", "11;#fff", "12;rgba:1/2/3/4", "104", "104;%s" % self.number(), "110", "111", "112", "52;c;?", "52;c;", "52;c;aGVsbG8=", "52;c;%%%",
            "52;c;" + "QUJD" * r.randrange(3000), "8;;http://a/%d" % r.randrange(50), "8;id=1;http://b", "8;;", "8;;" + "u" * r.randrange(5000), "8;;\x02\x1f", "7;file:///x", "133;A", "133;C", "133;D;1",
            "9;4;1;50", "777;notify;a;b", "1337;File=name=x:AAAA", "9999;x", "", ";", "x")) + r.choice(("\033\\", "\a", "", "\x18", "\x9c"))

    def picture(self):
        r = self.rand
        keys = {"i": r.randrange(6), "p": r.randrange(4), "a": r.choice("tTpdqfacTTp"), "f": r.choice((24, 32, 100, 100, 8, 16)), "t": r.choice("dddddfts"), "s": r.randrange(40),
                "v": r.randrange(40), "m": r.choice((0, 0, 1)), "o": "z", "c": r.randrange(120), "r": r.randrange(60), "x": r.randrange(50), "y": r.randrange(50), "w": r.randrange(50),
                "h": r.randrange(50), "X": r.randrange(20), "Y": r.randrange(20), "z": r.randrange(-9, 9), "C": r.randrange(2), "U": r.randrange(2), "q": r.randrange(3), "I": r.randrange(5),
                "d": r.choice("aAiInNcCpPqQrRxXyYzZfF"), "S": r.randrange(9000), "O": r.randrange(9000), "P": r.randrange(3), "Q": r.randrange(3), "H": 1, "V": 2, "n": 7}
        some = {k: v for k, v in keys.items() if r.random() < 0.4}
        data = r.choice((b"", b"/etc/passwd", b"/dev/shm/x", bytes(r.randrange(256) for _ in range(r.randrange(200))), b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + struct.pack(">II", r.randrange(70000), r.randrange(40)) + b"\x08\x06\0\0\0" + b"x" * 60,
                         bytes(some.get("s", 1) * some.get("v", 1) * (4 if some.get("f") == 32 else 3))))
        if some.get("o"):
            data = zlib.compress(data)
        text = b64encode(data).decode()
        if r.random() < 0.1:
            text = text[: r.randrange(len(text) + 1)] + "!"
        return "\033_G" + ",".join("%s=%s" % kv for kv in some.items()) + r.choice((";", ";", "")) + text + r.choice(("\033\\", "\033\\", "\033\\", "", "\a"))

    def other(self):
        r = self.rand
        return r.choice(("\033c", "\0337", "\0338", "\033D", "\033M", "\033E", "\033H", "\033=", "\033>", "\033(0", "\033(B", "\033#8", "\033%G", "\033%@", "\033P+q544e\033\\", "\033P$qm\033\\",
                         "\033P" + "q" * r.randrange(3000), "\033^private\033\\", "\033X", "\033k title\033\\", "\033[200~", "\033]", "\033_", "\033", "\033[", "\x9b1m", "\xc2\x9b31m"))

    def some(self, count):
        r = self.rand
        parts = []
        for _ in range(count):
            what = r.randrange(20)
            text = (r.choice(TEXTS) if what < 7 else self.csi() if what < 11 else self.looks() if what < 13 else self.mode() if what < 15 else self.osc() if what < 17
                    else self.picture() if what < 18 else self.other())
            data = text.encode()
            if r.random() < 0.05:
                at = r.randrange(len(data) + 1)
                data = data[:at] + bytes(r.randrange(256) for _ in range(r.randrange(1, 9))) + data[at + r.randrange(3):]
            parts.append(data)
        return b"".join(parts)


def stranger(rand, client):
    """Something that no good client sends."""
    way = rand.randrange(9)
    if way == 0:
        return os.urandom(rand.randrange(1, 3000))
    if way == 1:
        return struct.pack("<IB", rand.choice((0, 1, 2, 5, 100, 1 << 20, (1 << 20) + 1, 1 << 31, 0xFFFFFFFF)), rand.randrange(256)) + os.urandom(rand.randrange(200))
    if way == 2:
        payload = rand.choice((b"{}", b"[]", b'{"v":1}', b'{"v":1,"cid":"' + b"0" * 32 + b'","cols":1e9,"rows":-5}', b'{"v":1,"name":"\\ud800","cid":3}', b"{" * 500, b'{"a":' * 300, b"\xff" * 9))
        return struct.pack("<IB", len(payload) + 1, HELLO) + payload
    out = b""
    for _ in range(rand.randrange(1, 60)):
        kind = rand.choice((INPUT, PASTE, RESIZE, ROWS, PICTURE, FOCUS, 5, 7, 10, 10, rand.randrange(256)))
        size = {INPUT: 4 + rand.randrange(50), PASTE: 4 + rand.randrange(500), RESIZE: 8, ROWS: 12, PICTURE: 4, FOCUS: 1, 5: 4, 7: 4, 10: 5 + rand.randrange(20)}.get(kind, rand.randrange(40))
        payload = bytearray(os.urandom(size))
        if kind in (INPUT, PASTE) and rand.random() < 0.9:
            client.serial += 1
            payload[:4] = struct.pack("<I", client.serial)
        elif kind == ROWS and rand.random() < 0.9:
            payload[:] = struct.pack("<3I", client.epoch, (client.top - rand.randrange(3000)) & 0xFFFFFFFF, rand.randrange(3000))
        elif kind == 5 and rand.random() < 0.95:
            payload[:] = struct.pack("<I", client.number)
        elif kind == FOCUS:
            payload[0] = rand.randrange(2)
        elif kind == PICTURE:
            payload[:] = struct.pack("<I", rand.randrange(50))
        elif kind == 10 and rand.random() < 0.9:
            payload[5:] = rand.choice((b"a", b"word", "漢字".encode(), b"x" * 50))
        out += struct.pack("<IB", size + 1, kind) + payload
    return out


class Shut(Exception):
    pass


def push(client, data):
    """What the socket takes at once; True when it is still open."""
    client.sock.setblocking(False)
    try:
        client.sock.send(data)
    except BlockingIOError:
        pass
    except OSError:
        return False
    finally:
        client.sock.setblocking(True)
    return True


def play(seed, seconds):
    rand = random.Random(seed)
    printer = Printer(rand)
    cols, rows = rand.choice((20, 37, 80, 211)), rand.choice((4, 11, 24, 50))
    options = [["--clipboard"], []][rand.randrange(2)] + ["--history", str(rand.choice((1, 50, 1000, 100000))), "--history-bytes", str(rand.choice((10000, 1000000, 33554432))),
                                                         "--picture-bytes", str(rand.choice((1000, 100000, 67108864))),
                                                         "--cut", str(rand.choice((0, 0, 0, 300, 5000)))]
    with Session(None, *options, size="%dx%d" % (cols, rows)) as s:
        keeper = s.keeper()
        good = s.client(cols, rows, push=rand.choice((0, 0, 50)))
        others, deaf = [], 0  # deaf: so long the program reads nothing
        good.sock.settimeout(10)
        given = []  # what the good client sent and no frame said that the program got: a good one keeps to 1 MiB
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            s.program.sock.setblocking(False)
            try:
                s.program.sock.send(printer.some(rand.choice((1, 5, 50, 400))))
            except BlockingIOError:
                pass
            if rand.random() < 0.02:
                deaf = rand.randrange(200)
            try:
                deaf -= 1
                if deaf < 0:
                    s.program.sock.recv(1 << 20)
            except BlockingIOError:
                pass
            finally:
                s.program.sock.setblocking(True)
            if rand.random() < 0.05:
                good.resize(rand.choice((0, 1, 20, 21, 80, 300, 1000)), rand.choice((0, 1, 4, 24, 100, 500)))
            if rand.random() < 0.1:
                good.type(rand.choice(("x", "\r", "\3", "")) or "y")
            if rand.random() < 0.02:
                text = "p\033[201~q\n" * rand.randrange(rand.choice((200, 80000)))
                given = [(serial, size) for serial, size in given if serial > good.written]
                if sum(size for _, size in given) + len(text) < 1 << 20:
                    given.append((good.paste(text), len(text)))
            if len(others) < 6 and rand.random() < 0.3:
                c = Client(s.view if rand.random() < 0.3 else s.path, cols, rows, hello=rand.random() < 0.8, ack=rand.random() < 0.5)
                c.reads = rand.random() < 0.7
                others.append(c)
            for c in list(others):
                alive = push(c, stranger(rand, c)) if rand.random() < 0.3 else True
                if alive and c.reads:
                    try:
                        c.step(0)
                    except (BrokenPipeError, ConnectionResetError):
                        alive = False
                if not alive or c.closed or rand.random() < 0.03:
                    c.sock.close()
                    others.remove(c)
            good.step(0.002)
            if good.closed:
                raise AssertionError("the good client was thrown out: %s" % good.error)
        for c in others:
            c.sock.close()
        # all is quiet: what is left of a sequence ends, and the program is the test's again. (It may have a lot to tell
        # from the time when nobody listened)
        last = b"\x18\033\\\033[?2026l"
        while last:
            hears, takes, _ = select.select([s.program.sock], [s.program.sock], [], 20)
            if not hears and not takes:
                raise AssertionError("the program stands still")
            if hears:
                s.program.sock.recv(1 << 20)
            if takes:
                last = last[s.program.sock.send(last) :]
        s.program.sock.settimeout(20)
        while time.monotonic() < end + 60:
            s.program.heard = b""
            s.program.print(b"\033[5n")
            try:
                s.program.hears(b"\033[0n", 2)
                break
            except AssertionError:
                good.step(0)
        else:
            raise AssertionError("the program is not answered any more")
        good.quiet(0.5, 60)
        if s.keeper() != keeper:
            raise AssertionError("the keeper died")
        good.send(FOCUS, b"\1")
        late = s.client(0, 0, viewer=True)
        late.until(lambda c: c.number, 20)
        good.quiet(0.5, 60)
        late.quiet(0.2, 60)
        for name, a, b in zip(("rows", "x", "y", "modes", "keypad", "keyboard", "shape", "colours"), good.screen.seen(), late.screen.seen()):
            if a != b:
                raise AssertionError("the good client's %s: %r, but now %r" % (name, a, b))
        for first in range(max(0, good.top - 100), good.top, 7):
            good.rows(first, 7)
        good.find("a")
        return len(good.frames), good.bytes, status(keeper, "RssAnon")


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 60
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(1 << 30)
    end = time.monotonic() + seconds
    rounds = frames = size = most = 0
    while time.monotonic() < end:
        try:
            n, b, m = play(seed, min(8, max(2, end - time.monotonic())))
        except (AssertionError, Bad, OSError, ValueError, KeyError):
            print("seed %d: %s" % (seed, traceback.format_exc()[-6000:]))
            return 1
        rounds, frames, size, most = rounds + 1, frames + n, size + b, max(most, m)
        seed += 1
    print("%d rounds, %d frames (%d bytes) of the good clients, at most %d MiB; next seed %d" % (rounds, frames, size, most >> 20, seed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
