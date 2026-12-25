"""ut-attach: a session in a real terminal. The terminal here is a session of a second keeper, whose client tells exactly
what is on it; or a bare one, where every byte that ut-attach writes can be looked at."""

import fcntl
import itertools
import json
import os
import pty
import random
import re
import select
import signal
import socket
import struct
import subprocess
import sys
import termios
import threading
import time
import unicodedata
import unittest

from client import END, ERROR, EVENT, FRAME, HERE, KPICTURE, SANITIZED, WELCOME, Session, status, width
from test_pictures import kitty, picture, png, seen

ATTACH = os.environ.get("UT_ATTACH", os.path.join(HERE, "..", "ut-attach-san" if SANITIZED else "ut-attach"))
BEFORE = "what was here before"
AFTER = "and after"
# everything a program can turn on
ALLON = ("\033[?1049h\033[?1h\033=\033[?1002h\033[?1006h\033[?2004h\033[?1004h\033[=5;1u\033[4 q\033]11;#123456\033\\"
         "\033]4;1;#00ff00\033\\\033[?25l\033]2;a title\033\\\033[H\033[31;44mall is on")


def processes(parent):
    """The process and its children, as the numbers they have here."""
    with open("/proc/%d/task/%d/children" % (parent, parent)) as f:
        return [parent] + [n for child in f.read().split() for n in processes(int(child))]


def program(pid):
    try:
        with open("/proc/%d/comm" % pid) as f:
            return f.read().strip()
    except OSError:
        return ""


class Nested:
    """A session shown by ut-attach in a session of its own: self.inside is a client of the first, self.outside one of the
    second, which is the terminal. A shell runs ut-attach there and says how it ended."""

    def __init__(self, session, size="80x24", options="", path=None, wait="", attach=ATTACH):
        self.session = session
        self.cols, self.rows = map(int, size.split("x"))
        where = "'%s'" % (path or session.path) if path != "" else ""
        line = "echo '%s'; stty -a > \"$0\"; %s %s %s; code=$?; stty -a | cmp - \"$0\" && echo \"%s: $code\"; %s; read x" % (
            BEFORE, attach, options, where, AFTER, wait or ":")
        self.settings = os.path.join(session.folder, "stty")
        self.terminal = Session(["sh", "-c", line, self.settings], size=size)
        self.outside = self.terminal.client(self.cols, self.rows)

    def __enter__(self):
        return self

    def __exit__(self, *error):
        self.terminal.__exit__(*error)

    def workers(self):
        """The two processes of ut-attach: the one that waits and the one that works."""
        found = [p for p in processes(self.terminal.state()["pid"]) if program(p).startswith("ut-attach")]
        if len(found) != 2:
            raise AssertionError("processes of ut-attach: %r" % found)
        return found

    def over(self, timeout=8):
        """Waits until ut-attach is done; its exit code."""
        self.outside.until(lambda c: any(AFTER in row for row in c.screen.text()), timeout, "ut-attach does not end")
        self.outside.quiet(0.2)
        return int(next(re.search(AFTER + r": (\d+)", row)[1] for row in self.outside.screen.text() if AFTER in row))

    def same(self, inside, timeout=5.0):
        """Waits until the terminal shows what a client of the session shows."""
        def differences():
            inside.step(0)
            (rows, x, y, modes, *rest), its = inside.screen.seen(), self.outside.screen.seen()
            modes |= {1004, 2004}  # (ut-attach always has these on, for itself)
            if 25 not in modes:
                x, y = its[1:3]  # nobody sees where a hidden cursor is
            mine = (rows, x, y, modes, *rest)
            if len(rows) == len(its[0]):
                yield from (("row %d" % i, a, b) for i, (a, b) in enumerate(zip(rows, its[0])) if a != b)
            else:
                yield "rows", len(rows), len(its[0])
            names = "rows", "x", "y", "modes", "keypad", "keyboard", "shape", "colours"
            yield from ((name, a, b) for name, a, b in list(zip(names, mine, its))[1:] if a != b)

        try:
            self.outside.until(lambda _: not any(differences()), timeout)
        except AssertionError:
            raise AssertionError("inside and outside differ:\n" + "\n".join("%s:\n  %r\n  %r" % d for d in differences())) from None


