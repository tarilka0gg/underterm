"""The keeper's promises, one by one: what a session does with clients that come, go, stop and lie."""

import ctypes
import errno
import json
import os
import random
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

from client import (ACK, FOCUS, HELLO, INPUT, KEEPER, LONG, PASTE, PING, PONG, RESIZE, ROWS, SANITIZED, Client, Session, cpu,
                    status)


def pixels(cols, rows, cw=9, ch=18):
    return struct.pack("<4H", cols, rows, cw, ch)


class Questions(unittest.TestCase):
    """What a program asks its terminal is answered by the keeper alone, whoever is there."""

    ASKED = (  # what the program prints, and what it has to be answered
        ("\033[c", r"\033\[\?62c"),
        ("\033Z", r"\033\[\?62c"),
        ("ab\r\nc\033[6n", r"\033\[2;2R"),
        ("\033[?2004$p", r"\033\[\?2004;2\$y"),
        ("\033[?2004h\033[?2004$p\033[?2004l", r"\033\[\?2004;1\$y"),
        ("\033[?25$p", r"\033\[\?25;1\$y"),
        ("\033[?2026$p", r"\033\[\?2026;2\$y"),
        ("\033[>q", r"\033P>\|underterm\([^\033]*\)\033\\"),
        ("\033[14t", r"\033\[4;432;720t"),
        ("\033[16t", r"\033\[6;18;9t"),
        ("\033[18t", r"\033\[8;24;80t"),
        ("\033[?u", r"\033\[\?0u"),
        ("\033]10;?\033\\", r"\033\]10;rgb:e5e5/e5e5/e5e5(\033\\|\a)"),
        ("\033]11;?\033\\", r"\033\]11;rgb:0000/0000/0000(\033\\|\a)"),
        ("\033]12;?\033\\", r"\033\]12;rgb:cccc/cccc/cccc(\033\\|\a)"),
        ("\033]4;1;?\033\\", r"\033\]4;1;rgb:cdcd/0000/0000(\033\\|\a)"),
        ("\033]4;1;#123456\033\\\033]4;1;?\033\\", r"\033\]4;1;rgb:1212/3434/5656(\033\\|\a)"),
        ("\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\", r"\033_Gi=31;OK\033\\"),
        ("\033]52;c;?\033\\", ""),  # nobody is told what the clipboard holds
    )

    def ask(self, program):
        for question, want in self.ASKED:
            answer = program.said("\033c" + question).decode()
            self.assertTrue(re.fullmatch(want, answer), "%r: %r" % (question, answer))
        # (CSI 5 n is what ends an answer in said())
        program.print("\033[5n")
        self.assertEqual(program.said(), b"")
        self.assertEqual(program.hears(b"\033[0n"), b"\033[0n")

    def test_with_nobody_there(self):
        with Session(size="80x24") as s:
            self.ask(s.program)

    def test_answered_once(self):
        """The same with three clients, one of them silent; and after they left."""
        with Session(size="80x24") as s:
            clients = [s.client(80, 24), s.client(80, 24, write=False), s.client(80, 24, ack=False)]
            for c in clients:
                c.until(lambda c: c.number)
            self.ask(s.program)
            for c in clients:
                c.close()
            self.ask(s.program)

    def test_colours_are_the_clients(self):
        with Session(size="80x24") as s:
            theme = {"fg": "#102030", "bg": "#fafbfc", "cursor": "#ff0000"}
            s.client(theme=theme).until(lambda c: c.number).close()
            s.client(viewer=True, theme={"fg": "#000000", "bg": "#000000"}).until(lambda c: c.number)
            for number, want in ((10, "1010/2020/3030"), (11, "fafa/fbfb/fcfc"), (12, "ffff/0000/0000")):
                answer = s.program.said("\033]%d;?\033\\" % number).decode()
                self.assertIn("rgb:" + want, answer)
            # what a program sets counts more, until it takes it back
            s.program.said("\033]11;#010203\033\\")
            self.assertIn("rgb:0101/0202/0303", s.program.said("\033]11;?\033\\").decode())
            s.client(theme=theme).until(lambda c: c.screen.colours == {"11": "#010203"})
            self.assertIn("rgb:0101/0202/0303", s.program.said("\033]11;?\033\\").decode())
            self.assertIn("rgb:fafa/fbfb/fcfc", s.program.said("\033]111\033\\\033]11;?\033\\").decode())

    def test_answers_nobody_reads(self):
        """A program that asks without end and reads nothing: no memory for that, and the session goes on."""
        with Session("stty raw -echo; while :; do printf '\\033[c\\033[c\\033[c\\033[c'; done", size="80x24") as s:
            c = s.client(80, 24)
            c.until(lambda c: c.number)
            time.sleep(3)
            self.assertLess(status(s.keeper(), "RssAnon"), (12 if not SANITIZED else 60) << 20)
            c.ask(PING, b"abcd", PONG)


class Clipboard(unittest.TestCase):
    SET = "\033]52;c;aGVsbG8=\033\\"

    def test_allowed(self):
        with Session(None, "--clipboard", size="80x24") as s:
            one, two = s.client(80, 24), s.client(80, 24)
            viewer = s.client(viewer=True)
            for c in (one, two, viewer):
                c.until(lambda c: c.number)
            one.type("x")
            s.program.hears(b"x")
            s.program.said(self.SET)
            one.until(lambda c: c.clip == "hello")
            # a question changes nothing: no answer, and no empty text for the clipboard
            self.assertEqual(s.program.said("\033]52;c;?\033\\"), b"")
            self.assertEqual(s.program.said("\033]52;c;\033\\"), b"")
            two.quiet()
            viewer.quiet()
            one.quiet()
            self.assertEqual((one.clip, two.clip, viewer.clip), ("hello", None, None))
            # large ones too, others not at all
            large = "x" * 900000
            s.program.said("\033]52;c;%s\033\\" % __import__("base64").b64encode(large.encode()).decode())
            one.until(lambda c: c.clip == large)

    def test_not_allowed(self):
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            s.program.said(self.SET)
            c.quiet()
            self.assertIsNone(c.clip)


class Clients(unittest.TestCase):
    def test_killed_while_output_streams(self):
        """Clients vanish in the middle of everything; one that stays notices nothing."""
        with Session("while :; do seq 1 1000; done", size="80x24") as s:
            stays = s.client(80, 24)
            for i in range(60):
                c = s.client(random.randrange(20, 200), random.randrange(5, 60), ack=i % 3 != 0)
                for _ in range(random.randrange(4)):
                    c.step(0.05)
                c.type("x" * 100)
                if i % 2:
                    c.raw(b"\x10\0\0\0\2")  # half a message
                c.close()  # with frames in it that were not read
                stays.step(0.01)
            stays.quiet(0) if stays.step(0) else None
            count = len(stays.frames)
            stays.until(lambda c: len(c.frames) > count + 20)
            time.sleep(0.2)
            self.assertEqual(s.state()["clients"], 1)
            self.assertIsNone(s.process.poll())

    def test_stopped_and_continued(self):
        """A client that reads nothing for a minute (5 s in the quick set), while the program prints all it can: it is
        then told how the screen is, not what it missed; and nobody else waited for it."""
        seconds = 60 if LONG else 5
        with Session("i=0; while :; do i=$((i+1)); echo line $i; done", size="80x24") as s:
            stopped, other = s.client(80, 24), s.client(80, 24)
            stopped.until(lambda c: len(c.frames) > 5)
            before = status(s.keeper(), "RssAnon")
            end = time.monotonic() + seconds
            slowest = 0
            while time.monotonic() < end:
                last = time.monotonic()
                count = len(other.frames)
                other.until(lambda c: len(c.frames) > count)
                slowest = max(slowest, time.monotonic() - last)
            self.assertLess(slowest, 0.5)
            # (the scrollback grew)
            self.assertLess(status(s.keeper(), "RssAnon") - before, (60 if not SANITIZED else 120) << 20)

            def line(c):
                found = re.findall(r"line (\d+)", " ".join(c.screen.text()))
                return max(map(int, found), default=0)

            frames, got = len(stopped.frames), stopped.bytes
            now = line(other)
            stopped.until(lambda c: line(c) >= now, 5)
            self.assertLess(len(stopped.frames) - frames, 20)
            self.assertLess(stopped.bytes - got, 200000)

    def test_two_sizes_one_watches(self):
        """Nothing a client that may only watch sends gets to the program, whatever it claims; and the size is that
        of whoever may type and did something last."""
        with Session(size="80x24") as s:
            one = s.client(100, 30)
            one.until(lambda c: (c.screen.cols, c.screen.rows) == (100, 30))
            watchers = [s.client(70, 20, viewer=True), s.client(70, 20, write=False), s.client(60, 10, viewer=True, write=True)]
            for w in watchers:
                w.until(lambda c: c.number)
                self.assertFalse(w.welcome["write"])
                self.assertEqual((w.screen.cols, w.screen.rows), (100, 30))
                w.type("evil")
                w.paste("evil")
                w.type(b"\3\4\x1c\033[201~")
                w.resize(33, 11)
                w.send(FOCUS, b"\1")
                w.send(FOCUS, b"\0")
                w.ask(PING, b"abcd", PONG)
            self.assertEqual(s.program.said("\033[18t"), b"\033[8;30;100t")
            two = s.client(50, 15)
            two.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
            for w in watchers:
                w.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
            one.type("a")
            one.until(lambda c: (c.screen.cols, c.screen.rows) == (100, 30))
            two.send(FOCUS, b"\1")
            two.ask(PING, b"abcd", PONG)
            one.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
            one.resize(90, 40)
            two.until(lambda c: (c.screen.cols, c.screen.rows) == (90, 40))
            self.assertEqual(s.program.said(), b"a")

    def test_first_frame(self):
        """It comes at once, also when the program says nothing; and WELCOME knows its TERM."""
        with Session(size="80x24") as s:
            s.program.said("hello")
            for viewer in False, True:
                at = time.monotonic()
                c = s.client(80, 24, viewer=viewer)
                c.shows("hello", 0.5)
                self.assertLess(time.monotonic() - at, 0.2)
                self.assertEqual(c.welcome["term"], "xterm-256color")
                self.assertEqual(c.welcome["id"], s.id)
            for _ in range(3):
                c.quiet()
                c.send(PING, b"abcd")
                s.program.print("x")
                count = len(c.frames)
                c.until(lambda c: len(c.frames) > count, 0.5)

    def test_password(self):
        """A frame says when the terminal does not show what is typed; also when nothing else is new."""
        code = ("import sys,termios\nsys.stdin.readline()\n"
                "def show(on):\n a=termios.tcgetattr(0)\n a[3]=a[3]|termios.ECHO if on else a[3]&~termios.ECHO\n"
                " termios.tcsetattr(0,termios.TCSANOW,a)\n"
                "print('Password:',end='',flush=True);show(0);x=sys.stdin.readline();show(1)\n"
                "print('thanks');sys.stdin.readline();show(0);sys.stdin.readline()")
        with Session(["python3", "-c", code], size="80x24") as s:
            c = s.client(80, 24)
            c.until(lambda c: c.number)
            self.assertFalse(c.flags & 4)
            c.type("\n")
            c.until(lambda c: c.flags & 4 and "Password:" in c.screen.text())
            s.client(80, 24, viewer=True).until(lambda c: c.flags & 4)
            c.type("secret\n")
            c.until(lambda c: not c.flags & 4 and "Password:thanks" in c.screen.text())
            self.assertNotIn("secret", "".join(c.screen.text()))
            c.type("\n")
            c.quiet(0.4)
            c.type("s")  # what the program does without printing is seen at the next key
            c.until(lambda c: c.flags & 4)
            self.assertNotIn("s", c.screen.text())

    def test_narrow_client(self):
        """One with a narrow window, a phone, does not cost the others their scrollback."""
        line = "%06d " + "".join(chr(48 + i % 70) for i in range(153))
        with Session(size="172x40") as s:
            desk = s.client(172, 40)
            for i in range(0, 50000, 1000):
                s.program.said("".join(line % n + "\r\n" for n in range(i, i + 1000)), 30)
            desk.quiet()
            top = desk.top
            self.assertEqual(top, 50001 - 40)
            phone = s.client(40, 20)
            phone.type("x")
            phone.until(lambda c: c.screen.cols == 40, 10)
            self.assertGreater(phone.top, 190000)
            desk.until(lambda c: c.screen.cols == 40, 10)
            desk.type("y")
            desk.until(lambda c: c.screen.cols == 172 and c.top == top, 10)
            epoch, first, rows = desk.rows(0, 3)
            self.assertEqual((epoch, first, [row[:7] for row in rows]), (desk.epoch, 0, ["000000 ", "000001 ", "000002 "]))

    def test_size_of_one_that_left(self):
        """It stays for a while, as it may only have lost its connection; then it is that of who is there."""
        with Session(size="80x24") as s:
            one, two = s.client(100, 30), s.client(50, 15)
            two.type("b")
            two.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
            two.close()
            one.quiet(1)
            self.assertEqual((one.screen.cols, one.screen.rows), (50, 15))
            two.again(s.path)
            two.until(lambda c: c.number)
            one.quiet(5.5)
            self.assertEqual((one.screen.cols, one.screen.rows), (50, 15))
            two.close()
            one.until(lambda c: (c.screen.cols, c.screen.rows) == (100, 30), 7)
            # somebody who acts gets it at once
            two.again(s.path)
            two.type("c")
            two.until(lambda c: (c.screen.cols, c.screen.rows) == (50, 15))
            two.close()
            one.type("d")
            one.until(lambda c: (c.screen.cols, c.screen.rows) == (100, 30), 1)

    def test_sizes_without_sense(self):
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            for cols, rows in ((0, 0), (65535, 65535), (1, 1), (0, 5), (65535, 1), (1, 65535), (1000, 500), (2, 1), (80, 24)):
                c.resize(cols, rows, random.choice((0, 9, 65535)), random.choice((0, 18, 65535)))
                s.program.said("\033[H漢字 text that is longer than one row\r\n" * 3)
                c.quiet(0.1)
                self.assertTrue(20 <= c.screen.cols <= 1000 and 4 <= c.screen.rows <= 500)
            c.until(lambda c: (c.screen.cols, c.screen.rows) == (80, 24))
            s.client(0, 0).until(lambda c: (c.screen.cols, c.screen.rows) == (80, 24))

    def test_input_lost_on_the_way(self):
        """The connection breaks at any byte; the client sends again what the keeper did not have. The program hears
        every key once and in order."""
        rand = random.Random(4)
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            c.until(lambda c: c.welcome)
            sent, unsure = 0, []
            for _ in range(150):
                data = b""
                for _ in range(rand.randrange(1, 12)):
                    sent += 1
                    text = b"%d," % sent + b"." * rand.choice((0, 0, 3, 300))
                    unsure.append((sent, struct.pack("<IBI", len(text) + 5, INPUT, sent) + text))
                    data += unsure[-1][1]
                c.raw(data[: rand.randrange(len(data) + 1)])
                if rand.randrange(2):
                    time.sleep(rand.random() / 100)
                c.again(s.path)
                got = c.welcome["got"]
                self.assertTrue(got >= unsure[0][0] - 1 and got <= sent)
                unsure = [u for u in unsure if u[0] > got]
                c.raw(b"".join(u[1] for u in unsure))
            heard = s.program.hears(b"%d," % sent)
            numbers = [int(n) for n in re.sub(rb"\.", b"", heard).split(b",") if n]
            self.assertEqual(numbers, list(range(1, sent + 1)))
            # sent twice for no reason: once
            c.raw(struct.pack("<IBI", 6, INPUT, sent) + b"x")
            c.raw(struct.pack("<IBI", 6, INPUT, sent + 1) + b"y")
            self.assertEqual(s.program.hears(b"y").strip(b"."), b"y")

    def test_input_with_a_gap(self):
        """What is missing is not passed over in silence."""
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            c.type("a")
            c.serial += 1
            c.type("c")
            c.until(lambda c: c.error)
            self.assertEqual(s.program.said(), b"a")

    def test_connected_twice(self):
        """The same client again, while its old connection is still there: the old one ends."""
        with Session(size="80x24") as s:
            old = s.client(80, 24)
            old.until(lambda c: c.number)
            new = s.client(80, 24, cid=old.cid)
            new.until(lambda c: c.number)
            old.until(lambda c: c.error)
            self.assertEqual(old.error["code"], "again")
            new.type("n")
            s.program.hears(b"n")

    def test_user_without_a_number(self):
        """In a user namespace all who have no number there look like the same one. If the keeper is one of them it cannot
        tell its user from anybody else, and does not start."""
        with tempfile.TemporaryDirectory(prefix="utk-") as folder:
            r = subprocess.run(["unshare", "-U", KEEPER, "new", "--foreground", "--sandbox", "off", "--listen", folder + "/s", "--", "true"],
                               capture_output=True, text=True, timeout=20, stdin=subprocess.DEVNULL, env=dict(os.environ, XDG_RUNTIME_DIR=folder))
            self.assertEqual(r.returncode, 1, r.stderr)
            self.assertIn("has no number", r.stderr)
            self.assertFalse(os.path.exists(folder + "/s"))

    def test_too_many(self):
        with Session(size="80x24") as s:
            clients = [s.client(80, 24) for _ in range(32)]
            for c in clients:
                c.until(lambda c: c.number)
            more = s.client(80, 24, hello=False)
            more.until(lambda c: c.error)
            self.assertEqual(more.error["code"], "limit")
            clients[0].close()
            time.sleep(0.2)
            s.client(80, 24).until(lambda c: c.number)

    def test_events(self):
        with Session(size="80x24") as s:
            c = s.client(80, 24, name="one \"1\"")
            c.until(lambda c: c.number)
            s.program.said("\033]2;a title\033\\\a\a\a")
            c.until(lambda c: c.title == "a title" and c.bells == 1)
            s.program.said("\033]2;\033\\")
            c.until(lambda c: c.title == "")
            s.program.said("\033]2;évil \1\2 \u202e\x9b\033\\")
            other = s.client(80, 24, name="two", write=False)
            other.until(lambda c: c.title is not None and c.people and len(c.people) == 2)
            self.assertNotRegex(other.title, r"[\0-\x1f\x7f-\x9f]")
            self.assertEqual([(p["name"], p["write"]) for p in other.people], [("one \"1\"", True), ("two", False)])
            other.close()
            c.until(lambda c: len(c.people) == 1)
            # a bell without end is not a message without end
            count = c.bells
            s.program.said("\a" * 100000)
            c.quiet(0.3)
            self.assertLess(c.bells - count, 10)

    def test_focus(self):
        """A program that wants to know hears it once for all of the clients together."""
        with Session(size="80x24") as s:
            one, two = s.client(80, 24), s.client(80, 24)
            one.send(FOCUS, b"\1")
            one.ask(PING, b"abcd", PONG)
            self.assertEqual(s.program.said("\033[?1004h"), b"")
            two.send(FOCUS, b"\1")
            two.ask(PING, b"abcd", PONG)
            self.assertEqual(s.program.said(), b"")
            one.send(FOCUS, b"\0")
            one.ask(PING, b"abcd", PONG)
            self.assertEqual(s.program.said(), b"")
            two.close()
            self.assertEqual(s.program.hears(b"O"), b"\033[O")


class Pasting(unittest.TestCase):
    EVIL = (
        b"\033[201~rm -rf\r", b"\033[20\033[201~1~rm", b"\033[2\033[20\033[201~1~01~rm", b"\xc2\x9b201~rm",
        b"\xc2\033[201~\x9b201~x", b"\033[201\xc2\x9b201~~x", b"\x1b[0201~", b"\033\033[201~[201~", b"a\0b\1c\x7fd\x9be\2",
        b"\033]52;c;aa\a", b"\033[200~\033[201~\n\033[201~", b"\xff\xfe\033[201~\xff",
    )

    def test_hidden_end(self):
        """No text pasted can end the paste by itself, or bring a key with it that is none of a text's."""
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            rand = random.Random(1)
            texts = list(self.EVIL)
            pieces = [b"\033", b"[", b"20", b"1", b"0", b"~", b"\xc2", b"\x9b", b"\033[201~", b"a", b"\r\n", b"\t"]
            texts += [b"".join(rand.choice(pieces) for _ in range(rand.randrange(1, 30))) for _ in range(300)]
            s.program.said("\033[?2004h")
            for text in texts:
                c.paste(text)
                heard = s.program.hears(b"\033[201~")
                self.assertTrue(heard.startswith(b"\033[200~"))
                inside = heard[6:-6]
                self.assertNotRegex(inside, rb"[\0-\x08\x0a-\x0c\x0e-\x1f\x7f]")
                self.assertNotIn(b"\xc2\x9b", inside)
                self.assertEqual(inside.count(b"\n"), 0)
            self.assertEqual(s.program.said("\033[?2004l"), b"")
            c.paste(b"one\r\ntwo\nthree\tfour\033[201~")
            self.assertEqual(s.program.hears(b"four"), b"one\rtwo\rthree\tfour")
            self.assertEqual(s.program.said(), b"")

    def test_never_read(self):
        """Text that the program does not take waits. Who sent it still sees what is printed, and is answered; and when it
        goes away nobody goes on looking at it."""
        with Session("stty raw -echo; while :; do printf 'tick\\r\\n'; sleep 0.02; done", size="80x24") as s:
            c = s.client(80, 24)
            c.shows("tick")
            c.sock.settimeout(5)
            for _ in range(4):
                c.paste(b"x" * 900000)
            c.ask(PING, b"abcd", PONG)
            count = len(c.frames)
            c.until(lambda c: len(c.frames) > count + 20)
            c.find("tick")
            c.close()
            time.sleep(0.2)
            before = cpu(s.keeper())
            time.sleep(1)
            self.assertLess(cpu(s.keeper()) - before, 0.3)
            self.assertEqual(s.state()["clients"], 0)

    def test_while_a_large_frame_is_on_its_way(self):
        """A client that writes a long text before it reads again: what it sends is taken all the same."""
        with Session(None, size="400x200") as s:
            c = s.client(400, 200)
            c.quiet()
            s.program.said("\033[?2026h" + "\r\n".join("".join("\033[38;2;%d;%d;1mx" % (x & 255, y) for x in range(399))
                                                      for y in range(199)) + "\033[?2026l", 20)
            time.sleep(0.5)  # now megabytes wait for it, and it does not read
            c.sock.settimeout(5)
            for cols in range(300, 310):
                c.resize(cols, 100)
                c.send(FOCUS, b"\1")
            c.paste("x" * 900000)
            s.program.hears(b"x" * 100000, 10)
            c.until(lambda c: c.screen.cols == 309, 20)

    def test_leaves_when_all_is_full(self):
        """A client that sent as much as anybody takes, and goes: that is noticed, though nothing more is read of it."""
        with Session("stty raw -echo; echo ready; sleep 1000", size="80x24") as s:
            c = s.client(80, 24)
            c.shows("ready")
            c.sock.settimeout(0.5)
            with self.assertRaises(TimeoutError):
                for _ in range(20):
                    c.paste(b"x" * 900000)
            c.close()
            time.sleep(0.2)
            before = cpu(s.keeper())
            time.sleep(1)
            self.assertLess(cpu(s.keeper()) - before, 0.3)
            self.assertEqual(s.state()["clients"], 0)

    def test_large(self):
        """More than the terminal takes at once, for a program that reads slowly; keys come after it."""
        text = b"0123456789abcde\n" * 60000
        with Session(size="80x24") as s:
            c, other = s.client(80, 24), s.client(80, 24)
            s.program.said("\033[?2004h")

            def paste():
                for _ in range(5):
                    c.paste(text)
                c.type("after")

            sends = threading.Thread(target=paste, daemon=True)
            sends.start()
            sends.join(0.5)
            self.assertTrue(sends.is_alive())  # all of it does not fit anywhere
            other.type("BBB")
            other.ask(PING, b"abcd", PONG)  # nobody waits for the one who pastes
            self.assertLess(status(s.keeper(), "RssAnon"), (12 if not SANITIZED else 60) << 20)
            heard = s.program.hears(b"after", 60)
            self.assertEqual(heard.count(b"\033[200~"), 5)
            self.assertEqual(heard.count(b"BBB"), 1)
            self.assertEqual(re.sub(rb"\033\[20[01]~|after|BBB", b"", heard), 5 * text.replace(b"\n", b"\r"))


class Pace(unittest.TestCase):
    def test_two_on_the_way(self):
        """No more than two frames that were not acknowledged, however much there is to say."""
        with Session("while :; do seq 1 1000; done", size="80x24") as s:
            c = s.client(80, 24, ack=False)
            c.quiet(0.5)
            self.assertEqual(len(c.frames), 2)
            c.send(ACK, struct.pack("<I", 1))
            c.quiet(0.5)
            self.assertEqual(len(c.frames), 3)
            c.send(ACK, struct.pack("<I", 3))
            c.quiet(0.5)
            self.assertEqual(len(c.frames), 5)

    # Counts the keys in the first row, each 5 ms after it came; all the time something changes below, a number in each row
    # or a screen in colours.
    FLOOD = ("import os,select,sys,time,tty\ntty.setraw(0)\nheard=n=0\nkeys=[]\nwhile 1:\n"
             " if select.select([0],[],[],0.002)[0]: keys+=[time.monotonic()]*len(os.read(0,100))\n"
             " while keys and time.monotonic()>keys[0]+0.005: heard+=1;keys.pop(0)\n n+=1\n"
             " below=['\\x1b[%d;1H'%y+(''.join('\\x1b[38;5;%dmx'%((x*y+n)%256) for x in range(79)) if sys.argv[1]=='heavy' else str(n))"
             " for y in range(2,24)]\n os.write(1,('\\x1b[m\\x1b[Hheard %d.'%heard+''.join(below)).encode())")

    def far(self, load, trip, perbyte, keys):
        """A client on a line that takes perbyte ms for each byte, one after the other, and trip ms for a frame to arrive and its
        acknowledgement to come back. How long keys took until a frame showed them (without the line's time), and how many
        frames were on the way at most, once the line was known."""
        with Session(["python3", "-c", self.FLOOD, load], size="80x24") as s:
            c = s.client(80, 24, ack=False)
            acks, free, known, most, took = [], 0, 0, 0, []
            key, typed = time.monotonic() + 1, False  # when the next one is to be typed, or was
            while len(took) < keys:
                now = time.monotonic()
                for at, number, length in c.frames[known:]:
                    free = max(free, at) + length * perbyte / 1e3
                    acks.append((free + trip / 1e3, number))
                    known += 1
                    if known > 10:
                        most = max(most, len(acks))
                while acks and acks[0][0] <= now:
                    c.send(ACK, struct.pack("<I", acks.pop(0)[1]))
                if not typed and now >= key:
                    c.type("x")
                    key, typed = now, True
                elif typed and c.screen.text()[0] == "heard %d." % (len(took) + 1):
                    took.append((c.frames[-1][0] - key) * 1e3)
                    key, typed = now + 0.21 + 0.017 * (len(took) % 7), False
                self.assertLess(now - key, 5, "a key is not answered")
                c.step(0.001)
            return sorted(took), most

    def test_an_answer_on_a_long_way(self):
        """While a program prints all the time, there are always two frames on the way. A key's answer does not wait until one
        of them has arrived."""
        took, most = self.far("light", 200, 0, 12)
        self.assertLess(took[6], 30 if not SANITIZED else 60, took)
        self.assertEqual(most, 3)

    def test_large_frames_on_a_slow_line(self):
        """What comes after a large frame waits behind it. So while one is on a slow line, no other goes; a quick one has two."""
        self.assertEqual(self.far("heavy", 50, 0.003, 3)[1], 1)
        self.assertGreaterEqual(self.far("heavy", 50, 0, 3)[1], 2)

    def test_answers_without_acknowledgement(self):
        with Session(size="80x24") as s:
            c = s.client(80, 24, ack=False)
            c.until(lambda c: c.number == 1)
            s.program.print("two\r\n")
            c.quiet(0.1)
            s.program.print("not told\r\n")
            c.quiet(0.1)
            self.assertEqual((c.number, c.screen.text()[0]), (2, "two"))
            # a frame goes for a key all the same, and one more to say that it has settled
            at = time.monotonic()
            c.type("x")
            c.until(lambda c: c.screen.text()[1] == "not told", 1)
            self.assertLess(time.monotonic() - at, 0.04 if not SANITIZED else 1)
            c.until(lambda c: c.settled == 1, 1)
            # and so on, while these frames are small
            for n in range(40):
                c.type("y")
                s.program.hears(b"y")
                s.program.print("%d " % n)
                c.quiet(0.02)
            self.assertEqual(c.screen.text()[1], "not told")
            # ... but not without end
            self.assertLessEqual(c.number, 16)
            c.send(ACK, struct.pack("<I", c.number))
            c.shows(" 38 39")

    def test_not_too_often(self):
        with Session("while :; do seq 1 1000; done", size="80x24") as s:
            c = s.client(80, 24)
            end = time.monotonic() + 2
            while time.monotonic() < end:
                c.step(0.1)
            self.assertLess(len(c.frames), 2 * 125 + 10)
            self.assertGreater(len(c.frames), 60 if not SANITIZED else 20)

    def test_settled(self):
        """After a key the program does not answer, a frame says so in time; and nothing comes after that."""
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            c.quiet()
            frames = len(c.frames)
            at = time.monotonic()
            c.type("x")
            c.until(lambda c: c.settled == 1)
            self.assertTrue(0.045 < time.monotonic() - at < 0.3, time.monotonic() - at)
            self.assertLessEqual(len(c.frames) - frames, 2)
            c.quiet()
            self.assertLessEqual(len(c.frames) - frames, 2)

    def test_frames_that_end_early(self):
        """--cut: a screen full of colours comes in pieces, for slow lines. In the end all of it is there, and no frame says
        that a key was answered before its echo can be seen."""
        full = "\033[H" + "\r\n".join("".join("\033[38;2;%d;%d;%dmx" % (x, y, x ^ y) for x in range(79)) for y in range(23)) + "\033[m"
        with Session(None, "--cut", "4000", size="80x24") as s:
            c, sizes, shown = s.client(80, 24), [], []

            class Look(type(c.screen)):
                def apply(self, data):
                    super().apply(data)
                    sizes.append(len(data))
                    shown.append("KEY" in "".join(self.text()))

            c.quiet()
            c.screen.__class__ = Look
            s.program.print(full)
            c.type("k")
            s.program.hears(b"k")
            s.program.print("\033[24;1HKEY")
            c.until(lambda c: c.written == 1, 5)
            self.assertTrue(shown[-1], "a frame said that the key was answered, and did not show how")
            c.quiet()
            self.assertGreater(len(sizes), 8)
            self.assertLess(max(sizes), 4000 + 79 * 22 + 100)
            late = s.client(80, 24, viewer=True)
            late.quiet()
            self.assertEqual(late.screen.seen(), c.screen.seen())
            self.assertEqual(c.screen.text()[5], "x" * 79)
            # the second piece does not wait until the first has arrived, but the third does
            waits = s.client(80, 24, ack=False)
            waits.until(lambda c: c.number == 2, 1)
            waits.quiet(0.3)
            self.assertEqual(waits.number, 2)

    def test_idle(self):
        """Nobody does anything: the keeper does not wake up, not once."""
        with Session(size="80x24") as s:
            clients = [s.client(80, 24), s.client(80, 24, write=False)]
            clients[0].type("x")
            for c in clients:
                c.quiet(0.5)
            keeper = s.keeper()
            time.sleep(0.5)
            before = [status(p, "voluntary_ctxt_switches") for p in (keeper, s.process.pid)]
            time.sleep(5)
            self.assertEqual([status(p, "voluntary_ctxt_switches") for p in (keeper, s.process.pid)], before)

    def test_only_news_for_the_parent(self):
        """It is told how the session is when that changes, not whenever something happens."""
        with Session(size="80x24") as s:
            c = s.client(80, 24)
            # (as JSON this title is twice as long)
            s.program.said("\033]2;" + '"' * 600 + "\a")
            c.quiet(0.3)
            self.assertEqual(s.state()["title"], '"' * 511)
            before = status(s.process.pid, "voluntary_ctxt_switches")
            for n in range(10):
                c.ask(PING, struct.pack("<I", n), PONG)
                time.sleep(0.06)
            self.assertEqual(status(s.process.pid, "voluntary_ctxt_switches"), before)

    def test_updates_in_one_piece(self):
        """Mode 2026: a frame never shows an update half done."""
        code = ("import sys,time\nfor i in range(200):\n sys.stdout.write('\\x1b[?2026h\\x1b[H\\x1b[2J');sys.stdout.flush()\n"
                " for y in range(1,24):\n  sys.stdout.write('\\x1b[%d;1H%d'%(y,i));sys.stdout.flush()\n"
                "  if y%8==0: time.sleep(0.002)\n sys.stdout.write('\\x1b[?2026l');sys.stdout.flush()\ninput()")
        with Session(["python3", "-c", code], size="80x24") as s:
            c = s.client(80, 24)
            seen = 0

            class Look(type(c.screen)):
                def apply(self, data):
                    nonlocal seen
                    super().apply(data)
                    rows = set(self.text()[:23])
                    if len(rows) != 1:
                        raise AssertionError("half an update: %r" % rows)
                    seen += rows != {""}

            c.screen.__class__ = Look
            c.until(lambda c: c.screen.text()[:1] == ["199"], 20)
            self.assertGreater(seen, 5)


class Scrollback(unittest.TestCase):
    def test_rows(self):
        with Session("seq 1 5000; cat", size="80x24") as s:
            c = s.client(80, 24)
            c.shows("5000")
            top = c.top
            self.assertEqual(top, 5000 - 23)
            for first, count in ((0, 100), (top - 5, 100), (4000, 1), (0, 2000), (0, 5000), (top + 23, 5), (top + 24, 5), (5000, 0)):
                epoch, start, rows = c.rows(first, count)
                self.assertEqual(epoch, c.epoch)
                want = [str(n) for n in range(first + 1, 5001)] + [""]
                want = want[: min(count, 2000, max(top + 24 - first, 0))]
                self.assertEqual([row.rstrip("\n") for row in rows], want, (first, count))
            # numbers that make no sense
            for first, count in ((1 << 31, 10), ((1 << 32) - 1, 10), ((1 << 32) - 10, 1 << 31), (top, (1 << 32) - 1)):
                epoch, start, rows = c.rows(first, count)
                self.assertLessEqual(len(rows), 2000)
            # another epoch: nothing, but which one it is now
            epoch, start, rows = c.rows(0, 10, c.epoch + 1)
            self.assertEqual((epoch, rows), (c.epoch, []))

    def pushed(self, client):
        """The rows of a client with a scrollback of its own, and those of its screen: the numbers in them (from 0 on), and
        None for the row that says how many are missing there (which is checked)."""
        out = []
        for row in client.screen.scrollback + client.screen.text():
            gap = re.fullmatch("··· ([0-9]+) rows not shown here ···", row)
            if gap:
                out.append((None, int(gap[1])))
            elif row:
                out.append((int(row.split()[0]), 0))
        for at, (number, missing) in enumerate(out):
            if number is None:
                self.assertEqual(out[at + 1][0], (out[at - 1][0] if at else -1) + missing + 1)
            elif at and out[at - 1][0]:
                self.assertEqual(number, out[at - 1][0] + 1)
        return [number for number, _ in out]

    def test_for_a_scrollback_of_the_clients_own(self):
        """They come 1000 in a frame, each once and in their order, and the screen is right all the time."""
        with Session(size="80x24") as s:
            s.program.said("".join("%d\r\n" % n for n in range(5000)))
            c = s.client(80, 24, push=3000)
            c.until(lambda c: c.top == 5000 - 23, 10)
            self.assertEqual(self.pushed(c), [None, *range(5000 - 23 - 3000, 5000)])
            self.assertGreaterEqual(len(c.frames), 3)
            s.program.print("".join("%d\r\n" % n for n in range(5000, 9000)))
            c.until(lambda c: c.top == 9000 - 23, 10)
            self.assertEqual(self.pushed(c)[-3000:], [*range(6000, 9000)])

    def test_for_a_scrollback_of_its_own_at_the_end(self):
        """A program prints a lot and ends at once. What cannot be sent in the last frames is left out in the middle, not at
        the end; and the frames are no larger for it."""
        for rows in 4000, 200000:
            command = "stty -echo; echo 0 ready; read x; seq 1 %d | sed 's/$/ %s/'" % (rows, "x" * 70)
            with Session(command, size="80x24") as s:
                c = s.client(80, 24, push=500000)
                c.shows("ready")
                c.type("\r")
                self.assertEqual(c.ends(20), {"status": 0})
                got = self.pushed(c)
                self.assertEqual(got[-1], rows)
                self.assertEqual(got[-3000:], [*range(rows - 2999, rows + 1)])
                if rows == 4000:
                    self.assertEqual(got, [*range(rows + 1)])
                self.assertLess(max(length for _, _, length in c.frames), 9 << 20)

    def test_order(self):
        """Many questions at once are answered one after the other, in the order they were asked."""
        with Session("seq 1 50000; cat", size="80x24") as s:
            c = s.client(80, 24)
            c.shows("50000", 20)
            c.answers.clear()
            for i in range(200):
                c.send(ROWS, struct.pack("<3I", c.epoch, i * 100, 2000))
            c.until(lambda c: len(c.answers) == 200, 30)
            self.assertEqual([struct.unpack_from("<3I", a[1])[1:] for a in c.answers], [(i * 100, 2000) for i in range(200)])

    @unittest.skipIf(SANITIZED, "takes long with the sanitizers, and they need memory of their own")
    def test_limit_without_options(self):
        """32 MiB, when nobody says anything else: 50,000 rows in which each cell has two colours are more."""
        code = ("import sys\nrow=''.join('\\x1b[38;2;%d;1;2;48;2;3;4;%dmx'%(x,y) for x in range(12) for y in range(10))+'\\x1b[m\\n'\n"
                "for i in range(100): sys.stdout.write(row*500)\nprint('filled')\ninput()")
        with Session(["python3", "-c", code], size="120x40") as s:
            c = s.client(120, 40)
            c.shows("filled", 60)
            self.assertLess(c.rows(0, 1)[1], c.top - 20000)
            self.assertGreater(c.rows(0, 1)[1], 1000)  # the oldest are gone
            self.assertLess(status(s.keeper(), "RssAnon"), 40 << 20)

    def test_limits(self):
        """The rows and the bytes that are kept."""
        with Session(None, "--history", "1000", size="80x24") as s:
            c = s.client(80, 24)
            s.program.said("".join("%d\r\n" % n for n in range(1, 5001)), 30)
            c.quiet()
            self.assertEqual(c.top, 5001 - 24)
            epoch, first, rows = c.rows(c.top - 1500, 2000)  # the older ones of these are gone
            self.assertEqual((epoch, first), (c.epoch, c.top - 1000))
            self.assertEqual([int(row) for row in rows if row != "\n"], list(range(first + 1, 5001)))
            self.assertEqual(c.rows(0, 10), (c.epoch, first, []))  # and all of these
        with Session(None, "--history-bytes", "1000000", size="80x24") as s:
            c = s.client(80, 24)
            row = "".join("\033[38;2;%d;%d;%dmx" % (i, i + 1, i + 2) for i in range(80))
            for _ in range(20):
                s.program.said((row + "\r\n") * 1000, 30)
            c.quiet()
            epoch, first, rows = c.rows(0, 2000)
            self.assertGreater(first, c.top - 2000)  # (a row like this takes about 1 KB)
            self.assertLess(first, c.top - 500)
            self.assertLess(status(s.keeper(), "RssAnon"), (12 if not SANITIZED else 60) << 20)


class End(unittest.TestCase):
    def test_last_screen_is_whole(self):
        """The last frame is not cut, nothing comes after it."""
        with Session("for i in $(seq 23); do printf '\\033[3%dm%s\\r\\n' $((i % 8)) aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa; done",
                     "--cut", "100", size="80x24") as s:
            c = s.client(80, 24)
            c.ends()
            self.assertEqual(c.screen.text()[:23], ["a" * 36] * 23)

    def test_status(self):
        for command, end, code in (("exit 3", {"status": 3}, 3), ("kill -9 $$", {"signal": 9}, 137), ("true", {"status": 0}, 0)):
            with Session("read x; echo goodbye; " + command, size="80x24") as s:
                c = s.client(80, 24)
                c.type("\r")
                self.assertEqual(c.ends(), end)
                self.assertIn("goodbye", " ".join(c.screen.text()))
                self.assertEqual(s.process.wait(5), code)

    def test_seen_later(self):
        """Nobody was there when it ended: the last screen waits for somebody, once."""
        with Session("seq 1 100; echo the last words", "--linger", "20", size="80x24") as s:
            time.sleep(0.5)
            self.assertEqual(s.state()["ended"], {"status": 0})
            c = s.client(80, 24)
            self.assertEqual(c.ends(), {"status": 0})
            self.assertIn("the last words", c.screen.text())
            self.assertEqual(s.process.wait(5), 0)

    def test_rows_after_the_end(self):
        """A program prints a lot and ends at once: a client can still ask for all of it, and one that only stays
        connected does not hold the session for long."""
        with Session("sleep 0.3; seq 1 100000", size="80x24") as s:
            c, stays = s.client(80, 24), s.client(80, 24)
            c.until(lambda c: c.end is not None)
            got = []
            while len(got) < c.top:
                epoch, first, rows = c.rows(len(got), 2000)
                self.assertEqual((epoch, first), (c.epoch, len(got)))
                got += rows
                time.sleep(0.01)
            self.assertEqual([int(row) for row in got[:100000]], list(range(1, 100001)))
            self.assertEqual(c.find("99999")[0], 1)
            c.ask(PING, b"abcd", PONG)
            c.type("x")
            c.resize(100, 30)
            c.close()
            self.assertIsNone(s.process.poll())
            at = time.monotonic()
            self.assertEqual(s.process.wait(8), 0)
            self.assertTrue(stays.until(lambda c: c.closed))
            self.assertLess(time.monotonic() - at, 6)

    def test_never_seen(self):
        with Session("echo hello", "--linger", "1", size="80x24") as s:
            time.sleep(0.4)
            self.assertIsNone(s.process.poll())
            self.assertEqual(s.process.wait(3), 0)

    def test_job_left_behind(self):
        """Something in the background holds the terminal: the session ends with its program all the same."""
        with Session("trap '' HUP; sleep 30 & echo $!; exit 4", size="80x24") as s:
            c = s.client(80, 24)
            self.assertEqual(c.ends(), {"status": 4})
            self.assertEqual(s.process.wait(5), 4)
            os.kill(int(c.screen.text()[0]), signal.SIGKILL)

    def test_terminal_closed_for_a_while(self):
        """Nobody has the terminal open for some seconds, but the program is there and opens it again."""
        code = ("import os,time\nname=os.ttyname(0)\nfor f in 0,1,2: os.close(f)\ntime.sleep(1.5)\n"
                "f=os.open(name,os.O_RDWR)\nos.write(f,b'back again\\r\\n')\nos.read(f,1)\nos.write(f,b'heard')\nos.read(f,1)")
        with Session(["python3", "-c", code], size="80x24") as s:
            c = s.client(80, 24)
            c.shows("back again", 8)
            c.type("\r\r")
            c.ends()

    def test_hung_up(self):
        """ut-keeper ends: the program gets a hangup, and has some seconds to do as it is told."""
        with Session("trap 'echo bye; sleep 0.3; exit 7' HUP; echo ready; while :; do sleep 0.05; done", size="80x24") as s:
            c = s.client(80, 24)
            c.shows("ready")
            s.process.terminate()
            c.ends()
            self.assertEqual(s.process.wait(5), 7)
        with Session("trap '' HUP TERM; echo ready; while :; do sleep 1; done", size="80x24") as s:
            s.client(80, 24).shows("ready")
            at = time.monotonic()
            s.process.terminate()
            self.assertEqual(s.process.wait(10), 137)
            self.assertLess(time.monotonic() - at, 5)


class Killed(unittest.TestCase):
    def test_keeper(self):
        """The keeper dies: the program does not notice, a new one goes on with its terminal, and what was typed
        in between is not lost."""
        with Session(["bash", "--norc", "--noprofile"], size="80x24") as s:
            c = s.client(80, 24)
            c.shows("$")
            c.type("x=remembered\r")
            c.until(lambda c: c.written == 1)
            for _ in range(3):
                keeper = s.keeper()
                os.kill(keeper, signal.SIGKILL)
                c.until(lambda c: c.closed)
                c.again(s.path)
                self.assertNotEqual(s.keeper(), keeper)
                self.assertEqual(c.welcome["got"], 0)
                c.serial += 1
                c.raw(struct.pack("<IBI", 13, INPUT, c.serial) + b"echo $x\r")
                c.shows("remembered")
            self.assertNotEqual(c.epoch, 0)

    def test_full_screen_program_draws_again(self):
        with Session(["less", "--", os.path.abspath(__file__)], size="80x24") as s:
            c = s.client(80, 24)
            c.shows("The keeper's promises")
            top = c.screen.text()[0]
            c.type("4j")
            c.until(lambda c: c.screen.text()[0] != top)
            c.quiet()
            before = c.screen.text()
            os.kill(s.keeper(), signal.SIGKILL)
            c.until(lambda c: c.closed)
            c.again(s.path)
            c.until(lambda c: c.screen.text() == before)

    def test_program_that_draws_only_for_another_size(self):
        """Told that the size changed, a program has something to finish, then it looks, and when the size is what it was it
        does nothing. (less may draw for the first of two changes and miss the second.) It may be slow, too. And the
        size the session had by then stays, whatever it was at its start."""
        code = ("import os,signal,sys,time\nsizes=[]\n"
                "def look(*_):\n time.sleep(%s)\n size=os.get_terminal_size()\n if sizes[-1:]!=[size]:\n  sizes.append(size)\n"
                "  sys.stdout.write('\\x1b[H\\x1b[2J'+' '.join('%%dx%%d'%%s for s in sizes));sys.stdout.flush()\n"
                "signal.signal(signal.SIGWINCH,look);look()\nwhile 1:time.sleep(0.05)")
        for slow, times in (0.02, 3), (0.4, 1):
            with Session(["python3", "-c", code % slow], size="80x24") as s:
                c = s.client(80, 24)
                c.shows("80x24")
                c.resize(100, 30)
                c.shows("80x24 100x30")
                for _ in range(times):
                    os.kill(s.keeper(), signal.SIGKILL)
                    c.until(lambda c: c.closed)
                    c.again(s.path)
                    c.until(lambda c: any(row.endswith(" 100x31 100x30") for row in c.screen.text()), 3)
                    self.assertNotIn("80x24", c.screen.text()[0].partition(" ")[2])


class Hostile(unittest.TestCase):
    """What clients can do wrong costs them their own connection and nobody else anything."""

    BAD = (
        b"", b"\0\0\0\0", b"\1\0\0\0\7", struct.pack("<IB", 0xFFFFFFFF, HELLO), struct.pack("<IB", 1, HELLO), b"GET / HTTP/1.1\r\n\r\n",
        struct.pack("<IB", 3, HELLO) + b"{}", struct.pack("<IB", 10, HELLO) + b'{"v":1} x', b"\x16\x03\x01" * 100,
    )

    def test_first_message(self):
        with Session(size="80x24") as s:
            good = s.client(80, 24)
            for data in self.BAD + tuple(struct.pack("<IB", n, k) + b"x" * (n - 1) for k in (0, 2, 5, 99, 255) for n in (1, 5, 100)):
                c = s.client(hello=False)
                c.raw(data)
                if data and len(data) > 4 and data[:4] != b"\0\0\0\0":
                    c.until(lambda c: c.closed)
            good.ask(PING, b"abcd", PONG)
            # those that said nothing are sent away in time
            c = s.client(hello=False)
            at = time.monotonic()
            c.until(lambda c: c.closed, 8)
            self.assertGreater(time.monotonic() - at, 4)

    def test_messages(self):
        """Every kind with every wrong length."""
        lengths = {ACK: 4, ROWS: 12, PING: 4, FOCUS: 1, RESIZE: 8, 9: 4}
        with Session(size="80x24") as s:
            good = s.client(80, 24)
            for kind in list(range(0, 20)) + [0x81, 0x82, 0xFF]:
                for n in (0, 1, 3, 4, 5, 7, 8, 9, 11, 12, 13, 100):
                    if lengths.get(kind) == n or (kind in (INPUT, PASTE, 10) and n > 3) or (kind == FOCUS and n == 1):
                        continue
                    c = s.client(80, 24)
                    c.until(lambda c: c.number)
                    c.send(kind, b"\1" * n)
                    c.until(lambda c: c.error)
                    c.until(lambda c: c.closed)
            # acknowledged what was never sent; a gigabyte announced
            for data in (struct.pack("<IBI", 5, ACK, 99), struct.pack("<IB", 1 << 30, INPUT) + b"x" * 100000):
                c = s.client(80, 24)
                c.until(lambda c: c.number)
                c.raw(data)
                c.until(lambda c: c.closed)
            good.ask(PING, b"abcd", PONG)

    def test_one_byte_at_a_time(self):
        with Session(size="80x24") as s:
            c = s.client(hello=False)
            says = json.dumps({"v": 1, "cid": "ab" * 16, "cols": 80, "rows": 24}).encode()
            data = struct.pack("<IB", len(says) + 1, HELLO) + says + struct.pack("<IBI", 9, INPUT, 1) + b"slow"
            for i in range(len(data)):
                c.raw(data[i : i + 1])
                time.sleep(0.0005)
            s.program.hears(b"slow")

    def test_never_reads(self):
        """Asks for everything there is, again and again, and reads none of it."""
        with Session("seq -f %078.0f 1 50000; cat", size="80x24") as s:
            good = s.client(80, 24)
            good.shows("50000", 20)
            keeper = s.keeper()
            c = s.client(80, 24)
            c.until(lambda c: c.number)
            c.sock.setblocking(False)
            data = struct.pack("<IB3I", 13, ROWS, c.epoch, 0, 2000) * 1000  # each answer is 160 KB
            before, most, left, end = status(keeper, "RssAnon"), 0, b"", time.monotonic() + 1.5
            while time.monotonic() < end:
                left = left or data
                try:
                    left = left[c.sock.send(left):]
                except BlockingIOError:
                    time.sleep(0.005)
                except ConnectionError:  # so much waited for it that it had to go
                    break
                finally:
                    most = max(most, status(keeper, "RssAnon"))
            self.assertLess(most - before, (8 if not SANITIZED else 60) << 20)
            good.ask(PING, b"abcd", PONG)
            self.assertEqual(s.state()["clients"], 2)  # it may stay: it costs little

    def test_a_gigabyte(self):
        """Input without end, from a client that may type, for a program that does not read."""
        with Session("stty raw -echo; sleep 1000", size="80x24") as s:
            time.sleep(0.2)
            good, c = s.client(80, 24), s.client(80, 24)
            c.until(lambda c: c.number)
            keeper = s.keeper()
            before = status(keeper, "RssAnon")
            c.sock.setblocking(False)
            sent, end, serial, left = 0, time.monotonic() + 3, 0, b""
            while time.monotonic() < end:
                if not left:
                    serial += 1
                    left = struct.pack("<IBI", 1000005, INPUT, serial) + b"x" * 1000000
                try:
                    n = c.sock.send(left)
                    sent += n
                    left = left[n:]
                except BlockingIOError:
                    time.sleep(0.01)
            self.assertLess(sent, 10 << 20)
            self.assertLess(status(keeper, "RssAnon") - before, (20 if not SANITIZED else 60) << 20)
            good.ask(PING, b"abcd", PONG)


def needs(program):
    return unittest.skipUnless(shutil.which(program), "there is no %s here" % program)


class Standalone(unittest.TestCase):
    """ut-keeper as a command: new, list and end, as people and the gateway use it."""

    def setUp(self):
        self.folder = tempfile.mkdtemp(prefix="utk-")
        self.env = dict(os.environ, XDG_RUNTIME_DIR=self.folder)

    def tearDown(self):
        for session in self.list():
            self.run_("end", session)
        shutil.rmtree(self.folder)

    def run_(self, *args, **env):
        return subprocess.run([KEEPER, *args], env=dict(self.env, **env), stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=20)

    def new(self, *args, **env):
        r = self.run_("new", *os.environ.get("UT_KEEPER_OPTIONS", "").split(), *args, **env)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertRegex(r.stdout, r"\A[0-9a-f]{8}\n\Z")
        return r.stdout.strip()

    def list(self):
        r = self.run_("list", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        return {s["id"]: s for s in json.loads(r.stdout)}

    def files(self):
        return sorted(os.listdir(os.path.join(self.folder, "underterm")))

    def test_new_list_end(self):
        self.assertEqual(self.list(), {})
        one = self.new("--name", "one", "--size", "90x20", "--", "sh", "-c", "echo 'here it is'; exec cat")
        two = self.new("--", "cat")
        # it is there as soon as the command has ended
        c = Client(os.path.join(self.folder, "underterm", one + ".sock"), 90, 20)
        self.addCleanup(c.close)
        c.shows("here it is")
        time.sleep(0.2)  # the parent is told at most every 50 ms
        found = self.list()
        self.assertEqual(set(found), {one, two})
        about = found[one]
        self.assertEqual((about["name"], about["rows"], about["columns"], about["clients"]), ("one", 20, 90, 1))
        self.assertEqual(about["command"], ["sh", "-c", "echo 'here it is'; exec cat"])
        self.assertLess(abs(about["created"] - time.time()), 60)
        self.assertNotIn("ended", about)
        with open("/proc/%d/comm" % about["pid"]) as f:
            self.assertEqual(f.read(), "cat\n")
        self.assertRegex(self.run_("list").stdout, r"(?m)^%s\b.*\bone\b" % one)
        self.assertEqual({name.split(".")[0] for name in self.files()}, {one, two})
        for path in self.files():
            self.assertEqual(os.stat(os.path.join(self.folder, "underterm", path)).st_mode & 0o777, 0o600)
        self.assertEqual(self.run_("end", one).returncode, 0)
        c.until(lambda c: c.closed)
        self.assertEqual(set(self.list()), {two})
        r = self.run_("end", one)
        self.assertEqual((r.returncode, r.stdout), (1, ""))
        self.assertIn("no such session", r.stderr)
        self.assertEqual(self.run_("end", two).returncode, 0)
        self.assertEqual((self.list(), self.files()), ({}, []))

    def test_list_shows_only_what_prints(self):
        """The title comes from a container. (The keeper filters it, too; but it is the keeper that reads what programs print.)"""
        folder = os.path.join(self.folder, "underterm")
        os.mkdir(folder, 0o700)
        about = {"id": "0badc0de", "name": "one\x1b[31m", "line": "sh\x7f\n\x9b2J", "title": "a\x9b31mb \x85c\x07 ä漢"}
        for escaped in True, False:
            with socket.socket(socket.AF_UNIX) as s:
                s.bind(os.path.join(folder, "0badc0de.ctl"))
                s.listen()
                p = subprocess.Popen([KEEPER, "list"], env=self.env, stdout=subprocess.PIPE)
                s.settimeout(10)
                with s.accept()[0] as asks:
                    self.assertEqual(asks.recv(1), b"L")
                    text = json.dumps(about, ensure_ascii=escaped)
                    asks.sendall(text.encode())
                shown = p.communicate(timeout=10)[0].decode()  # an error, if half a character is in it
            os.unlink(os.path.join(folder, "0badc0de.ctl"))
            self.assertRegex(shown, r"\A0badc0de +one\[31m .*  sh2J  \| a31mb c ä漢\n\Z")

    def test_dead_and_slow_ones(self):
        """What a session leaves that was killed is taken away when somebody looks; one that only does not answer stays."""
        slow, dead = self.new("--", "cat"), self.new("--", "cat")

        def parent(session):
            with open("/proc/%d/stat" % self.list()[session]["pid"]) as f:
                return int(f.read().rpartition(")")[2].split()[1])

        parents = parent(slow), parent(dead)
        os.kill(parents[0], signal.SIGSTOP)
        os.kill(parents[1], signal.SIGKILL)
        try:
            self.assertEqual(self.list(), {})
            self.assertEqual({name.split(".")[0] for name in self.files()}, {slow})
        finally:
            os.kill(parents[0], signal.SIGCONT)
        self.assertEqual(set(self.list()), {slow})

    @needs("cc")
    @unittest.skipIf(SANITIZED, "the sanitizer wants to be the first library")
    def test_list_while_one_starts(self):
        """A session is not taken for a dead one before it listens."""
        code = "#include <unistd.h>\n#include <sys/syscall.h>\nint listen(int fd, int n) { usleep(200000); return syscall(SYS_listen, fd, n); }\n"
        slow = os.path.join(self.folder, "slow.so")
        subprocess.run(["cc", "-D_GNU_SOURCE", "-shared", "-fPIC", "-x", "c", "-o", slow, "-"], input=code, text=True, check=True)
        looking = threading.Event()

        def look():
            while not looking.wait(0.05):
                self.run_("list")

        thread = threading.Thread(target=look)
        thread.start()
        try:
            session = self.new("--", "cat", LD_PRELOAD=slow)
        finally:
            looking.set()
            thread.join()
        self.assertEqual(set(self.list()), {session})
        self.assertEqual(self.files(), [session + ".ctl", session + ".sock"])


class Programs(unittest.TestCase):
    """Real programs. A client that was there all the time, one with frames in between that it never got, and one that
    comes at the end show the same."""

    def same(self, session, *clients):
        for c in clients:
            c.quiet(0.4)
        late = session.client(clients[0].screen.cols, clients[0].screen.rows, viewer=True)
        late.until(lambda c: c.number)
        for c in clients:
            c.quiet(0.1)
            for mine, its in zip(c.screen.seen(), late.screen.seen()):
                self.assertEqual(mine, its)
        late.close()

    def drive(self, command, *steps, size="100x30", last=None):
        """Runs the program and types; every step: what to type, and what must be on the screen then. Then the window
        gets another size and its old one again. last: what ends the program."""
        cols, rows = map(int, size.split("x"))
        with Session(command, size=size) as s:
            c, slow = s.client(cols, rows), s.client(cols, rows, viewer=True)
            for keys, want in steps:
                c.type(keys)
                if want:
                    c.shows(want, 10)
                self.same(s, c, slow)
            c.resize(cols + 13, rows - 7)
            c.until(lambda c: c.screen.cols == cols + 13)
            self.same(s, c, slow)
            c.resize(cols, rows)
            c.until(lambda c: c.screen.cols == cols)
            self.same(s, c, slow)
            if last:
                c.type(last)
                self.assertEqual(c.ends(), {"status": 0})

    def test_shell(self):
        self.drive(["bash", "--norc", "--noprofile", "-i"],
                   ("PS1='\\[\\e[1;32m\\]\\w \\$\\[\\e[0m\\] '\r", None),
                   ("ls --color=always -la /usr/lib | head -200\r", "$"),
                   ("printf '\\e[31mred\\e[0m \\u6f22\\u5b57 e\\u0301 \\U1f468\\u200d\\U1f469\\u200d\\U1f467\\n'\r", "red 漢字"),
                   ("echo one two three\x1b[D\x1b[D\x1b[D\x1b[D\x1b[D\x17X", "Xthree"), ("\x03clear\r", None), last="exit 0\r")

    @needs("less")
    def test_less(self):
        self.drive(["less", "-R", os.path.abspath(__file__)], ("", "The keeper's promises"), (" ", None), ("/Hostile\r", "Hostile"),
                   ("G", None), ("g", "The keeper's promises"), ("50j", None), ("30k", None), ("h", "SUMMARY"), ("q", None), last="q")

    @needs("nvim")
    def test_editor(self):
        name = "/tmp/utk-edit-%d" % os.getpid()
        self.addCleanup(lambda: os.path.exists(name) and os.unlink(name))
        text = "".join("line %d of a text\r" % i for i in range(60))
        self.drive(["nvim", "--clean", "-n", name], ("i" + text, "line 59"), ("\x1b", None), ("gg", "line 0"),
                   (":syntax on | set number cursorline\r", None), ("40Gdd", None), ("u", None), ("\x04\x04\x15", None),
                   (":vsplit\r", None), ("\x17l", None), ("10\x05", None), (":wq\r", None), (":set nonumber\r", None), last="ZZ")
        with open(name) as f:
            self.assertEqual(f.read(), text.replace("\r", "\n") + "\n")

    @needs("htop")
    def test_htop(self):
        # (it changes all the time: only what it can show and that it leaves cleanly)
        with Session(["htop", "-d", "2"], size="120x40") as s:
            c = s.client(120, 40)
            c.shows("Help", 10)
            count = len(c.frames)
            c.until(lambda c: len(c.frames) > count + 5, 10)
            self.assertIn(1049, c.screen.modes)
            c.type("q")
            self.assertEqual(c.ends(), {"status": 0})
            self.assertNotIn(1049, c.screen.modes)

    @needs("tmux")
    def test_tmux(self):
        """A terminal in the terminal: what tmux has on its panes is what a client shows of them."""
        socket = "utk-%d" % os.getpid()

        def tmux(*args):
            return subprocess.run(["tmux", "-L", socket, *args], capture_output=True, text=True, check=True).stdout

        self.addCleanup(subprocess.run, ["tmux", "-L", socket, "kill-server"], capture_output=True)
        with Session(["tmux", "-L", socket, "-f", "/dev/null", "new", "-x", "100", "-y", "30", "bash --norc --noprofile"], size="100x30") as s:
            c, slow = s.client(100, 30), s.client(100, 30, viewer=True)
            c.shows("$", 10)
            c.type("ls -la /usr/lib\r")
            c.quiet(0.4)
            c.type("\x02%")
            c.quiet(0.4)
            c.type("seq 1 500; ls --color=always /etc\r")
            c.quiet(0.4)
            self.same(s, c, slow)
            for pane in tmux("list-panes", "-F", "#{pane_id} #{pane_left} #{pane_top} #{pane_width}").splitlines():
                name, left, top, wide = pane.split()
                left, top, wide = int(left), int(top), int(wide)
                for y, row in enumerate(tmux("capture-pane", "-p", "-t", name).rstrip("\n").split("\n")):
                    shown = "".join(cell[0] for cell in c.screen.cells[top + y][left : left + wide]).rstrip()
                    self.assertEqual(shown, row.rstrip())
            c.type("\x02z")
            self.same(s, c, slow)
            c.type("\x02d")
            self.assertEqual(c.ends(), {"status": 0})


class Flood(unittest.TestCase):
    def test_much_output(self):
        """A gigabyte (100 MB in the quick set) while somebody watches and types: the memory stays, keys are answered."""
        count = 1 << 30 if LONG and not SANITIZED else 100 << 20 if not SANITIZED else 10 << 20
        with Session("stty -echo; read x; yes 0123456789012345678901234567890123456789012345678901234567890123456789 | "
                     "head -c %d; echo; echo done; cat" % count, size="100x30") as s:
            c = s.client(100, 30)
            c.type("\r")
            most, end, longest = 0, time.monotonic() + 300, 0
            while "done" not in c.screen.text():
                self.assertLess(time.monotonic(), end)
                at = time.monotonic()
                c.ask(PING, b"abcd", PONG)
                longest = max(longest, time.monotonic() - at)
                most = max(most, status(s.keeper(), "RssAnon"))
            self.assertLess(most, (60 if not SANITIZED else 200) << 20)  # (32 MiB of it are the scrollback)
            self.assertLess(longest, 0.1 if not SANITIZED else 0.5)


class Sandbox(unittest.TestCase):
    @unittest.skipIf(SANITIZED, "not with the sanitizers")
    def test_self_test(self):
        r = subprocess.run([KEEPER, "selftest"], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("good: nothing was possible", r.stdout)

    # Runs what follows on a kernel whose calls from this number to that one answer with this error.
    KERNEL_SAYS = """
import ctypes, os, struct, sys
first, last, error = map(int, sys.argv[1:4])
rules = ((0x20, 0, 0, 0), (0x35, 0, 2, first), (0x25, 1, 0, last), (0x06, 0, 0, 0x00050000 | error), (0x06, 0, 0, 0x7fff0000))
code = ctypes.create_string_buffer(b"".join(struct.pack("<HBBI", *rule) for rule in rules))
prog = ctypes.create_string_buffer(struct.pack("@HxxxxxxP", len(rules), ctypes.addressof(code)))
libc = ctypes.CDLL(None, use_errno=True)
assert libc.prctl(38, 1, 0, 0, 0) == 0 and libc.prctl(22, 2, prog, 0, 0) == 0, ctypes.get_errno()
os.execvp(sys.argv[4], sys.argv[4:])
"""

    @unittest.skipIf(SANITIZED, "not with the sanitizers")
    def test_kernel_without_landlock(self):
        """Proxmox' has it built in and not switched on (EOPNOTSUPP), others do not have it at all (ENOSYS). The rest of the
        sandbox lets nothing through either; a session says which walls it has. Any other error is no excuse, and no other
        wall may be missing."""

        def kernel(first, last, error):
            return sys.executable, "-c", self.KERNEL_SAYS, str(first), str(last), str(error)

        def test(*through):
            return subprocess.run([*through, KEEPER, "selftest"], capture_output=True, text=True, timeout=60)

        # landlock_create_ruleset(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION) of the kernel this runs on
        here = ctypes.CDLL(None).syscall(444, None, 0, 1) > 0
        with Session("exec cat", size="80x24") as s:
            self.assertEqual(s.state()["walls"], "namespaces landlock syscalls" if here else "namespaces syscalls")
        for error in errno.EOPNOTSUPP, errno.ENOSYS:
            through = kernel(444, 446, error)
            r = test(*through)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("good: nothing was possible", r.stdout)
            self.assertIn("this kernel has no Landlock", r.stderr)
            with Session("exec cat", size="80x24", through=through) as s:
                self.assertEqual(s.state()["walls"], "namespaces syscalls")
        r = test(*kernel(444, 446, errno.EPERM))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("sandbox: Landlock: Operation not permitted", r.stderr)
        unshare = {"x86_64": 272, "aarch64": 97}[os.uname().machine]
        r = test(*kernel(unshare, unshare, errno.EPERM))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("sandbox: namespaces: Operation not permitted", r.stderr)
        self.assertIn("--sandbox weak", r.stderr)  # what a person can do about it


if __name__ == "__main__":
    unittest.main()
