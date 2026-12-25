"""A client of a keeper, for the tests: speaks the messages of notes/design.md (section 3) and puts the frames onto a
small screen of its own. What a frame may contain is a closed list (section 4): anything else is an error here."""

import json
import os
import re
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unicodedata

HELLO, INPUT, PASTE, RESIZE, ACK, ROWS, PING, FOCUS, PICTURE, FIND = range(1, 11)
WELCOME, FRAME, KROWS, PONG, EVENT, KPICTURE, END, FOUND = range(0x81, 0x89)
ERROR = 0x8F

HERE = os.path.dirname(os.path.abspath(__file__))
KEEPER = os.environ.get("UT_KEEPER", os.path.join(HERE, "..", "ut-keeper"))
SANITIZED = KEEPER.endswith("-san")  # slower, and larger
PLACEHOLDER = "\U0010eeee"


class Bad(Exception):
    """The keeper sent something it may not send."""


def width(char):
    if unicodedata.combining(char) or unicodedata.category(char) in ("Mn", "Me", "Cf"):
        return 0
    return 2 if unicodedata.east_asian_width(char) in "WF" else 1


TOKEN = re.compile(
    r"\x1b\[(?P<csi>[?=]?[0-9;:]*)(?P<space> ?)(?P<final>[A-Za-z])|\x1b\](?P<osc>[^\x07\x1b]*)\x1b\\|\x1b(?P<esc>[=>])"
    r"|(?P<lf>\n)|(?P<text>[^\x00-\x1f\x7f-\x9f]+)"
)
SGR = re.compile(r"0(;([1-57-9]|4:[2-5]|3[0-7]|9[0-7]|4[0-7]|10[0-7]|[345]8;5;\d{1,3}|[345]8;2;\d{1,3};\d{1,3};\d{1,3}))*")
MODES = {1, 9, 1000, 1002, 1003, 1006, 1004, 25, 1049, 2004}


