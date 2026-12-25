"""Clients that ask for more than their share: whoever only watches a session must not be able to hold up those who work
in it. (Every client is somebody who was let in; but one of them can be a program gone wrong, or a guest.)"""

import struct
import threading
import time
import unittest

from client import FIND, FOCUS, FOUND, PICTURE, ROWS, SANITIZED, Session, status

ROW = "the quick brown fox jumps over the lazy dog, again and again and again, until the row is nearly full of words"
FULL = "seq 1 100000 | sed 's/$/ %s/'; echo filled; exec cat" % ROW


def message(kind, payload):
    return struct.pack("<IB", len(payload) + 1, kind) + payload


def find(number, text, case=0):
    return message(FIND, struct.pack("<IB", number, case) + text)


class Flood(threading.Thread):
    """Sends the same again and again, as fast as it is taken, and throws away what comes."""

    def __init__(self, client, data):
        super().__init__(daemon=True)
        self.client, self.data, self.on, self.got = client, data * max(1, 60000 // len(data)), True, 0
        self.start()

    def run(self):
        sock, at = self.client.sock, 0
        sock.setblocking(False)
        while self.on:
            idle = True
            try:
                at = (at + sock.send(self.data[at:])) % len(self.data)
                idle = False
            except BlockingIOError:
                pass
            try:
                self.got += len(sock.recv(1 << 20))
                idle = False
            except BlockingIOError:
                pass
            if idle:
                time.sleep(0.0005)

    def end(self):
        self.on = False
        self.join(5)


class Hostile(unittest.TestCase):
    #: ms that a key of the owner may take while others flood; without them it is about 1
    MOST = 400 if SANITIZED else 60

    def keys(self, owner, count=15):
        """ms from a key to the frame that shows it, each."""
        out = []
        for _ in range(count):
            at, before = time.monotonic(), sum(row.count("x") for row in owner.screen.text())
            owner.type("x")
            owner.until(lambda c: sum(row.count("x") for row in c.screen.text()) > before, 3, "a key does not show")
            out.append((time.monotonic() - at) * 1e3)
            time.sleep(0.02)
        return sorted(out)

    def held_up(self, watchers, data):
        with Session(FULL, size="120x40") as s:
            owner = s.client(120, 40)
            owner.shows("filled", 30)
            owner.quiet(0.3)
            floods = []
            for _ in range(watchers):
                c = s.client(120, 40, viewer=True, write=False)
                c.until(lambda c: c.number)
                floods.append(Flood(c, data(c)))
            time.sleep(0.3)
            took = self.keys(owner)
            for flood in floods:
                flood.end()
            self.assertTrue(all(flood.got for flood in floods), "one was never served: %s" % [flood.got for flood in floods])
            print("\n  %d watchers: a key shows after %.1f ms, at worst %.1f" % (watchers, took[len(took) // 2], took[-1]))
            self.assertLess(took[-1], self.MOST)
            self.assertLess(status(s.state()["keeper"], "RssAnon"), 400 << 20)

    def test_searches(self):
        self.held_up(3, lambda c: find(1, b"no such text anywhere"))

    def test_searches_with_many_hits(self):
        self.held_up(3, lambda c: find(1, b"q"))

    def test_rows(self):
        self.held_up(8, lambda c: message(ROWS, struct.pack("<3I", c.epoch, max(0, c.top - 2000), 2000)))

    def test_rows_of_a_very_wide_window(self):
        """An answer is limited in cells too, or one alone would take 40 ms. Who asks goes on where it ended."""
        with Session("head -c 5000000 /dev/zero | tr '\\0' x | fold -w 1000; echo; echo filled; exec cat", size="1000x50") as s:
            c = s.client(1000, 50)
            c.shows("filled", 30)
            c.quiet(0.3)
            epoch, first, rows = c.rows(1000, 2000)
            self.assertEqual((epoch, first), (c.epoch, 1000))
            self.assertTrue(300 <= len(rows) <= 500, len(rows))
            got = list(rows)
            while len(got) < 2000:
                epoch, first, rows = c.rows(1000 + len(got), 2000 - len(got))
                self.assertEqual((epoch, first), (c.epoch, 1000 + len(got)))
                got += rows
            self.assertEqual({row.rstrip("\n") for row in got}, {"x" * 1000})

    def test_all_at_once(self):
        self.held_up(8, lambda c: find(1, b"quick brown cat") + message(ROWS, struct.pack("<3I", c.epoch, 0, 2000)) +
                     message(FOCUS, b"\1") + message(PICTURE, struct.pack("<I", 7)))

    def test_each_search_is_answered_in_its_order(self):
        """A page asks again with every letter that is typed. The last answer is the whole one."""
        with Session(FULL, size="120x40") as s:
            c = s.client(120, 40)
            c.shows("filled", 30)
            c.quiet(0.3)
            c.answers.clear()
            text = b"99999 the quick"
            c.raw(b"".join(find(n, text[:n]) for n in range(1, len(text) + 1)))
            c.until(lambda c: len(c.answers) == len(text), 20)
            heads = [struct.unpack_from("<II", payload) for kind, payload in c.answers if kind == FOUND]
            self.assertEqual([number for number, total in heads], list(range(1, len(text) + 1)))
            self.assertEqual(heads[-1][1], 1)
            row, col, cells = struct.unpack_from("<IHH", c.answers[-1][1], 8)
            self.assertEqual((c.rows(row, 1)[2][0][col:col + cells]), "99999 the quick")
            self.assertEqual(c.find("the QUICK brown")[0], c.find("the quick brown")[0])

    def test_a_search_while_the_program_prints(self):
        """The rows move on under a search that is cut into pieces: each is looked at once all the same."""
        with Session("seq 1 60000 | sed 's/$/ needle/'; echo filled; read x; seq 1 60000 | sed 's/$/ straw/'; exec cat",
                     size="120x40") as s:
            c = s.client(120, 40)
            c.shows("filled", 30)
            c.quiet(0.3)
            before = c.find("needle")[0]
            c.type("\n")
            totals = [c.find("needle")[0] for _ in range(20)]
            self.assertGreater(before, 50000)
            self.assertEqual(set(totals), {before})

    def test_a_search_goes_with_its_client(self):
        with Session(FULL, size="120x40") as s:
            c = s.client(120, 40)
            c.shows("filled", 30)
            for _ in range(20):
                w = s.client(120, 40, viewer=True, write=False)
                w.until(lambda c: c.number)
                w.raw(find(1, b"nowhere"))
                w.close()
            self.assertEqual(c.find("filled")[0], 1)

    def test_text_that_is_too_long(self):
        with Session("exec cat", size="80x24") as s:
            c = s.client(80, 24)
            self.assertEqual(c.find("x" * 1000)[0], 0)
            c.raw(find(1, b"x" * 1001))
            c.until(lambda c: c.closed)
            self.assertIn("too long", c.error["error"])


if __name__ == "__main__":
    unittest.main()