class Attached(unittest.TestCase):
    maxDiff = 3000

    def clean(self, nested):
        """The terminal is as it was."""
        screen = nested.outside.screen
        self.assertEqual(screen.modes, {7, 25})
        self.assertEqual((screen.keypad, screen.keyboard, screen.shape, screen.colours), (False, 0, 0, {}))

    # ---- what is shown ----

    def test_same_picture(self):
        things = (
            "plain text\r\n", "\033[1mbold\033[0m \033[3;38;5;99mcolour\033[0m \033[48;2;1;2;3m ground \033[0m\r\n",
            "漢字 and 한국어, e\u0301, \U0001f468\u200d\U0001f469\u200d\U0001f467, \u2764\ufe0f, \U0001f1fa\U0001f1e6\r\n",
            "x" * 200 + "\r\n", "漢" * 95 + "\r\n", "\033[4:3;58;5;9mcurly\033[0m \033[9mstruck\033[0m \033[7m reverse \033[0m\r\n",
            "\033]8;;https://example.org/a?b=c\033\\a link\033]8;;\033\\\r\n", "\033[5;10r\033[10;1H\n\n\nin a region\033[r", "\033[3;3H\033[4L\033[2M",
            "\033[?1049h\033[H\033[2Jother screen", "\033[10;10Hhere", "\033[?1049l", "\033[?1h\033=", "\033[?1002h\033[?1006h", "\033[>5u",
            "\033[6 q", "\033]10;#111111\033\\\033]4;200;#222222\033\\", "\033[?25l", "\033[?1003h\033[?1002l", "\033[<u\033]104\033\\",
            "\033[2J\033[H" + "\r\n".join("%d %s" % (n, "=" * n) for n in range(40)), "\033[H\033[K\033[5;5H\033[1K\033[J", "\033c",
        )
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            n.same(inside)
            for thing in things:
                s.program.said(thing)
                inside.quiet(0.05)
                n.same(inside)
            # and all of it at once for a new one
            for thing in things[:-1]:
                s.program.said(thing)
            inside.quiet(0.1)
            with Nested(s) as late:
                late.same(inside)
                n.same(inside)

    def test_long_addresses(self):
        """The longest that the core keeps for a link, of characters that need three times the room in a frame."""
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            for length, is_link in (694, 1), (1366, 1), (2083, 1), (2084, 0):
                s.program.said("\r\n\033]8;;" + "\u0457" * (length // 2) + "a" * (length % 2) + "\033\\%d\033]8;;\033\\ bytes" % length)
                inside.until(lambda c: any("%d bytes" % length in row for row in c.screen.text()))
                address = inside.screen.cells[inside.screen.y][0][2]
                self.assertEqual(len(address), is_link * (length // 2 * 6 + length % 2))
                if length == 694:  # (the longer ones are none in this terminal, which has the same limit)
                    n.same(inside)
                n.outside.until(lambda c: c.screen.text() == inside.screen.text())

    def test_from_one_way_of_the_mouse_to_another(self):
        """At most one of these modes is on, and in terminals the end of any is the end of all."""
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            for one, other in itertools.permutations((9, 1000, 1002, 1003), 2):
                s.program.said("\033[?%dh" % one)
                inside.until(lambda c: one in c.screen.modes)
                n.same(inside)
                s.program.said("\033[?%dh" % other)
                inside.until(lambda c: other in c.screen.modes)
                n.same(inside)

    def test_flags_for_keys_belong_to_a_screen(self):
        """An editor asks for more keys on its screen and leaves: what the shell gets is as before, and the other way round."""
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            for on in ("\033[?1049h\033[=5u", "\033[?1049l", "\033[?1049h", "\033[=0u\033[?1049l", "\033[=7u", "\033[?1049h", "\033[=3u",
                       "\033[?1049l", "\033[=0u"):
                s.program.said(on)
                inside.quiet(0.05)
                n.same(inside)

    def test_a_narrow_character_where_a_wide_one_did_not_fit(self):
        """The wide one went to the next row, and that is where the other one comes, too."""
        with Session(size="20x5") as s, Nested(s, size="20x5") as n:
            inside = s.client(20, 5)
            for text in ("x" * 19 + "漢", "\rn", "\r漢", "\033[2;2Hn"):
                s.program.said(text)
                inside.quiet(0.05)
                n.same(inside)

    def test_half_of_a_wide_character(self):
        """What is left of one that is written over is not the same in all terminals."""
        with Session(size="40x5") as s, Nested(s, size="40x5") as n:
            inside = s.client(40, 5)
            end = "\033]8;;\033\\\033[m"
            for wide, looks in itertools.product(("漢", "\u2764\ufe0f"), ("\033[4m", "\033[44m", "\033]8;;http://a\033\\")):
                for over in " " * 40, looks + " " * 40 + end, "x " * 20, "x\033[2C" * 13:
                    s.program.said("\033[H" + looks + wide * 20 + end)
                    inside.quiet(0.03)
                    n.same(inside)
                    s.program.said("\033[H" + over)
                    inside.quiet(0.03)
                    n.same(inside)

    def test_a_thousand_marks_on_a_letter(self):
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            s.program.said("e" + "\u0301" * 1000 + " and more")
            inside.until(lambda c: "and more" in "".join(c.screen.text()))
            n.same(inside)

    def test_random_output(self):
        rand = random.Random(11)
        pieces = ("a", "漢", "\r\n", "\n", "\t", "\b", "xyz " * 9, "\033[%d;%dH", "\033[%dA", "\033[%dB", "\033[%dC", "\033[%dD", "\033[%dL", "\033[%dM",
                  "\033[%d@", "\033[%dP", "\033[%dX", "\033[%dS", "\033[%dT", "\033[K", "\033[J", "\033[1J", "\033[3%dm", "\033[4%dm", "\033[0m", "\033[7m",
                  "\033[%d;%dr", "\033[r", "\033M", "\033D", "\033[?1049h", "\033[?1049l", "\033[?25l", "\033[?25h", "e\u0301", "\U0001f600", "\033[?7l", "\033[?7h")
        with Session(size="60x12") as s, Nested(s, size="60x12") as n:
            inside = s.client(60, 12)
            for _ in range(60 if not SANITIZED else 20):
                text = ""
                for _ in range(rand.randrange(1, 60)):
                    piece = rand.choice(pieces)
                    text += piece % tuple(rand.randrange(1, 10) for _ in range(piece.count("%d")))
                s.program.said(text)
                inside.quiet(0.03)
                n.same(inside)

    def test_sizes(self):
        """Windows that are smaller and larger than the session, and change."""
        with Session(size="80x24") as s:
            inside = s.client(80, 24)
            rows = ["%02d " % i + "".join(chr(97 + (i + x) % 26) for x in range(77)) for i in range(24)]
            s.program.said("\r\n".join(rows))
            inside.quiet()
            with Nested(s, size="100x30", options="--view") as large, Nested(s, size="40x10", options="--view") as small:
                def shown(c, top, left):
                    return lambda _: [row.rstrip() for row in c.screen.text()] == [r[left : left + c.screen.cols].rstrip() for r in (rows + [""] * 99)[top : top + c.screen.rows]]
                large.outside.until(shown(large.outside, 0, 0))
                # the part where the cursor is
                small.outside.until(lambda c: "".join(c.screen.text()[-1:]).endswith(rows[23][-5:]))
                s.program.said("\033[1;1H")
                small.outside.until(shown(small.outside, 0, 0))
                self.assertEqual((small.outside.screen.x, small.outside.screen.y), (0, 0))
                s.program.said("\033[12;60H")
                small.outside.until(lambda c: c.screen.text()[c.screen.y][c.screen.x] == rows[11][59])
                small.outside.resize(100, 24)
                small.outside.until(shown(small.outside, 0, 0))
                small.outside.resize(20, 4)
                small.outside.until(lambda c: c.screen.rows == 4 and c.screen.text()[c.screen.y][c.screen.x] == rows[11][59])
                self.assertEqual((inside.step(0.2), inside.screen.cols, inside.screen.rows)[1:], (80, 24))
            # one that may type gives it its own size
            with Nested(s, size="50x15") as n:
                inside.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
                n.same(inside)
                n.outside.resize(70, 20)
                inside.until(lambda c: (c.screen.cols, c.screen.rows) == (70, 20))
                n.same(inside)

    def test_scrollback(self):
        """What scrolls off is in the terminal's own scrollback: all, once, in order, long lines in one piece."""
        with Session(size="80x24") as s:
            s.program.said("".join("early %d\r\n" % i for i in range(1, 301)))
            with Nested(s, options="--push 100") as n:
                inside = s.client(80, 24)
                n.same(inside)
                for i in range(1, 2001):
                    s.program.print("%d %s\r\n" % (i, "long " * 20 if i % 7 == 0 else "text"))
                    if i % 10 == 0:
                        time.sleep(0.001)
                s.program.said()
                inside.quiet(0.3)
                n.same(inside)
                n.outside.quiet(0.3)
                rows = []
                while len(rows) < n.outside.top:
                    rows += n.outside.rows(len(rows), 2000)[2]
                text = "".join(row[:-1] if row.endswith("\v") else row for row in rows)
                text = re.sub(r"\033\[[0-9;:]*m", "", text)
                self.assertEqual(text.count(BEFORE), 1)
                early = [int(i) for i in re.findall(r"^early (\d+)$", text, re.M)]
                self.assertEqual(early, list(range(early[0], 301)))
                self.assertTrue(300 - 100 - 24 < early[0] < 300 - 70, early[0])
                self.assertRegex(text, r"··· \d+ rows not shown here ···")
                numbers = [int(i) for i in re.findall(r"^(\d+) (?:text|(?:long ?){20})\s*$", text, re.M)]
                left = sum(int(i) for i in re.findall(r"··· (\d+) rows not shown here ···", text)[1:])
                if not left:  # (a fast program: some are only counted)
                    self.assertEqual(numbers, list(range(1, numbers[-1] + 1)))
                self.assertEqual(numbers, sorted(set(numbers)))
                self.assertGreater(numbers[-1], 1960)

    def test_pictures(self):
        data = png(27, 36)
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            n.same(inside)
            self.assertIn("OK", s.program.said("\r\nhere: " + kitty("a=T,f=100,i=7,c=6,r=3", data)).decode())
            inside.quiet(0.2)

            def shown(c):
                return len(seen(c)) == 18 and seen(c)

            self.assertTrue(shown(inside))
            n.outside.until(shown)
            got = picture(n.outside, next(iter(seen(n.outside).values()))[0])
            self.assertIsNotNone(got)
            self.assertEqual(got[-1], data)
            # deleted inside, deleted outside; and after leaving nothing is left in the terminal
            s.program.said("\033_Ga=d,d=I,i=7\033\\")
            n.outside.until(lambda c: not seen(c))
            s.program.said("\033[H\033[2J" + kitty("a=T,f=100,i=8,c=6,r=3", data))
            n.outside.until(shown)
            n.outside.type("\x1cd")
            self.assertEqual(n.over(), 0)
            self.assertEqual(seen(n.outside), {})

    # ---- what is typed ----

    def test_keys(self):
        """All keys arrive as they were typed, whatever pieces they come in."""
        keys = ["a", "é", "漢字", "\x01", "\x03", "\x1b[A", "\x1b[M", "\x1bOA", "\x1b[1;5C", "\x1b[15~", "\x1bx", "\x1bé", "\x7f", "\t", "\x1b[Z", "\r",
                "\x1b[97;5u", "\x1b[57441;2u", "\x1b[13;2u", "\x1b[27;5;13~", "\x1c\x1c", "\x1cx", "\x1b[92;5u\x1b[120u"]
        want = "".join(keys).replace("\x1c\x1c", "\x1c")
        with Session(size="80x24") as s, Nested(s) as n:
            n.outside.until(lambda c: 2004 in c.screen.modes)
            s.program.heard = b""
            for key in keys:
                n.outside.type(key)
            n.outside.type("!")
            self.assertEqual(s.program.hears(b"!"), want.encode() + b"!")
            for key in keys:
                for byte in key.encode():
                    n.outside.type(bytes([byte]))
            n.outside.type("!")
            self.assertEqual(s.program.hears(b"!"), want.encode() + b"!")
            # ESC alone is a key too, when nothing comes after it
            n.outside.type("\x1b")
            self.assertEqual(s.program.hears(b"\x1b"), b"\x1b")
            time.sleep(0.1)
            n.outside.type("[")
            self.assertEqual(s.program.hears(b"["), b"[")

    def test_pastes(self):
        with Session(size="80x24") as s, Nested(s) as n:
            n.outside.until(lambda c: 2004 in c.screen.modes)
            s.program.heard = b""
            n.outside.paste("one\r\ntwo\t\x1b[201~漢字")
            self.assertEqual(s.program.hears("漢字".encode()), "one\rtwo\t漢字".encode())
            s.program.said("\033[?2004h")
            n.outside.paste("one\ntwo")
            self.assertEqual(s.program.hears(b"\033[201~"), b"\033[200~one\rtwo\033[201~")
            large = "漢字 0123456789 " * 60000
            for i in range(0, len(large), 300000):
                n.outside.paste(large[i : i + 300000])
            heard = b""
            while len(re.sub(rb"\033\[20[01]~", b"", heard)) < len(large.encode()):
                heard += s.program.hears(b"\033[201~", 20)
            self.assertEqual(re.sub(rb"\033\[20[01]~", b"", heard).decode(), large)

    def test_mouse_and_focus(self):
        on = "\033[?1002h\033[?1006h\033[?1004h"
        with Session(size="80x24") as s:
            s.program.said(on)
            with Nested(s) as n:
                n.outside.until(lambda c: {1002, 1006} <= c.screen.modes)
                self.assertEqual(s.program.hears(b"I"), b"\033[I")  # it is there now, and has the focus
                n.outside.type("\033[<0;12;5M\033[<0;12;5m")
                self.assertEqual(s.program.hears(b"m"), b"\033[<0;12;5M\033[<0;12;5m")
                n.outside.type("\033[O\033[I")
                self.assertEqual(s.program.hears(b"I"), b"\033[O\033[I")
        # to a program that asks later only changes are told, as xterm does it
        with Session(size="80x24") as s, Nested(s) as n:
            n.outside.until(lambda c: 1004 in c.screen.modes)
            n.outside.type("x")
            s.program.hears(b"x")
            self.assertEqual(s.program.said(on), b"")
            n.outside.type("\033[O\033[I")
            self.assertEqual(s.program.hears(b"I"), b"\033[O\033[I")
            # the old way to tell of the mouse
            s.program.said("\033[?1006l")
            n.outside.until(lambda c: 1006 not in c.screen.modes)
            n.outside.type("\033[M #*\033[M##*")
            self.assertEqual(s.program.hears(b"##*"), b"\033[M #*\033[M##*")

    def test_only_watching(self):
        with Session(size="80x24") as s, Nested(s, options="--view") as n:
            inside = s.client(80, 24)
            s.program.said("\033[?1004hlook at this")
            n.outside.shows("look at this")
            n.outside.type("evil\x03\r")
            n.outside.paste("evil")
            n.outside.type("\033[I")
            time.sleep(0.3)
            self.assertNotIn(b"evil", s.program.said())
            self.assertEqual(s.state()["clients"], 2)
            n.outside.type("\x1cd")
            self.assertEqual(n.over(), 0)
            inside.quiet(0)

    # ---- the ways out ----

    def ways_out(self, *setup, **more):
        with Session(size="80x24") as s, Nested(s, **more) as n:
            n.outside.until(lambda c: 2004 in c.screen.modes)
            s.program.said(ALLON)
            n.outside.until(lambda c: c.title == "a title" and "all is on" in "".join(c.screen.text()))
            self.assertIn(1049, n.outside.screen.modes)
            yield s, n
            self.clean(n)
            # what was there before is in the scrollback, and the shell goes on below
            self.assertNotIn("all is on", "".join(n.outside.screen.text()))
            rows = n.outside.rows(0, 2000)[2]
            self.assertEqual("".join(rows).count(BEFORE), 1)

    def test_left_by_key(self):
        for keys in "\x1cd", "\x1cD", "\x1c\x04", "\x1cв", "\033[92;5u\033[100u", "\033[92;5u\033[57441;1:3u\033[1074::100u":
            for s, n in self.ways_out():
                n.outside.type(keys)
                self.assertEqual(n.over(), 0)
                self.assertIn("goes on]", "".join(n.outside.screen.text()))
                self.assertIsNone(s.process.poll())

    def test_session_ends(self):
        with Session("read x; printf 'the last words\\r\\n'; exit 5", size="80x24") as s, Nested(s) as n:
            n.outside.until(lambda c: 2004 in c.screen.modes)
            n.outside.type("\r")
            self.assertEqual(n.over(), 5)
            self.clean(n)
            self.assertIn("ended with status 5]", "".join(n.outside.screen.text()))
            self.assertIn("the last words", "".join(n.outside.screen.text()))

    def test_session_is_killed(self):
        for s, n in self.ways_out():
            keeper = s.keeper()
            os.kill(keeper, signal.SIGSTOP)
            s.process.kill()
            s.process.wait()
            os.kill(keeper, signal.SIGKILL)
            self.assertEqual(n.over(12), 255)
            self.assertIn("the connection is lost", "".join(n.outside.screen.text()))

    def test_signals(self):
        for number in signal.SIGTERM, signal.SIGHUP, signal.SIGINT, signal.SIGQUIT:
            for which in 0, 1:
                for s, n in self.ways_out():
                    os.kill(n.workers()[which], number)
                    self.assertEqual(n.over(), 128 + number)

    def test_worker_killed(self):
        # (the address sanitizer catches SIGSEGV and ends in its own way)
        for number in (signal.SIGKILL, signal.SIGSEGV)[:1 if ATTACH.endswith("-san") else 2]:
            for s, n in self.ways_out():
                os.kill(n.workers()[1], number)
                self.assertEqual(n.over(), 128 + number)
                self.assertIn("ut-attach stopped", "".join(n.outside.screen.text()))

    def test_watcher_killed(self):
        for s, n in self.ways_out():
            os.kill(n.workers()[0], signal.SIGKILL)
            self.assertEqual(n.over(), 137)

    # ---- the connection ----

    def test_keeper_dies(self):
        """What was typed meanwhile arrives, once."""
        with Session(size="80x24") as s, Nested(s) as n:
            n.outside.until(lambda c: 2004 in c.screen.modes)
            s.program.heard = b""
            for i in range(1, 5):
                n.outside.type("%d " % i)
                s.program.hears(b"%d " % i)
                time.sleep(0.2)  # (a frame has said by now that it arrived)
                keeper = s.keeper()
                os.kill(keeper, signal.SIGKILL)
                n.outside.type("meanwhile %d," % i)
                self.assertEqual(s.program.hears(b",", 8), b"meanwhile %d," % i)
                s.program.said("\r\nstill here %d" % i)
                n.outside.shows("still here %d" % i)
            self.assertEqual(s.program.said(), b"")

    def test_connection_cut(self):
        """Something between it and the keeper that cuts the line again and again, in the middle of messages."""
        rand = random.Random(3)
        with Session(size="80x24") as s:
            between = os.path.join(s.folder, "between")
            listener = socket.socket(socket.AF_UNIX)
            listener.bind(between)
            listener.listen(5)
            stop, cuts = threading.Event(), []

            def serve():
                while not stop.is_set():
                    if not select.select([listener], [], [], 0.1)[0]:
                        continue
                    a = listener.accept()[0]
                    b = socket.socket(socket.AF_UNIX)
                    b.connect(s.path)
                    left = {a: rand.randrange(300, 1500), b: rand.randrange(200, 9000)}
                    other = {a: b, b: a}
                    alive = True
                    while alive and not stop.is_set():
                        for f in select.select([a, b], [], [], 0.1)[0]:
                            data = f.recv(min(left[f], 65536)) if left[f] else b""
                            alive = alive and bool(data)
                            left[f] -= len(data)
                            try:
                                other[f].sendall(data)
                            except OSError:
                                alive = False
                    cuts.append(1)
                    a.close()
                    b.close()

            thread = threading.Thread(target=serve)
            thread.start()
            try:
                with Nested(s, path=between) as n:
                    n.outside.until(lambda c: 2004 in c.screen.modes)
                    s.program.heard = b""
                    for i in range(1, 401):
                        n.outside.type("%d," % i)
                        if i % 5 == 0:
                            s.program.print("%d %s\r\n" % (i, "z" * 100))
                        n.outside.step(0.005)
                    heard = s.program.hears(b"400,", 30)
                    self.assertEqual([int(i) for i in heard.split(b",")[:-1]], list(range(1, 401)))
                    self.assertGreater(len(cuts), 5)
                    inside = s.client(80, 24)
                    inside.quiet(0.2)
                    n.same(inside, 10)
                    # and what scrolled off while there was no connection is in the scrollback, once
                    n.outside.quiet(0.3)
                    rows = "".join(n.outside.rows(0, 2000)[2])
                    self.assertEqual([int(i) for i in re.findall(r"(\d+) z", rows)], list(range(5, 401, 5)))
            finally:
                stop.set()
                thread.join()
                listener.close()

    def test_stopped_and_continued(self):
        """Somebody else draws in the terminal while it is stopped."""
        with Session(size="80x24") as s, Nested(s) as n:
            inside = s.client(80, 24)
            s.program.said("\033[2J\033[Hhello\r\n\033[31mthere")
            n.same(inside)
            worker = n.workers()[1]
            os.kill(worker, signal.SIGSTOP)
            slave = os.readlink("/proc/%d/fd/0" % n.terminal.state()["pid"])
            with open(slave, "w") as f:
                f.write("\033[H\033[2J\033[44mgarbage\033[?25l\033[?1l\033]2;garbage\033\\")
            n.outside.shows("garbage")
            s.program.said("\r\nmore")
            os.kill(worker, signal.SIGCONT)
            n.same(inside)
            self.assertNotIn("garbage", "".join(n.outside.screen.text()))

    def test_in_itself(self):
        with Session(["sh"], size="80x24") as s:
            c = s.client(80, 24)
            c.type("PS1='$ '; %s '%s'; echo code $?\r" % (ATTACH, s.path))
            c.shows("code 255", 8)
            self.assertIn("this is the session itself", " ".join(c.screen.text()))

    @unittest.skipIf(SANITIZED, "the sanitizers have threads of their own")
    def test_idle(self):
        with Session(size="80x24") as s, Nested(s) as n:
            n.outside.quiet(0.5)
            time.sleep(1)
            workers = n.workers()
            before = [status(p, "voluntary_ctxt_switches") for p in workers]
            time.sleep(4)
            self.assertEqual([status(p, "voluntary_ctxt_switches") for p in workers], before)


class Tty:
    """A bare terminal: ut-attach in a pty whose other side is the test. Answers the questions at the start: always
    the same, or what a function makes of the questions."""

    ANSWERS = b"\033[7;1R\033]10;rgb:1111/2222/3333\033\\\033]11;rgb:44/55/66\a\033P>|kitty(0.40)\033\\\033[6;20;10t\033_Gi=1953;OK\033\\\033[?62;c"

    def __init__(self, *args, answers=ANSWERS, cols=80, rows=24):
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("<4H", rows, cols, 0, 0))
        self.before = termios.tcgetattr(slave)
        fds = tuple(a for a in args if isinstance(a, int))

        def begin():
            fcntl.ioctl(slave, termios.TIOCSCTTY, 0)

        self.process = subprocess.Popen([ATTACH, *map(str, args)], stdin=slave, stdout=slave, stderr=slave, start_new_session=True,
                                        preexec_fn=begin, pass_fds=fds, env=dict(os.environ, TERM="xterm-256color"))
        self.slave = slave
        self.got = b""
        self.answered = 0
        if answers is not None:
            self.reads(b"\033[c")
            os.write(self.master, answers(self.got) if callable(answers) else answers)

    def reads(self, want=None, timeout=5):
        """Everything it wrote, up to where this is in it, or to its end."""
        end = time.monotonic() + timeout
        while want is None or want not in self.got:
            left = end - time.monotonic()
            if left <= 0:
                raise AssertionError("%r did not come, but %r" % (want, self.got[-300:]))
            if select.select([self.master], [], [], min(left, 0.05))[0]:
                self.got += os.read(self.master, 65536)
                # after each frame: so far (the row is not true, as nothing is kept here)
                for _ in range(self.got.count(b"\033[6n\033[?2026l") - self.answered):
                    self.answered += 1
                    os.write(self.master, b"\033[1;1R")
            elif self.process.poll() is not None:
                break
        return self.got

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        os.close(self.master)
        os.close(self.slave)


class Keeper:
    """A keeper that says what the test wants it to."""

    def __init__(self, way="--fd", **more):
        self.mine, its = socket.socketpair()
        self.way = None
        if way == "--from":
            self.way, theirs = socket.socketpair()
            socket.send_fds(self.way, [b"K"], [its.fileno()])
            its.close()
            its = theirs
        self.tty = Tty(way, its.fileno(), **more)
        its.close()
        self.greet()

    def greet(self):
        self.number = 0
        self.mine.settimeout(5)
        self.hello = self.hears()
        self.says(WELCOME, {"v": 1, "id": "0123", "name": "fake", "write": True, "client": 1, "got": 0})

    def anew(self):
        """The connection breaks, and there is another one."""
        self.mine.close()
        self.mine, its = socket.socketpair()
        socket.send_fds(self.way, [b"K"], [its.fileno()])
        its.close()
        self.greet()

    def hears(self):
        head = b""
        while len(head) < 5:
            head += self.mine.recv(5 - len(head)) or self.gone()
        length, kind = struct.unpack("<IB", head)
        data = b""
        while len(data) < length - 1:
            data += self.mine.recv(length - 1 - len(data)) or self.gone()
        return kind, data

    def gone(self):
        raise AssertionError("ut-attach is gone")

    def says(self, kind, data):
        data = json.dumps(data).encode() if isinstance(data, dict) else data
        self.mine.sendall(struct.pack("<IB", len(data) + 1, kind) + data)

    def frame(self, data, cols=80, rows=24, base=0, flags=0):
        self.number += 1
        self.says(FRAME, struct.pack("<6I2HB3x", self.number, base, 0, 0, 1, 0, cols, rows, flags) + data)

    def close(self):
        self.tty.close()
        self.mine.close()


class Hostile(unittest.TestCase):
    """The keeper is broken, or somebody else: the terminal gets nothing that is not on the list."""

    EVIL = (b"\033]52;c;ZXZpbA==\033\\", b"\033]2;title\033\\", b"\033c", b"\033[?1049$p", b"\033P+q544e\033\\", b"\033_Ga=T,f=24,s=1,v=1;AAAA\033\\",
            b"\033[5n", b"\033[c", b"\033[?1047h", b"\033[2J", b"\033[3J", b"\033[1;1R", b"\a", b"\r", b"\b", b"\xc2\x9b5n", b"\xff", b"\x9b5n", b"\033[99;1H",
            b"\033[5;1000H", b"\033[0;5;6;38;2;999;1;1m", b"\033[31m", b"\033[5X\033[81X", b"\n", b"\033[1;5r\n", b"\033[?12h", b"\033]8;id=1;http://a\033\\",
            b"\033]8;;http://a\xc2\x9b\033\\", b"\033]4;1;?\033\\", b"\033]10;red\033\\", b"\033[99 q", b"\033[=1;2u", b"\033[>1u", b"\033", b"\033[",
            b"\033]8;;http://a", b"\033[!p", b"\x00", b"\x7f", b"\033[2;24r", b"\033[0;1m", b"\033]8;;http://a\033\\", b"\033#8", b"\033%@", b"\xe6\xbc")

    def test_frames(self):
        for evil in self.EVIL:
            k = Keeper()
            try:
                k.frame(b"\033[1;1Hgood")
                k.tty.reads(b"good")
                before = len(k.tty.got)
                k.frame(b"\033[2;1Hthen" + evil, base=1)
                k.tty.reads()
                after = k.tty.got[before:]
                self.assertEqual(k.tty.process.returncode, 255, evil)
                self.assertIn(b"the keeper said something strange", after)
                if len(evil) > 2:  # (less is in everything)
                    self.assertNotIn(evil, after)
                self.assertEqual(termios.tcgetattr(k.tty.slave), k.tty.before)
            finally:
                k.close()

    def test_texts(self):
        """Titles, names, reasons: text, and no more."""
        k = Keeper()
        try:
            k.frame(b"\033[1;1Hgood")
            k.says(EVENT, {"title": "a\033]52;c;ZXZpbA==\a\x9b5nb\u202ec"})
            k.tty.reads(b"b\xe2\x80\xaec\033\\")
            self.assertIn(b"\033]2;a]52;c;ZXZpbA==5nb", k.tty.got)
            k.says(EVENT, {"clip": "evil"})  # not asked for with --clipboard
            k.says(ERROR, {"error": "no\033[5n\nmore"})
            k.tty.reads()
            self.assertIn(b"[fake no[5nmore]", k.tty.got)
            self.assertNotIn(b"52;c;ZXZpbA==\033", k.tty.got)
            self.assertNotIn(b"\033]52", k.tty.got)
        finally:
            k.close()

    def test_messages(self):
        for kind, data in ((WELCOME, b"{"), (EVENT, b"[1"), (99, b""), (END, b"x"), (FRAME, b"short"), (FRAME, struct.pack("<6I2HB3x", 1, 0, 0, 0, 1, 0, 0, 0, 0)),
                           (FRAME, struct.pack("<6I2HB3x", 1, 0, 0, 0, 1, 0, 65535, 65535, 0)), (KPICTURE, b"\1\2")):
            k = Keeper()
            try:
                k.says(kind, data)
                try:
                    k.tty.reads()
                except AssertionError:
                    raise AssertionError("nothing happened after %d %r" % (kind, data))
                self.assertEqual(k.tty.process.returncode, 255, (kind, data))
                self.assertEqual(termios.tcgetattr(k.tty.slave), k.tty.before)
            finally:
                k.close()
        k = Keeper()
        try:
            k.frame(b"\033[1;1Hgood")
            k.tty.reads(b"good")
            k.says(KPICTURE, b"\1\0\0\0" + b"\xff" * 30)  # one that nobody asked for
            k.frame(b"\033[1;1Hbetter", base=1)
            k.tty.reads(b"better")
            self.assertNotIn(b"\xff", k.tty.got)
            k.mine.sendall(struct.pack("<I", 1 << 30) + b"x" * 1000)
            k.tty.reads()
            self.assertEqual(k.tty.process.returncode, 255)
        finally:
            k.close()

    def test_random_bytes(self):
        rand = random.Random(5)
        for i in range(60):
            k = Keeper()
            try:
                good = b"\033[3;4H\033[0;1mtext\033[0m\033[2K" if i % 2 else b"\033[1;1H" + "漢字".encode()
                data = bytearray(good * 5)
                for _ in range(rand.randrange(1, 6)):
                    data[rand.randrange(len(data))] = rand.randrange(256)
                k.frame(bytes(data))
                try:
                    k.tty.reads(b"\0never", 0.2)
                except AssertionError:
                    pass
                # (one question is ut-attach's own: where the cursor is, at the end of the one frame)
                shown = k.tty.got.split(b"\033[?2004h", 1)[1].replace(b"\033[6n\033[?2026l", b"\033[?2026l", 1)
                # nothing that asks, nothing that a program could be fooled with
                self.assertIsNone(re.search(rb"\033\[[0-9;?>=]*[cnpt]|\033]52|\033P|[\0-\x06\x0e-\x17\x19\x1a\x1c-\x1f]", shown.split(b"[fake")[0]
                                            .replace(b"\033[23;2t", b"")), shown)
            finally:
                k.close()


class Other:
    """A terminal with ideas of its own of what belongs together. One joins what Unicode says to what is in the cell before,
    wherever the cursor was in between, as kitty does; one knows nothing of all this but marks that have no width."""

    TOKEN = re.compile(r"\x1b\[([\d;:]*)([ABGHJKm])|\x1b\[[?=]?[\d;]* ?[hlqunt]|\x1b\][^\x1b]*\x1b\\|\x1b[=>]|([^\x00-\x1f\x7f-\x9f])|[\r\n]")
    LETTERS = "\U0001f1fa\U0001f1e6\U0001f1e9"  # of flags

    def __init__(self, joins):
        self.joins = joins
        self.cells = [[" "] * 80 for _ in range(24)]
        self.x = self.y = 0

    def belongs(self, char, before):
        if not self.joins:
            return width(char) == 0
        return before != " " and (unicodedata.category(char)[0] == "M" or char in "\u200d\u0e33" or "\U0001f3fb" <= char <= "\U0001f3ff" or
                                  before[-1] == "\u200d" or (before[-1] == "\u094d" and "\u0915" <= char <= "\u0939") or
                                  (len(before) == 1 and before in self.LETTERS and char in self.LETTERS))

    def put(self, char):
        row, x = self.cells[self.y], self.x - 1
        if x > 0 and row[x] == "":
            x -= 1
        if x >= 0 and self.belongs(char, row[x]):
            row[x] += char
            if not self.joins or char not in "\ufe0f" + self.LETTERS or x + 1 != self.x:
                return
            char = ""  # an emoji now or a flag, and two cells wide
        for x in range(self.x, self.x + (1 if not char else 2 if self.joins and char in self.LETTERS else max(width(char), 1))):
            if row[x] == "" and x == self.x:
                row[x - 1] = " "
            if row[x + 1] == "":
                row[x + 1] = " "
            row[x] = char if x == self.x else ""
        self.x = x + 1

    def apply(self, data):
        text, at = data.decode(), 0
        while at < len(text):
            token = self.TOKEN.match(text, at)
            if not token:
                raise AssertionError("not known here: %r" % text[at : at + 30])
            at = token.end()
            if token[3]:
                self.put(token[3])
            elif token[0] == "\r":
                self.x = 0
            elif token[0] == "\n" or token[2] == "B":
                self.y = min(self.y + int(token[1] or 1), 23)
            elif token[2] == "A":
                self.y = max(self.y - int(token[1] or 1), 0)
            elif token[2] == "G":
                self.x = int(token[1]) - 1
            elif token[2] == "H":
                self.y, self.x = [int(n) - 1 for n in token[1].split(";")] if token[1] else (0, 0)
            elif token[2] == "J":
                self.cells = [[" "] * 80 for _ in range(24)]
            elif token[2] == "K":
                if self.cells[self.y][self.x] == "":
                    self.cells[self.y][self.x - 1] = " "
                self.cells[self.y][self.x :] = [" "] * (80 - self.x)


class Terminals(unittest.TestCase):
    """Terminals do not agree how wide some characters are, and which belong together."""

    THINGS = ("a", "bc", " ", "\u00e9", "漢", "e\u0301", "\U0001f44d", "\U0001f44d\U0001f3fd", "\u2764\ufe0f", "\u2764", "1\ufe0f\u20e3",
              "\U0001f468\u200d\U0001f469\u200d\U0001f467", "\U0001f1fa\U0001f1e6", "\U0001f1e9", "\u0915\u094d\u0937\u093f", "\u0e01\u0e33")

    def draw(self, k, terminal, text):
        """A frame with this in the first row, and how many frames there were in the second."""
        end = b"\033[?2026l"
        at, count = len(k.tty.got), k.tty.got.count(end)
        frame = ("\033[1;1H\033[K%s\033[2;1H%d" % (text, k.number)).encode()
        k.frame(frame, base=k.number)
        while k.tty.got.count(end) == count:
            k.tty.got += os.read(k.tty.master, 65536)
        terminal.apply(k.tty.got[k.tty.got.index(b"\033[?2026h", at) :])
        os.write(k.tty.master, b"\033[%d;%dR" % (terminal.y + 1, min(terminal.x, 79) + 1))
        return frame

    def test_nothing_shows_through(self):
        """After any change the terminal shows what it would show if it had been empty before. Nothing is written if nothing
        changed."""
        rand = random.Random(3)
        for joins in True, False:
            one, other = Keeper(), Keeper()
            try:
                changed, row = Other(joins), ["x"] * 13
                for count in range(400 if not SANITIZED else 100):
                    one.frame(self.draw(one, changed, "".join(row)), base=one.number)
                    self.assertFalse(select.select([one.tty.master], [], [], 0.005)[0], row)
                    fresh = Other(joins)
                    self.draw(other, fresh, "")
                    self.draw(other, fresh, "".join(row))
                    self.assertEqual(changed.cells[0], fresh.cells[0], (joins, count, row))
                    for _ in range(rand.randrange(1, 4)):
                        row[rand.randrange(len(row))] = rand.choice(self.THINGS)
                    if rand.randrange(10) == 0:
                        row = rand.choices(self.THINGS, k=13) if rand.randrange(2) else ["x"] * 13
            finally:
                one.close()
                other.close()

    def test_a_family(self):
        """In a session they are three persons in six cells. In a terminal that would make one picture of two cells of them
        they are that, too; others get the whole text, for who copies it."""
        for name, joiner in (b"kitty", ""), (b"ghostty", ""), (b"underterm", "\u200d"), (b"foot", "\u200d"):
            k, terminal = Keeper(answers=Tty.ANSWERS.replace(b"kitty", name)), Other(not joiner)
            try:
                self.draw(k, terminal, "\U0001f468\u200d\U0001f469\u200d\U0001f467, all")
                self.assertEqual(terminal.cells[0][:11], ["\U0001f468" + joiner, "", "\U0001f469" + joiner, "", "\U0001f467", "", *", all"], name)
            finally:
                k.close()


class Far(unittest.TestCase):
    """The session is on another machine: --via a command, or --from a program that makes the connections."""

    PASS = ("import socket, sys; s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); "
            "socket.send_fds(socket.socket(fileno=0), [b'K'], [s.fileno()])")  # what `rig session attach --fd 0` does

    def carriers(self, path):
        """The processes that carry the session at this path."""
        found = []
        for pid in filter(str.isdigit, os.listdir("/proc")):
            try:
                with open("/proc/%s/cmdline" % pid, "rb") as f:
                    words = f.read().split(b"\0")
            except OSError:
                continue
            if b"--stdio" in words and path.encode() in words:
                found.append(int(pid))
        return found

    def nested(self, s, command=None, **more):
        command = command or "exec %s --stdio %s" % (ATTACH, s.path)
        script = os.path.join(s.folder, "via")
        with open(script, "w") as f:
            f.write(command)
        return Nested(s, options='--via "sh %s"' % script, path="", **more)

    def breaks(self, s):
        for pid in self.carriers(s.path):
            os.kill(pid, signal.SIGKILL)

    def shows(self, n, *what, timeout=8):
        n.outside.until(lambda c: all(any(w in row for row in c.screen.text()) for w in what), timeout, "%r is not there" % (what,))

    def test_as_if_it_were_here(self):
        with Session(size="80x24") as s, self.nested(s) as n:
            inside = s.client(80, 24)
            n.same(inside)
            s.program.said("\033[31mred\033[0m \033[5;5H漢字")
            inside.quiet(0.05)
            n.same(inside)
            n.outside.type(b"typed")
            self.assertEqual(s.program.hears(b"typed"), b"typed")
        with Session("read x; exit 7", size="80x24") as s, self.nested(s) as n:
            n.outside.until(lambda c: 1004 in c.screen.modes)
            n.outside.type(b"\r")
            self.assertEqual(n.over(), 7)
            self.clean(n)

    def test_before_the_session(self):
        """A greeting on the way, also one that looks a little like a message, and a question for the person."""
        script = ("echo Welcome to host; printf '\\001\\000\\000\\000\\204\\005\\000'; printf 'password: ' > /dev/tty; stty -echo < /dev/tty; read x < /dev/tty; "
                  "stty echo < /dev/tty; echo \"$x\" > %s/secret; exec %s --stdio %s")
        with Session(size="80x24") as s, self.nested(s, script % (s.folder, ATTACH, s.path)) as n:
            self.shows(n, "password:")
            n.outside.type(b"pass word\n")
            s.program.said("\r\nthe session")
            self.shows(n, "the session")
            self.assertFalse(any("Welcome" in row or "pass word" in row for row in n.outside.screen.text()))
            with open(os.path.join(s.folder, "secret")) as f:
                self.assertEqual(f.read(), "pass word\n")
            n.outside.type(b"x\x1cd")
            self.assertEqual(n.over(), 0)
            self.assertEqual(s.program.hears(b"x"), b"x")

    def test_a_connection_passed_on(self):
        with Session(size="80x24") as s:
            with open(os.path.join(s.folder, "pass.py"), "w") as f:
                f.write(self.PASS)
            with self.nested(s, "exec python3 -I %s/pass.py %s" % (s.folder, s.path)) as n:
                s.program.said("here it is")
                self.shows(n, "here it is")
                n.outside.type(b"typed")
                self.assertEqual(s.program.hears(b"typed"), b"typed")
                n.outside.until(lambda _: [program(p) for p in processes(n.workers()[0])] == ["ut-attach"] * 2)  # and is not in the way

    def test_no_way_there(self):
        for command, said, code in (("echo no such host >&2; exit 3", ["no such host", "ended with status 3"], 255), ("kill -9 $$", ["ended with signal 9"], 255),
                                    ("yes", ["it is no session"], 255), ("exec %s --stdio /nowhere/s" % ATTACH, ["/nowhere/s: No such file", "ended with status 1"], 255)):
            with Session(size="80x24") as s, self.nested(s, command) as n:
                self.assertEqual(n.over(), code, command)
                self.shows(n, BEFORE, *said)
                self.clean(n)

    clean = Attached.clean

    def test_line_breaks(self):
        """Killed again and again while somebody types and the program writes: every key arrives once, each row is in the
        scrollback once."""
        with Session(size="80x24") as s, self.nested(s) as n:
            s.program.said("ready\r\n")
            self.shows(n, "ready")
            typed = b""
            for i in range(150):
                key = b"%03d," % i
                typed += key
                n.outside.type(key)
                s.program.print("row %03d\r\n" % i)
                n.outside.step(0.01)
                if i % 15 == 7:
                    self.breaks(s)
            self.shows(n, "row 149", timeout=15)
            heard = s.program.hears(b"149,", 10)
            self.assertEqual(heard, typed)
            n.outside.quiet(0.3)
            rows = [re.sub("\033\\[[0-9;]*m", "", row).strip() for row in n.outside.rows(0, 2000)[2]]
            rows = [row for row in rows if row.startswith("row ")]
            self.assertEqual(rows, ["row %03d" % i for i in range(150)])

    def test_line_is_dead(self):
        """Nobody says that it is: the carrier takes nothing and gives nothing."""
        with Session(size="80x24") as s, self.nested(s) as n:
            s.program.said("ready\r\n")
            self.shows(n, "ready")
            old, = self.carriers(s.path)
            os.kill(old, signal.SIGSTOP)
            try:
                t = time.monotonic()
                n.outside.type(b"lost?")
                self.assertEqual(s.program.hears(b"?", 8), b"lost?")
                self.assertLess(time.monotonic() - t, 4)
                self.assertGreater(time.monotonic() - t, 1)
                s.program.said("found")
                self.shows(n, "found")
            finally:
                os.kill(old, signal.SIGKILL)
            self.assertNotIn(old, self.carriers(s.path))

    def test_what_it_says(self):
        """A line on the screen says that nothing goes, why, and is gone when it does."""
        with Session(size="80x24") as s:
            gate = os.path.join(s.folder, "closed")
            with self.nested(s, "[ -e %s ] && { echo host is down >&2; exit 1; }; exec %s --stdio %s" % (gate, ATTACH, s.path)) as n:
                s.program.said("\033[2J\033[Hfirst\r\n" + "\r\n".join("row %d" % i for i in range(23)))
                self.shows(n, "first", "row 22")
                inside = s.client(80, 24)
                inside.quiet(0.1)
                n.same(inside)
                open(gate, "w").close()
                self.breaks(s)
                n.outside.type(b"meanwhile")
                self.shows(n, "no answer for", "trying again (host is down)", "ctrl-\\ d leaves")
                self.shows(n, "no answer for 3 s")
                self.assertNotIn("first", n.outside.screen.text()[0])
                os.unlink(gate)
                self.assertEqual(s.program.hears(b"while"), b"meanwhile")
                n.same(inside)
                open(gate, "w").close()
                self.breaks(s)
                self.shows(n, "no answer for")
                n.outside.type(b"lost\x1cd")
                self.assertEqual(n.over(), 0)
                self.shows(n, "goes on, but what was typed last did not arrive")
                self.clean(n)

    def test_from_a_program(self):
        """The connections come one after the other from somebody who makes them, as an app does."""
        def connection():
            c = socket.socket(socket.AF_UNIX)
            c.connect(s.path)
            return c

        with Session(size="80x24") as s:
            ours, theirs = socket.socketpair()
            t = Tty("--from", theirs.fileno())
            theirs.close()
            lines = []
            try:
                t.reads(b"no answer for 0 s")
                for i in range(4):
                    lines.append(connection())
                    if i == 2:  # a new one while the old one is still there
                        lines.append(connection())
                        socket.send_fds(ours, [b"K"], [lines[-2].fileno()])
                    socket.send_fds(ours, [b"K"], [lines[-1].fileno()])
                    s.program.print("line%d " % i)
                    t.reads(b"line%d" % i)
                    os.write(t.master, b"%d," % i)
                    self.assertEqual(s.program.hears(b"%d," % i), (b"typed meanwhile," if i else b"") + b"%d," % i)
                    if i < 3:
                        lines[-1].shutdown(socket.SHUT_RDWR)
                        t.reads(b"no answer for 0 s")
                        os.write(t.master, b"typed meanwhile,")
                self.assertEqual(s.program.heard, b"")
                ours.close()
                time.sleep(0.2)
                self.assertIsNone(t.process.poll())  # none will come any more, but there is one
                lines[-1].shutdown(socket.SHUT_RDWR)
                t.reads()
                self.assertEqual(t.process.returncode, 255)
                self.assertEqual(termios.tcgetattr(t.slave), t.before)
            finally:
                t.close()

    def test_picture_asked_for_again(self):
        """The line broke while a picture was on its way: it comes by the next one."""
        k = Keeper("--from")
        try:
            cell = "\033[1;1H\033[0;38;2;0;0;7m\U0010eeee\u0305\u0305\033[0m".encode()
            k.frame(cell)
            while True:
                kind, data = k.hears()
                if kind == 9:
                    break
            self.assertEqual(data, struct.pack("<I", 7))
            k.anew()
            k.frame(cell)
            while True:
                kind, data = k.hears()
                if kind == 9:
                    break
            self.assertEqual(data, struct.pack("<I", 7))
        finally:
            k.close()


class Devices(unittest.TestCase):
    """One session at several terminals, each of a size of its own, as at a desk and on a phone; it has the size of the one
    somebody works at. What scrolled off is in the scrollback of each of them: everything, in order, and once."""

    def setUp(self):
        self.last = 0  # so many lines were printed, each with its number

    def has(self, n):
        """What a terminal has above its screen, and on it: lines."""
        c, rows = n.outside, []
        c.quiet(0.15)
        while len(rows) < c.top + c.screen.rows:
            got = c.rows(len(rows), 2000)[2]
            self.assertTrue(got)
            rows += got
        return tuple(re.sub(r"\033\[[0-9;:]*m", "", "".join(row[:-1] if row.endswith("\v") else row for row in part))
                     for part in (rows[:c.top], rows[c.top:]))

    def prints(self, s, count, form="%d."):
        for i in range(self.last + 1, self.last + count + 1):
            s.program.print(form % i + "\r\n")
        self.last += count
        s.program.said()

    def there(self, s, *terminals):
        s.program.said("all here?\r\n")
        for n in terminals:
            n.outside.until(lambda c: any("all here?" in row for row in c.screen.text()))

    def works(self, s, n):
        """Somebody types there: the session gets the size of that terminal."""
        n.outside.type(b".")
        s.program.hears(b".")
        self.sized(s, n)

    def sized(self, s, n):
        """Waits until the session has the size of that terminal."""
        end = time.monotonic() + 8
        while s.program.said("\033[18t") != b"\033[8;%d;%dt" % (n.outside.screen.rows, n.outside.screen.cols):
            self.assertLess(time.monotonic(), end, "the session has another size")
            n.outside.step(0.01)

    def complete(self, s, *terminals):
        for n in terminals:
            # (a window that is smaller than the session shows a part of its screen, and the rest is nowhere)
            self.works(s, n)
            with self.subTest(size=(n.cols, n.rows)):
                above, on = ([int(i) for i in re.findall(r"^(\d+)\.$", part, re.M)] for part in self.has(n))
                self.assertEqual(above, list(range(1, len(above) + 1)))
                # some may be back on the screen, as that got larger, though they are above it too
                self.assertEqual(on, list(range(on[0], self.last + 1)))
                self.assertLessEqual(on[0], len(above) + 1)

    def test_taking_turns(self):
        """Work goes from one to the other and back, with much, little and nothing printed in between."""
        for sizes in (("80x24", "50x40"), ("50x15", "100x15"), ("60x40", "60x12")):
            with self.subTest(sizes=sizes), Session(size="80x24") as s, Nested(s, size=sizes[0]) as a, Nested(s, size=sizes[1]) as b:
                self.there(s, a, b)
                self.last = 0
                for turn, count in enumerate((3, 50, 0, 0, 0, 7, 100, 1, 0, 30, 2, 2, 2, 2, 60, 0, 0)):
                    self.works(s, (a, b)[turn % 2])
                    self.prints(s, count)
                self.complete(s, a, b)

    def test_long_lines(self):
        """Lines that are several rows long, of other lengths in each terminal: every letter is there."""
        line = "#%d:" + "abcdefghijklmnopqrstuvwxyz" * 6 + ";"
        with Session(size="80x24") as s, Nested(s, size="80x24") as a, Nested(s, size="47x36") as b:
            self.there(s, a, b)
            for turn in range(9):
                self.works(s, (a, b)[turn % 2])
                self.prints(s, (4, 11)[turn % 3 == 0], line)
            for n in (a, b):
                self.works(s, n)
                above, on = (part.replace("\n", "") for part in self.has(n))
                many = max(int(i) for i in re.findall(r"#(\d+):", above))
                self.assertGreater(many, 20)
                for i in range(1, many):
                    # all of it is there; when only a part of a row of the session was above the screen as the size
                    # changed, that part may be there twice
                    want, got = line % i, above[above.index("#%d:" % i) : above.index("#%d:" % (i + 1))]
                    twice = len(got) - len(want)
                    self.assertTrue(0 <= twice < max(a.cols, b.cols), (n.cols, i, got))
                    self.assertTrue(any(got == want[:at] + want[at - twice :] for at in range(twice, len(want) + 1)), (n.cols, i, got))
                self.assertLessEqual(int(re.search(r"#(\d+):", on)[1]), many + 1)

    def test_screen_was_changed(self):
        """Rows that came back to the screen, as the window got larger, and were changed there: the new ones go up too, those
        that stayed the same do not go again."""
        with Session(size="80x24") as s, Nested(s, size="60x40") as large, Nested(s, size="60x12") as small:
            self.there(s, large, small)
            self.works(s, small)
            self.prints(s, 60)
            self.works(s, large)
            s.program.said("\033[H\033[Jafter that, on a clean screen\r\n")
            self.prints(s, 60)
            for n in (large, small):
                self.works(s, n)
                text = self.has(n)[0]
                self.assertEqual(text.count("after that, on a clean screen\n"), 1)
                after = [int(i) for i in re.findall(r"^(\d+)\.$", text.split("after that")[1], re.M)]
                self.assertEqual(after, list(range(61, 61 + len(after))))
                self.assertGreater(len(after), 18)
                before = [int(i) for i in re.findall(r"^(\d+)\.$", text.split("after that")[0], re.M)]
                self.assertEqual(before, sorted(set(before)))
                self.assertEqual(before[:20], list(range(1, 21)))  # (what was on the screen when it was erased is nowhere)

    def test_away_meanwhile(self):
        """The line of one is cut; there is work at the other, which has another size; then the first one is there again."""
        with Session(size="80x24") as s:
            closed, script = os.path.join(s.folder, "closed"), os.path.join(s.folder, "via")
            with open(script, "w") as f:
                f.write("[ ! -e %s ] && exec %s --stdio %s" % (closed, ATTACH, s.path))
            with Nested(s, size="47x36", options='--via "sh %s"' % script, path="") as phone, Nested(s, size="80x24") as desk:
                self.there(s, phone, desk)
                for count in (30, 5, 0, 100):
                    self.works(s, phone)
                    self.prints(s, count)
                    phone.outside.quiet(0.1)
                    open(closed, "w").close()
                    Far.breaks(self, s)
                    self.works(s, desk)
                    self.prints(s, count)
                    os.unlink(closed)
                    self.works(s, phone)
                    self.works(s, desk)
                self.complete(s, phone, desk)

    carriers = Far.carriers

    def test_turned_while_away(self):
        """... and it was turned, or its keyboard went away, before the line was there again."""
        with Session(size="80x24") as s:
            closed, script = os.path.join(s.folder, "closed"), os.path.join(s.folder, "via")
            with open(script, "w") as f:
                f.write("[ ! -e %s ] && exec %s --stdio %s" % (closed, ATTACH, s.path))
            with Nested(s, size="47x36", options='--via "sh %s"' % script, path="") as phone:
                self.there(s, phone)
                for size in ((47, 20), (47, 36), (90, 18), (47, 36), (47, 16)):
                    self.prints(s, 25)
                    phone.outside.quiet(0.1)
                    open(closed, "w").close()
                    Far.breaks(self, s)
                    phone.outside.resize(*size)
                    phone.outside.quiet(0.05)
                    self.prints(s, 10)
                    os.unlink(closed)
                    self.works(s, phone)
                self.prints(s, 50)
                self.complete(s, phone)

    def test_own_window(self):
        """Its own window gets another size, again and again."""
        with Session(size="80x24") as s, Nested(s, size="80x24") as n:
            self.there(s, n)
            self.prints(s, 40)
            for i, size in enumerate(((80, 20), (80, 30), (60, 30), (60, 12), (100, 40), (50, 16), (80, 24))):
                n.outside.quiet(0.05)
                n.outside.resize(*size)
                self.sized(s, n)
                n.outside.quiet(0.05)
                self.prints(s, (0, 3, 30)[i % 3])
            self.prints(s, 60)
            self.complete(s, n)

    def test_other_screen(self):
        """A full-screen program runs while the size changes: the scrollback does not come again when it ends."""
        with Session(size="80x24") as s, Nested(s, size="80x24") as a, Nested(s, size="50x40") as b:
            self.there(s, a, b)
            self.prints(s, 100)
            for turn in range(4):
                s.program.said("\033[?1049h\033[H\033[Jan editor")
                self.works(s, (a, b)[turn % 2])
                if turn > 1:
                    a.outside.resize(80, 20 + turn)
                    a.outside.quiet(0.1)
                s.program.said("\033[?1049l")
                self.prints(s, 7)
            self.prints(s, 50)
            self.complete(s, a, b)

    def test_smaller_when_empty(self):
        """The session's screen gets smaller below the cursor: the rows that are gone there do not count for the next ones."""
        with Session(size="80x24") as s, Nested(s, size="80x30") as a, Nested(s, size="40x5") as b, Nested(s, size="40x24") as c:
            self.there(s, a, b, c)
            self.works(s, c)
            for n in (a, b, c):
                n.outside.quiet(0.1)
            # (all in one frame)
            s.program.print("".join("%d.\r\n" % i for i in range(1, 121)) + "\033[H\033[J")
            self.last = 120
            b.outside.quiet(0.1)
            self.works(s, b)
            first = self.last + 1
            self.prints(s, 120)
            b.outside.quiet(0.1)
            numbers = [int(i) for part in self.has(b) for i in re.findall(r"^(\d+)\.$", part, re.M)]
            self.assertEqual([i for i in numbers if i >= first], list(range(first, self.last + 1)))

    def test_cleared(self):
        """`clear` empties the session's scrollback; that of a terminal stays, and nothing comes twice."""
        with Session(size="80x24") as s, Nested(s, size="80x24") as a, Nested(s, size="50x40") as b:
            self.there(s, a, b)
            self.prints(s, 60)
            for turn in range(3):
                self.works(s, (a, b)[turn % 2])
                self.prints(s, 30)
                for n in (a, b):
                    n.outside.quiet(0.05)
                s.program.said("\033[H\033[2J\033[3J")
                self.prints(s, 45)
            for n in (a, b):
                above, on = self.has(n)
                numbers = [int(i) for i in re.findall(r"^(\d+)\.$", above, re.M)]
                self.assertEqual(numbers, sorted(set(numbers)))
                self.assertGreater(len(numbers), self.last - 4 * 40)
                self.assertNotIn("not shown here", above)


class Start(unittest.TestCase):
    def test_answers_stay_here(self):
        """What the terminal answers to the questions at the start is no input, also when it comes late or slowly."""
        with Session(size="80x24") as s:
            answers = Tty.ANSWERS
            for way in "at once", "byte by byte", "late", "with keys", "never":
                s.program.said("\033[?1004l")
                s.program.heard = b""
                t = Tty(s.path, answers=answers if way == "at once" else None)
                try:
                    if way != "at once":
                        t.reads(b"\033[c")
                    if way == "byte by byte":
                        for i in range(len(answers)):
                            os.write(t.master, answers[i : i + 1])
                            time.sleep(0.001)
                    elif way == "with keys":
                        os.write(t.master, b"ab" + answers[:30] + answers[30:] + b"cd")
                    elif way == "late":
                        t.reads(b"\033[?2004h")
                        os.write(t.master, answers)
                    t.reads(b"\033[?2004h")
                    os.write(t.master, b"key!")
                    heard = s.program.hears(b"!")
                    self.assertEqual(heard, b"abcdkey!" if way == "with keys" else b"key!", way)
                    if way == "at once":
                        self.assertIn("rgb:1111/2222/3333", s.program.said("\033]10;?\033\\").decode())
                        self.assertIn("rgb:4444/5555/6666", s.program.said("\033]11;?\033\\").decode())
                        self.assertIn(b"\033[6;20;10t", s.program.said("\033[16t"))
                    os.write(t.master, b"\x1cd")
                    t.reads()
                    self.assertEqual(t.process.returncode, 0)
                    self.assertEqual(termios.tcgetattr(t.slave), t.before)
                finally:
                    t.close()

    def test_which_terminals_show_pictures(self):
        """The first three said this on 2026-12-25; in kitty the key e asks for all that was understood."""
        good, bad = "\033_Gi=1953;OK\033\\", "\033_Gi=1953;EINVAL: could not parse number value: e=T,U=1,s=1,v=1,t=d,f=24\033\\"
        for name, shows, plain, with_e in (
            ("kitty(0.51.1)", True, good, "\033_Gi=1953,e=T,t=d,f=24,s=1,v=1,U=1;OK\033\\"), ("underterm(1.2.2)", True, good, bad),
            ("foot(1.28.0)", False, "", ""), ("knows no cells", False, good, good), ("nor the key e", False, good, bad),
        ):
            def answers(asked):
                about = [with_e if b"e=T" in q else plain for q in re.findall(rb"\033_G(.*?)\033\\", asked)]
                return "".join(["\033P>|%s\033\\" % name, *about, "\033[?62c"]).encode()

            k = Keeper(answers=answers)
            try:
                self.assertIs(json.loads(k.hello[1])["pictures"], shows, name)
            finally:
                k.close()

    def test_sized_before_the_first_picture(self):
        """The window is another one before the session's first frame came: no colour of the terminal is touched."""
        mine, its = socket.socketpair()
        t = Tty("--fd", its.fileno())
        its.close()
        try:
            t.reads(b"\033[?2004h")
            fcntl.ioctl(t.slave, termios.TIOCSWINSZ, struct.pack("<4H", 20, 60, 0, 0))
            os.killpg(t.process.pid, signal.SIGWINCH)
            t.reads(b"\033[H\033[J\033[")
            time.sleep(0.1)
            t.reads(b"")
            self.assertNotIn(b"\033]4;", t.got)
        finally:
            t.close()
            mine.close()

    def test_no_terminal(self):
        with Session(size="80x24") as s:
            r = subprocess.run([ATTACH, s.path], stdin=subprocess.DEVNULL, capture_output=True, text=True, start_new_session=True, timeout=10)
            self.assertEqual((r.returncode, r.stderr), (1, "ut-attach: this is for a terminal\n"))

    def test_no_session(self):
        env = dict(os.environ, XDG_RUNTIME_DIR="/tmp")
        r = subprocess.run([ATTACH, "nothing"], stdin=subprocess.DEVNULL, capture_output=True, text=True, start_new_session=True, env=env, timeout=10)
        self.assertEqual((r.returncode, r.stderr), (1, "ut-attach: there is no such session\n"))

    def test_terminal_goes_away(self):
        """The window is closed: ut-attach ends, the session goes on."""
        with Session(size="80x24") as s:
            t = Tty(s.path)
            t.reads(b"\033[?2004h")
            os.close(t.master)
            t.process.wait(5)
            t.master = os.open("/dev/null", os.O_RDONLY)
            t.close()
            time.sleep(0.2)
            self.assertEqual(s.state()["clients"], 0)
            self.assertIsNone(s.process.poll())


if __name__ == "__main__":
    unittest.main()