class Screen:
    """What a terminal shows that is given the frames."""

    def __init__(self):
        self.cols = self.rows = 0
        self.scrollback = []
        self.reset(0, 0)

    def reset(self, cols, rows):
        self.cols, self.rows = cols, rows
        self.cells = [self.blank("") for _ in range(rows)]
        self.x = self.y = 0
        self.wait = False  # the last column was written: the next character wraps
        self.modes = {7, 25}
        self.keypad = self.keyboard = self.shape = 0
        self.looks = self.link = ""
        self.colours = {}
        self.region = None

    def blank(self, looks):
        return [(" ", looks, "")] * self.cols

    def text(self):
        return ["".join(cell[0] for cell in row).rstrip() for row in self.cells]

    def up(self, top, bottom, count):
        for _ in range(abs(count)):
            if count > 0:
                gone = self.cells.pop(top)
                self.cells.insert(bottom, self.blank(""))
                if top == 0 and bottom == self.rows - 1:
                    self.scrollback.append("".join(cell[0] for cell in gone).rstrip())
            else:
                self.cells.pop(bottom)
                self.cells.insert(top, self.blank(""))

    def put(self, char):
        w = width(char)
        if w == 0:
            x = self.x if self.wait else self.x - 1
            while x > 0 and self.cells[self.y][x][0] == "":
                x -= 1
            if x < 0:
                raise Bad("a mark with nothing before it")
            old = self.cells[self.y][x]
            self.cells[self.y][x] = (old[0] + char, old[1], old[2])
            return
        if self.wait or self.x + w > self.cols:
            if self.y == self.rows - 1:
                raise Bad("text goes on below the last row")
            self.x, self.y, self.wait = 0, self.y + 1, False
        self.cells[self.y][self.x] = (char, self.looks, self.link)
        if w == 2 and self.x + 1 < self.cols:
            self.cells[self.y][self.x + 1] = ("", self.looks, self.link)
        self.x += w
        if self.x >= self.cols:
            self.x, self.wait = self.cols - 1, True

    def apply(self, data):
        text = data.decode("utf-8")  # an error when it is none
        at = 0
        while at < len(text):
            token = TOKEN.match(text, at)
            if not token:
                raise Bad("not on the list: %r" % text[at : at + 40])
            at = token.end()
            if token["text"]:
                for char in token["text"]:
                    self.put(char)
            elif token["lf"]:
                if self.y != self.rows - 1 or self.region:
                    raise Bad("LF that is not in the last row")
                self.up(0, self.rows - 1, 1)
                self.wait = False
            elif token["final"]:
                self.csi(token["csi"], token["space"], token["final"])
            elif token["osc"] is not None:
                self.osc(token["osc"])
            else:
                self.keypad = token["esc"] == "="
        if self.looks or self.link:
            raise Bad("the frame leaves looks %r and link %r behind" % (self.looks, self.link))
        if self.region:
            raise Bad("the frame leaves a scroll region behind")

    def csi(self, args, space, final):
        if final == "m" and not space:
            if not SGR.fullmatch(args):
                raise Bad("looks: %r" % args)
            self.looks = args[2:]
            return
        if args[:1] == "?" and final in "hl":
            number = int(args[1:])
            if number not in MODES:
                raise Bad("mode %d" % number)
            (self.modes.add if final == "h" else self.modes.discard)(number)
            if number == 1049:
                self.cells = [self.blank("") for _ in range(self.rows)]
            return
        if args[:1] == "=" and final == "u" and args.endswith(";1"):
            self.keyboard = int(args[1:-2])
            return
        if space and final == "q":
            self.shape = int(args)
            return
        numbers = [int(arg) if arg else 0 for arg in args.split(";")] if re.fullmatch(r"[0-9;]*", args) else None
        if space or numbers is None or final not in "HXKrST":
            raise Bad("not on the list: CSI %s%s%s" % (args, space, final))
        self.wait = False
        if final == "H":
            y, x = numbers
            if not (1 <= y <= self.rows and 1 <= x <= self.cols):
                raise Bad("the cursor outside: %d;%d of %dx%d" % (y, x, self.cols, self.rows))
            self.y, self.x = y - 1, x - 1
        elif final in "XK":
            count = numbers[0] if final == "X" else self.cols - self.x
            if final == "K" and args or count < 1 or self.x + count > self.cols:
                raise Bad("CSI %s%s in column %d" % (args, final, self.x + 1))
            ground = "" if not self.looks else ";".join(
                re.findall(r"(?:^|;)(4[0-7]|10[0-7]|48;5;\d+|48;2;\d+;\d+;\d+)(?=;|$)", self.looks))
            for x in range(self.x, self.x + count):
                self.cells[self.y][x] = (" ", ground, "")
        elif final == "r":
            self.region = None if not args else (numbers[0] - 1, numbers[1] - 1)
            if self.region and not 0 <= self.region[0] < self.region[1] < self.rows:
                raise Bad("a scroll region %r" % args)
            self.x = self.y = 0
        else:
            top, bottom = self.region or (0, self.rows - 1)
            self.up(top, bottom, numbers[0] if final == "S" else -numbers[0])

    def osc(self, text):
        number, _, rest = text.partition(";")
        if number == "8" and rest.startswith(";"):
            self.link = rest[1:]
        elif number in ("10", "11", "12") and re.fullmatch(r"#[0-9a-f]{6}", rest):
            self.colours[int(number) + 100] = rest
        elif number == "4" and re.fullmatch(r"\d{1,3};#[0-9a-f]{6}", rest):
            index, _, colour = rest.partition(";")
            self.colours[int(index)] = colour
        elif number == "104" and not rest:
            self.colours = {key: colour for key, colour in self.colours.items() if key > 100}
        elif number in ("110", "111", "112") and not rest:
            self.colours.pop(int(number), None)
        else:
            raise Bad("OSC %r" % text)


class Client:
    """One connection. Messages are read by step(), which the waiting functions call."""

    def __init__(self, path, cols=120, rows=40, hello=True, ack=True, **more):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)
        self.begin(cols, rows, hello, ack, **more)

    def begin(self, cols, rows, hello, ack, **more):
        self.ack = ack
        self.buffer = bytearray()
        self.screen = Screen()
        self.cid = more.pop("cid", None) or os.urandom(16).hex()
        self.serial = 0
        self.number = self.written = self.settled = self.epoch = self.top = self.flags = 0
        self.welcome = self.end = self.error = None
        self.closed = False
        self.title = self.clip = self.people = None
        self.bells = 0
        self.answers = []  # everything that is neither a frame nor an event
        self.frames = []  # (time, number, length) of each
        self.bytes = 0
        if hello:
            says = {"v": 1, "cid": self.cid, "cols": cols, "rows": rows, "cw": 9, "ch": 18, "write": True, "push": 0}
            says.update(more)
            self.send(HELLO, json.dumps(says).encode())

    def send(self, kind, payload=b""):
        self.raw(struct.pack("<IB", len(payload) + 1, kind) + payload)

    def raw(self, data):
        self.sock.sendall(data)

    def type(self, data, kind=INPUT):
        self.serial += 1
        self.send(kind, struct.pack("<I", self.serial) + (data.encode() if isinstance(data, str) else data))
        return self.serial

    def paste(self, data):
        return self.type(data, PASTE)

    def resize(self, cols, rows, cw=9, ch=18):
        self.send(RESIZE, struct.pack("<4H", cols, rows, cw, ch))

    def step(self, timeout=0.0):
        """Reads what is there, waiting so long for something to come. True when anything came."""
        if self.closed or not select.select([self.sock], [], [], timeout)[0]:
            return False
        try:
            data = self.sock.recv(1 << 20)
        except ConnectionResetError:
            data = b""
        if not data:
            self.closed = True
            return False
        self.bytes += len(data)
        self.buffer += data
        while len(self.buffer) >= 4:
            length = struct.unpack_from("<I", self.buffer)[0]
            if not 1 <= length <= 16 << 20:
                raise Bad("a message of %d bytes" % length)
            if len(self.buffer) < 4 + length:
                break
            kind, payload = self.buffer[4], bytes(self.buffer[5 : 4 + length])
            del self.buffer[: 4 + length]
            self.message(kind, payload)
        return True

    def message(self, kind, payload):
        if kind == FRAME:
            self.frame(payload)
        elif kind == WELCOME:
            self.welcome = json.loads(payload)
            self.serial = max(self.serial, self.welcome["got"])
        elif kind == EVENT:
            event = json.loads(payload)
            self.title = event.get("title", self.title)
            self.clip = event.get("clip", self.clip)
            self.people = event.get("clients", self.people)
            self.bells += event.get("bell", 0)
        elif kind == END:
            self.end = json.loads(payload)
        elif kind == ERROR:
            self.error = json.loads(payload)
        elif kind in (KROWS, PONG, KPICTURE, FOUND):
            self.answers.append((kind, payload))
        else:
            raise Bad("a message of kind %#x" % kind)

    def frame(self, payload):
        number, base, written, settled, epoch, top, cols, rows, flags = struct.unpack_from("<6I2HB", payload)
        if number != self.number + 1 or base not in (0, self.number) or payload[29:32] != b"\0\0\0":
            raise Bad("frame %d (base %d) after %d" % (number, base, self.number))
        if base and (cols, rows) != (self.screen.cols, self.screen.rows):
            raise Bad("another size without a reset")
        if written < self.written or settled < self.settled or settled > written:
            raise Bad("serials go back: %d %d after %d %d" % (written, settled, self.written, self.settled))
        if not base:
            self.screen.reset(cols, rows)
        self.number, self.written, self.settled = number, written, settled
        self.epoch, self.top, self.flags = epoch, top, flags
        self.screen.apply(payload[32:])
        self.frames.append((time.monotonic(), number, len(payload)))
        if self.ack:
            self.send(ACK, struct.pack("<I", number))

    def until(self, condition, timeout=5.0, what=None):
        """Reads until the condition (of this client) is true. An error when it does not become so in time."""
        end = time.monotonic() + timeout
        while not condition(self):
            left = end - time.monotonic()
            if left <= 0 or (self.closed and not condition(self)):
                raise AssertionError("%s: %s\n%s" % (what or "waited in vain", "connection closed %s" % (self.error or "")
                                                     if self.closed else "%.0f s passed" % timeout,
                                                     "\n".join(self.screen.text())))
            self.step(min(left, 0.5))
        return self

    def shows(self, text, timeout=5.0):
        return self.until(lambda c: any(text in row for row in c.screen.text()), timeout, "%r is not on the screen" % text)

    def quiet(self, seconds=0.2, timeout=20.0):
        """Reads until nothing has come for so long."""
        end = time.monotonic() + timeout
        while self.step(seconds):
            if time.monotonic() > end:
                raise AssertionError("it never becomes quiet")
        return self

    def ask(self, kind, payload, answer, timeout=5.0):
        self.answers.clear()
        self.send(kind, payload)
        self.until(lambda c: any(a[0] == answer for a in c.answers), timeout, "no answer to message %d" % kind)
        return next(a[1] for a in self.answers if a[0] == answer)

    def rows(self, first, count, epoch=None):
        """Rows of the scrollback and the screen: (epoch, first, [text with its sequences, ended by LF or VT])."""
        data = self.ask(ROWS, struct.pack("<3I", self.epoch if epoch is None else epoch, first, count), KROWS)
        epoch, first, count = struct.unpack_from("<3I", data)
        rows = re.findall(r"[^\n\v]*[\n\v]", data[12:].decode())
        if len(rows) != count:
            raise Bad("%d rows, but %d said" % (len(rows), count))
        return epoch, first, rows

    def find(self, text, case=False):
        data = self.ask(FIND, struct.pack("<IB", 7, case) + text.encode(), FOUND)
        number, total = struct.unpack_from("<II", data)
        return total, [struct.unpack_from("<IHH", data, at) for at in range(8, len(data), 8)]

    def close(self):
        self.sock.close()
        self.closed = True


PUPPET = """
import os, select, socket, sys, tty
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
tty.setraw(0)
s.sendall(b"!")
while True:
    for f in select.select([0, s], [], [])[0]:
        data = os.read(0, 65536) if f == 0 else s.recv(65536)
        if not data:
            sys.exit(0)
        if f == 0:
            s.sendall(data)
        while f != 0 and data:
            data = data[os.write(1, data):]
"""


class Program:
    """The program of a session, when the test plays it: it prints what it is told to and hears what the terminal
    answers and what is typed. (A process in the session does it, as raw as a terminal can be.)"""

    def __init__(self, folder):
        self.path = os.path.join(folder, "p")
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(self.path)
        self.listener.listen(1)
        self.command = [sys.executable, "-I", "-c", PUPPET, self.path]
        self.heard = b""

    def begin(self):
        self.listener.settimeout(10)
        self.sock = self.listener.accept()[0]
        self.listener.close()
        if self.sock.recv(1) != b"!":
            raise AssertionError("the program did not start")

    def print(self, data):
        self.sock.sendall(data.encode() if isinstance(data, str) else data)

    def hears(self, want, timeout=5.0):
        """What came up to and with these bytes; an error when they do not come."""
        end = time.monotonic() + timeout
        while want not in self.heard:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.sock], [], [], left)[0]:
                raise AssertionError("%r did not come, but %r" % (want, self.heard[:200]))
            data = self.sock.recv(65536)
            if not data:
                raise AssertionError("the program ended; %r did not come, but %r" % (want, self.heard[:200]))
            self.heard += data
        at = self.heard.index(want) + len(want)
        out, self.heard = self.heard[:at], self.heard[at:]
        return out

    def said(self, print="", timeout=5.0):
        """Prints this; what the terminal answered to it, all of it. (The next question's answer is the mark.)"""
        self.print(print.encode() if isinstance(print, str) else print)
        self.print(b"\033[5n")
        return self.hears(b"\033[0n", timeout)[:-4]


class Session:
    """A session of ut-keeper, ended with the block it is made in. Without a command the test plays the program
    (self.program)."""

    def __init__(self, command=None, *options, size="120x40"):
        self.folder = tempfile.mkdtemp(prefix="utk-")
        self.program = None
        if command is None:
            self.program = Program(self.folder)
            command = self.program.command
        self.path = os.path.join(self.folder, "s")
        self.view = os.path.join(self.folder, "v")
        env = dict(os.environ, XDG_RUNTIME_DIR=self.folder)
        if isinstance(command, str):
            command = ["sh", "-c", command]
        line = [KEEPER, "new", "--foreground", "--size", size, "--listen", self.path, "--view", self.view]
        line += os.environ.get("UT_KEEPER_OPTIONS", "").split() + list(options) + ["--"] + command
        self.process = subprocess.Popen(line, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, env=env, text=True)
        said = self.process.stdout.readline().split()
        if not said:
            raise AssertionError("ut-keeper did not start (%s)" % self.process.wait())
        self.id = said[0]
        self.clients = []
        if self.program:
            self.program.begin()

    def client(self, *args, **more):
        path = self.view if more.pop("viewer", False) else self.path
        self.clients.append(Client(path, *args, **more))
        return self.clients[-1]

    def state(self):
        """What the parent knows of the session."""
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.connect(os.path.join(self.folder, "underterm", self.id + ".ctl"))
        sock.sendall(b"L")
        data = b""
        while part := sock.recv(65536):
            data += part
        sock.close()
        return json.loads(data)

    def __enter__(self):
        return self

    def __exit__(self, *error):
        for client in self.clients:
            client.close()
        if self.program:
            self.program.sock.close()
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.process.stdout.close()
        subprocess.run(["rm", "-rf", self.folder], check=False)
