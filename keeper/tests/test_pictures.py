"""Pictures (kitty's graphics protocol): what a program is answered, what a client sees and gets."""

import base64
import os
import re
import struct
import unittest
import zlib

from client import KPICTURE, PICTURE, PLACEHOLDER, SANITIZED, Session, cpu, status

HERE = os.path.dirname(os.path.abspath(__file__))


def table():
    """The marks that count rows and columns: {character: number}, from 1."""
    with open(os.path.join(HERE, "..", "..", "rowcolumn_diacritics_helpers.c")) as f:
        text = f.read()
    out = {}
    for cases, start, first in re.findall(r"((?:\tcase 0x[0-9a-f]+:\n)+)\t\treturn code - (0x[0-9a-f]+) \+ (\d+);", text):
        for code in re.findall(r"0x[0-9a-f]+", cases):
            out[chr(int(code, 16))] = int(code, 16) - int(start, 16) + int(first)
    return out


NUMBER = table()
MARK = {number: char for char, number in NUMBER.items()}


def kitty(keys, data=b"", chunk=4096):
    """One command, or several when the data is longer than a chunk."""
    text = base64.standard_b64encode(data).decode()
    if len(text) <= chunk:
        return "\033_G%s;%s\033\\" % (keys, text)
    parts = [text[at : at + chunk] for at in range(0, len(text), chunk)]
    out = "\033_G%s,m=1;%s\033\\" % (keys, parts[0])
    out += "".join("\033_Gm=1;%s\033\\" % part for part in parts[1:-1])
    return out + "\033_Gm=0;%s\033\\" % parts[-1]


def png(width, height, seed=0):
    def part(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = b"".join(b"\0" + bytes((x * 3 + y * 5 + seed + c * 80) & 255 for x in range(width) for c in range(3))
                    for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + part(b"IDAT", zlib.compress(rows)) + part(b"IEND", b""))


def seen(client):
    """The picture cells a client shows: {(row, column): (picture's number, row in it, column in it)}, all from 1."""
    out = {}
    for y, row in enumerate(client.screen.cells, 1):
        for x, (text, looks, _) in enumerate(row, 1):
            if text[:1] != PLACEHOLDER:
                continue
            r, g, b = map(int, re.fullmatch(r"38;2;(\d+);(\d+);(\d+).*", looks).groups())
            down, right, high = (NUMBER[mark] for mark in text[1:4])
            out[y, x] = (high - 1 << 24 | r << 16 | g << 8 | b, down, right)
    return out


def block(cells):
    """Of cells that show all of one picture: (its number, top, left, rows, columns)."""
    (top, left), (bottom, right) = min(cells), max(cells)
    number = cells[top, left][0]
    want = {(y, x): (number, y - top + 1, x - left + 1) for y in range(top, bottom + 1) for x in range(left, right + 1)}
    if cells != want:
        raise AssertionError("not one whole picture: %r" % cells)
    return number, top, left, bottom - top + 1, right - left + 1


def picture(client, number):
    """The answer to PICTURE: (cols, rows, (x, y, w, h), (width, height), format, zlib, data), or None; client.fit: 0 as
    large as fits, 1 stretched, 2 its own size."""
    data = client.ask(PICTURE, struct.pack("<I", number), KPICTURE)
    assert data[:4] == struct.pack("<I", number)
    if len(data) == 4:
        return None
    cols, rows, x, y, w, h, width, height, form, packed, client.fit = struct.unpack_from("<8H2BH", data, 4)
    return cols, rows, (x, y, w, h), (width, height), form, packed, data[24:]


class Pictures(unittest.TestCase):
    """With cells of 9x18 pixels."""

    def setUp(self):
        self.session = Session(None, size="80x24")
        self.addCleanup(self.session.__exit__)
        self.program = self.session.program
        self.client = self.session.client(80, 24)
        self.client.until(lambda c: c.number)

    def said(self, text):
        return self.program.said(text).decode()

    def cells(self):
        self.client.quiet(0.1)
        return seen(self.client)

    def test_question(self):
        self.assertEqual(self.said("\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\"), "\033_Gi=31;OK\033\\")
        self.assertEqual(self.said("\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAA\033\\")[:16], "\033_Gi=31;ENODATA:")
        # nothing was kept
        self.assertIn("ENOENT", self.said("\033_Gi=31,a=p\033\\"))

    def test_question_what_is_there(self):
        self.assertEqual(self.said("\033_Gi=5,a=q,e=T,C=1,U=1,z=-3,P=4,H=2,f=100\033\\"),
                         "\033_Gi=5,e=T,f=100,C=1,U=1,z=-3;OK\033\\")
        self.assertEqual(self.said("\033_Gi=5,a=q,e=f,c=1,r=2\033\\"), "\033_Gi=5;OK\033\\")

    def test_png(self):
        data = png(100, 50)
        answer = self.said("ab" + kitty("a=T,f=100,i=7", data) + "cd")
        self.assertEqual(answer, "\033_Gi=7;OK\033\\")
        number, top, left, rows, cols = block(self.cells())
        self.assertEqual((top, left, rows, cols), (1, 3, 3, 12))  # 100/9, 50/18
        self.assertEqual(picture(self.client, number), (12, 3, (0, 0, 100, 50), (100, 50), 0, 0, data))
        # the cursor is after the last cell of the last row
        self.assertEqual(self.client.screen.text()[2][14 * 1 + 0:][-2:], "cd")

    def test_chunks(self):
        data = png(90, 90, 3)
        self.assertEqual(self.said(kitty("a=T,f=100,i=7,c=4,r=2", data, 400)), "\033_Gi=7;OK\033\\")
        number, *_, rows, cols = block(self.cells())
        self.assertEqual((rows, cols), (2, 4))
        self.assertEqual(picture(self.client, number)[6], data)
        # pieces that end inside a group of base64 digits
        text = base64.b64encode(data).decode()
        out = "\033_Ga=T,f=100,i=8,m=1;%s\033\\" % text[:401]
        for at in range(401, len(text), 401):
            out += "\033_Gm=%d;%s\033\\" % (at + 401 < len(text), text[at : at + 401])
        self.assertEqual(self.said("\033[10H" + out), "\033_Gi=8;OK\033\\")
        self.assertEqual([p[6] for p in (picture(self.client, n) for n in {c[0] for c in self.cells().values()})],
                         [data] * 2)

    def test_nothing_shown_before_all_came(self):
        text = base64.b64encode(png(90, 90)).decode()
        self.said("\033_Ga=T,f=100,i=7,m=1;%s\033\\" % text[:400])
        self.assertEqual(self.cells(), {})
        # it goes to where the cursor is at the end
        self.assertEqual(self.said("\033[5;5H\033_Gm=0;%s\033\\" % text[400:]), "\033_Gi=7;OK\033\\")
        self.assertEqual(block(self.cells())[1:3], (5, 5))

    def test_raw(self):
        rgb, rgba = os.urandom(20 * 20 * 3), os.urandom(20 * 20 * 4)
        self.assertEqual(self.said(kitty("a=T,f=24,s=20,v=20,i=1", rgb)), "\033_Gi=1;OK\033\\")
        number = block(self.cells())[0]
        self.assertEqual(picture(self.client, number), (3, 2, (0, 0, 20, 20), (20, 20), 1, 0, rgb))
        self.assertEqual(self.said("\033[H\033[2J" + kitty("a=T,s=20,v=20,i=2", rgba)), "\033_Gi=2;OK\033\\")
        number = block(self.cells())[0]
        self.assertEqual(picture(self.client, number)[4:], (2, 0, rgba))
        packed = zlib.compress(rgba)
        self.assertEqual(self.said("\033[H\033[2J" + kitty("a=T,o=z,s=20,v=20,i=3", packed)), "\033_Gi=3;OK\033\\")
        number = block(self.cells())[0]
        self.assertEqual(picture(self.client, number)[4:], (2, 1, packed))
        # more than it takes: the rest is no part of it
        self.assertEqual(self.said("\033[H\033[2J" + kitty("a=T,f=24,s=2,v=2,i=4", b"x" * 100)), "\033_Gi=4;OK\033\\")
        self.assertEqual(picture(self.client, block(self.cells())[0])[6], b"x" * 12)

    def test_put(self):
        data = png(60, 40)
        self.assertEqual(self.said(kitty("a=t,f=100,i=9", data)), "\033_Gi=9;OK\033\\")
        self.assertEqual(self.cells(), {})
        self.assertEqual(self.said("\033_Ga=p,i=9,p=3,x=10,y=20,w=30,h=10,c=5\033\\"), "\033_Gi=9,p=3;OK\033\\")
        number, *_, rows, cols = block(self.cells())
        self.assertEqual((rows, cols), (1, 5))  # 5 columns are 45 pixels: 1.5 times 30, and 15 of 10
        self.assertEqual(picture(self.client, number)[:4], (5, 1, (10, 20, 30, 10), (60, 40)))
        # the same placement again, elsewhere: it is not there twice, and the same picture
        self.said("\033[10;10H\033_Ga=p,i=9,p=3,x=10,y=20,w=30,h=10,c=5\033\\")
        self.assertEqual(block(self.cells())[:3], (number, 10, 10))
        # the same without a name: one more
        self.said("\033[15;10H\033_Ga=p,i=9,x=10,y=20,w=30,h=10,c=5\033\\")
        self.assertEqual(len(self.cells()), 10)
        self.assertIn("ENOENT", self.said("\033_Ga=p,i=10\033\\"))
        # no cursor movement
        self.said("\033[20;1H\033_Ga=p,i=9,C=1\033\\!")
        self.client.quiet(0.1)
        self.assertTrue(self.client.screen.text()[19].startswith("!"))

    def test_fit(self):
        """Who says how many columns and rows wants the picture stretched over them; who says one of them does not."""
        self.said(kitty("a=t,q=2,f=100,i=9", png(60, 40)))
        numbers = []
        for keys, size, fit in (("c=5,r=4", (5, 4), 1), ("c=5", (5, 2), 0), ("r=4", (12, 4), 0), ("", (7, 3), 2)):
            self.said("\033[H\033[2J\033_Ga=p,q=2,i=9%s\033\\" % (keys and "," + keys))
            number = block(self.cells())[0]
            self.assertEqual((picture(self.client, number)[:2], self.client.fit), (size, fit), keys)
            numbers.append(number)
        # the same cells, but written by the program: another picture, that is not stretched
        self.said("\033[H\033[2J\033_Ga=p,q=2,U=1,i=9,c=5,r=4\033\\\033[38;5;9m" + PLACEHOLDER + "\033[m")
        number = self.cells()[1, 1][0]
        self.assertEqual((picture(self.client, number)[:2], self.client.fit), ((5, 4), 0))
        self.assertNotIn(number, numbers)

    def test_written_cells(self):
        """U=1: the program writes the cells itself, and leaves out what follows from the cell before."""
        data = png(90, 90)
        answer = self.said(kitty("a=T,U=1,c=10,r=5,f=100,q=1,i=%d" % 0x010203, data))
        self.assertEqual(answer, "")
        self.assertEqual(self.cells(), {})
        head = "\033[38;2;1;2;3m"
        full = head + "".join(PLACEHOLDER + MARK[2] + MARK[x] for x in range(1, 11)) + "\033[39m\r\n"
        short = head + PLACEHOLDER + MARK[3] + PLACEHOLDER * 9 + "\033[39m\r\n"
        part = head + PLACEHOLDER + MARK[4] + MARK[5] + (PLACEHOLDER + MARK[4]) * 3 + "\033[39m\r\n"
        self.said(full + short + part)
        cells = self.cells()
        numbers = {cell[0] for cell in cells.values()}
        self.assertEqual(len(numbers), 1)
        number = numbers.pop()
        want = {(1, x): (number, 2, x) for x in range(1, 11)}
        want.update({(2, x): (number, 3, x) for x in range(1, 11)})
        want.update({(3, x): (number, 4, x + 4) for x in range(1, 5)})
        self.assertEqual(cells, want)
        self.assertEqual(picture(self.client, number), (10, 5, (0, 0, 90, 90), (90, 90), 0, 0, data))
        # outside the picture, or of none: blank
        self.said("\033[H\033[2J" + head + PLACEHOLDER + MARK[6] + MARK[1] + "\033[38;2;9;9;9m" + PLACEHOLDER + "\033[m.")
        self.assertEqual(self.cells(), {})
        self.assertEqual(self.client.screen.text()[0], "  .")

    def test_written_cells_first_or_after(self):
        """The cells may be there before the picture; another picture under the same id is another number."""
        head = "\033[38;5;42m"
        self.said(head + PLACEHOLDER * 2 + "\033[m")
        self.assertEqual(self.cells(), {})
        first, second = png(9, 18, 1), png(9, 18, 2)
        self.said(kitty("a=T,U=1,q=2,c=2,r=1,f=100,i=42", first))
        one, *_, cols = block(self.cells())
        self.assertEqual(cols, 2)
        self.assertEqual(picture(self.client, one)[6], first)
        self.said(kitty("a=T,U=1,q=2,c=2,r=1,f=100,i=42", second))
        two = block(self.cells())[0]
        self.assertNotEqual(one, two)
        self.assertEqual(picture(self.client, two)[6], second)
        self.assertIsNone(picture(self.client, one))

    def test_high_ids(self):
        """An id of more than 24 bits: its highest byte is the third mark."""
        number = 0xab010203
        self.said(kitty("a=T,U=1,q=2,c=1,r=1,f=100,i=%d" % number, png(9, 18)))
        self.said("\033[38;2;1;2;3m" + PLACEHOLDER + MARK[1] + MARK[1] + MARK[0xab + 1] + "\033[m")
        self.assertEqual(len(self.cells()), 1)
        self.said("\r\033[38;2;1;2;3m" + PLACEHOLDER + MARK[1] + MARK[1] + MARK[0xac + 1] + "\033[m")
        self.assertEqual(len(self.cells()), 0)

    def test_numbers(self):
        """I=: the terminal chooses the id, and says it."""
        answer = self.said(kitty("a=T,f=100,I=5", png(9, 18)))
        first = int(re.fullmatch(r"\033_Gi=(\d+),I=5;OK\033\\", answer)[1])
        answer = self.said(kitty("a=t,f=100,I=5", png(9, 18, 1)))
        second = int(re.fullmatch(r"\033_Gi=(\d+),I=5;OK\033\\", answer)[1])
        self.assertNotEqual(first, second)
        # a put by the number means the newest
        self.assertEqual(self.said("\033_Ga=p,I=5\033\\"), "\033_Gi=%d,I=5;OK\033\\" % second)
        self.assertEqual(len({cell[0] for cell in self.cells().values()}), 2)
        self.said("\033_Ga=d,d=N,I=5\033\\")
        self.assertIn("ENOENT", self.said("\033_Ga=p,i=%d\033\\" % second))
        self.assertIn("OK", self.said("\033_Ga=p,i=%d\033\\" % first))
        self.assertIn("EINVAL", self.said("\033_Ga=p,i=1,I=1\033\\"))

    def test_written_cells_of_placements(self):
        """The colour under a cell names one of several placements."""
        self.said(kitty("a=t,q=2,f=100,i=42", png(90, 90)) + "\033_Ga=p,q=2,U=1,i=42,p=1,c=1,r=1\033\\"
                  "\033_Ga=p,q=2,U=1,i=42,p=2,c=2,r=2\033\\\033_Ga=p,q=2,U=1,i=42,p=300,c=3,r=3\033\\")
        for name, look in ((1, "5;1"), (2, "5;2"), (3, "2;0;1;44"), (3, None)):
            self.said("\033[H\033[2J\033[38;5;42m%s%s\033[m" % ("\033[58;%sm" % look if look else "", PLACEHOLDER))
            number = self.cells()[1, 1][0]
            self.assertEqual(picture(self.client, number)[:2], (name, name))
        self.said("\033_Ga=d,d=i,i=42,p=300\033\\")
        self.assertEqual(picture(self.client, self.cells()[1, 1][0])[:2], (2, 2))  # the newest that is left

    def test_replaced(self):
        self.said(kitty("a=T,f=100,i=7", png(18, 18)))
        self.assertEqual(len(self.cells()), 2)
        self.said("\033[10;1H" + kitty("a=t,f=100,i=7", png(18, 18, 1)))
        self.assertEqual(self.cells(), {})  # the old one went with its placements

    def test_text_comes_back(self):
        self.said("hello world\r" + kitty("a=T,f=100,i=7,c=5,r=1", png(18, 18)))
        self.client.quiet(0.1)
        self.assertEqual(self.client.screen.text()[0][-6:], " world")
        self.said("\033_Ga=d\033\\")
        self.client.quiet(0.1)
        self.assertEqual(self.client.screen.text()[0], "hello world")
        # two of them, one on the other, that go together
        self.said("\033[H" + kitty("a=T,f=100,i=7,c=5,r=1", png(18, 18)) + "\033[H" + kitty("a=T,f=100,i=8,c=3,r=1", png(9, 9)))
        self.client.quiet(0.1)
        self.assertEqual(len({cell[0] for cell in seen(self.client).values()}), 2)
        self.said("\033_Ga=d\033\\")
        self.client.quiet(0.1)
        self.assertEqual(self.client.screen.text()[0], "hello world")

    def deletion(self, command, *left):
        """Three pictures at fixed places; which are left after the command."""
        out = "\033[H\033[2J\033_Ga=d,d=A\033\\"
        for n, (y, x, z) in enumerate(((1, 1, 0), (3, 1, 5), (3, 6, 5)), 1):
            out += "\033[%d;%dH" % (y, x) + kitty("a=T,f=100,q=2,p=1,c=3,r=2,i=%d,z=%d" % (n, z), png(9, 9, n))
        self.said(out)
        cells = self.cells()
        name = {cells[1, 1][0]: 1, cells[3, 1][0]: 2, cells[3, 6][0]: 3}
        self.assertEqual(len(name), 3)
        self.said("\033[4;7H\033_G%s\033\\" % command)
        self.assertEqual({name[cell[0]] for cell in self.cells().values()}, set(left), command)
        # what a capital letter does: the data is gone too
        there = {n for n in (1, 2, 3) if "OK" in self.said("\033_Ga=p,i=%d,U=1\033\\" % n)}
        self.assertEqual(there, set(left) if re.search("d=[A-Z]", command) else {1, 2, 3}, command)

    def test_deletions(self):
        self.deletion("a=d")
        self.deletion("a=d,d=A")
        self.deletion("a=d,d=i,i=2", 1, 3)
        self.deletion("a=d,d=I,i=2", 1, 3)
        self.deletion("a=d,d=i,i=2,p=1", 1, 3)
        self.deletion("a=d,d=i,i=2,p=2", 1, 2, 3)
        self.deletion("a=d,d=c", 1, 2)  # the cursor is at 4;7
        self.deletion("a=d,d=C", 1, 2)
        self.deletion("a=d,d=p,x=2,y=3", 1, 3)
        self.deletion("a=d,d=P,x=5,y=3", 1, 2, 3)
        self.deletion("a=d,d=q,x=2,y=3,z=5", 1, 3)
        self.deletion("a=d,d=q,x=2,y=3,z=4", 1, 2, 3)
        self.deletion("a=d,d=x,x=1", 3)
        self.deletion("a=d,d=X,x=1", 3)
        self.deletion("a=d,d=y,y=4", 1)
        self.deletion("a=d,d=z,z=5", 1)
        self.deletion("a=d,d=Z,z=0", 2, 3)
        self.deletion("a=d,d=r,x=2,y=3", 1)
        self.deletion("a=d,d=R,x=1,y=2", 3)
        self.deletion("a=d,d=f,i=1", 1, 2, 3)

    def test_other_media(self):
        """What names a file or shared memory gets one answer, whether it is there or not, and nothing is touched."""
        shm = "/dev/shm/tty-graphics-protocol-test-%d" % os.getpid()
        temp = "/tmp/tty-graphics-protocol-test-%d" % os.getpid()
        for path in (shm, temp):
            with open(path, "wb") as f:
                f.write(png(9, 18))
            self.addCleanup(os.unlink, path)
        answers = set()
        for medium, name in (("f", temp), ("t", temp), ("s", os.path.basename(shm)), ("s", "/" + os.path.basename(shm)),
                             ("f", "/etc/passwd"), ("f", "/nonexistent"), ("f", "/etc/shadow"), ("t", "/nonexistent"),
                             ("f", "/proc/self/environ"), ("f", "/dev/zero"), ("f", "\0"), ("s", "/nonexistent"),
                             ("f", "x" * 5000), ("f", "")):
            for action in "tTq":
                for more in ("", ",S=10,O=5", ",o=z", ",s=1,v=1,f=24"):
                    name64 = base64.b64encode(name.encode()).decode()
                    answers.add(self.said("\033_Ga=%s,f=100,i=3,t=%s%s;%s\033\\" % (action, medium, more, name64)))
        self.assertEqual(answers, {"\033_Gi=3;EBADF:Failed to read image file\033\\"})
        self.assertEqual(self.cells(), {})
        self.assertTrue(os.path.exists(shm) and os.path.exists(temp))

    def test_refused(self):
        for keys, data, why in (
            ("a=T,f=100,i=3", b"no picture", "EBADPNG"), ("a=T,f=100,i=3", png(9, 9)[:20], "EBADPNG"),
            ("a=T,f=100,i=3,o=z", zlib.compress(png(9, 9)), "EINVAL"), ("a=T,f=8,s=1,v=1,i=3", b"1", "EINVAL"),
            ("a=T,i=3", b"1234", "EINVAL"), ("a=T,s=1,i=3", b"1234", "EINVAL"),
            ("a=T,s=4000000000,v=4000000000,i=3", b"1234", "EINVAL"), ("a=T,s=10000,v=10000,i=3", b"1234", "ENODATA"),
            ("a=T,s=1,v=1,i=3,x=5", b"1234", "EINVAL"), ("a=f,i=3,s=1,v=1", b"1234", "EINVAL"),
            ("a=a,i=3,s=3", b"", "EINVAL"), ("a=c,i=3", b"", "EINVAL"), ("a=Z,i=3", b"", "EINVAL"),
            ("a=T,s=1,v=1,i=3,P=1,Q=1", b"1234", "EINVAL"), ("a=T,t=x,s=1,v=1,i=3", b"1234", "EINVAL"),
        ):
            answer = self.said(kitty(keys, data))
            self.assertTrue(answer.startswith("\033_Gi=3;" + why + ":"), (keys, answer))
            self.assertEqual(self.said(kitty(keys + ",q=2", data)), "", keys)
            self.assertEqual(self.said(kitty(keys.replace(",i=3", ""), data)), "", keys)
        self.assertIn("EINVAL", self.said("\033_Ga=T,f=24,s=1,v=1,i=3;!!!!\033\\"))
        # what is no command at all is nothing
        for text in ("", "=", "a", "a=", "a=T,", ",,,", "a=T,i", "a=T,i=", "a=T,i=x", "i=-1", "\1=2", "a=T;", "é=1",
                     "a=T,i=3,s=99999999999999999999,v=1;AAAA"):
            self.said("\033_G%s\033\\" % text)
        self.assertEqual(self.cells(), {})

    def test_changed_plan(self):
        """An upload that is broken off, by another picture or a deletion, leaves nothing behind."""
        data = png(90, 90)
        start = "\033_Ga=T,f=100,i=7,m=1;%s\033\\" % base64.b64encode(data).decode()[:400]
        self.assertEqual(self.said(start + kitty("a=T,f=100,i=8,c=2,r=1", png(9, 9))), "\033_Gi=8;OK\033\\")
        self.assertEqual(len(self.cells()), 2)
        self.said(start + "\033_Ga=d,d=I,i=8\033\\")
        self.assertEqual(self.cells(), {})
        self.assertIn("OK", self.said(kitty("a=T,f=100,i=9,c=2,r=1", png(9, 9))))
        self.assertIn("ENOENT", self.said("\033_Ga=p,i=7\033\\"))

    def test_scrollback(self):
        data = png(27, 36)
        self.said(kitty("a=T,f=100,i=7", data) + "\r\n" * 30)
        self.assertEqual(self.cells(), {})
        _, _, rows = self.client.rows(self.client.top + 24 - 32, 3)
        text = "".join(rows)
        self.assertEqual(text.count(PLACEHOLDER), 6)
        r, g, b = map(int, re.search(r"38;2;(\d+);(\d+);(\d+)", text).groups())
        high = NUMBER[re.search(PLACEHOLDER + "..(.)", text)[1]] - 1
        self.assertEqual(picture(self.client, high << 24 | r << 16 | g << 8 | b)[6], data)

    def test_resized(self):
        """The window becomes narrower and wide again: no cell of the picture shows another part of it."""
        self.said("0123456789abcde" + kitty("a=T,f=100,i=7,c=10,r=2", png(27, 36)))
        number = block(self.cells())[0]
        for cols, rows in ((22, 24), (20, 5), (80, 24), (40, 4), (80, 24)):
            self.client.resize(cols, rows)
            self.client.until(lambda c: (c.screen.cols, c.screen.rows) == (cols, rows))
            for cell in self.cells().values():
                self.assertEqual(cell[0], number)
                self.assertTrue(1 <= cell[1] <= 2 and 1 <= cell[2] <= 10)

    def test_at_the_edges(self):
        """A picture larger than the screen, and one that begins in the last row."""
        self.said("\033[24;75H" + kitty("a=T,f=100,i=7,c=100,r=30", png(27, 36)))
        cells = self.cells()
        self.assertEqual({cell[0] for cell in cells.values()}, {cells[1, 75][0]})
        # the lower rows are there, as far as the last (or one more: where the cursor goes is not laid down)
        self.assertEqual({(x - right, y - down) for (y, x), (_, down, right) in cells.items()}, {(74, 24 - 30 - 1)})
        self.said("\033[H" + kitty("a=T,f=100,i=8,c=60000,r=60000,C=1", png(27, 36)))
        self.assertIsNotNone(picture(self.client, self.cells()[1, 1][0]))

    def test_alternate_screen(self):
        self.said(kitty("a=T,f=100,i=7,c=4,r=2", png(27, 36)))
        before = self.cells()
        self.said("\033[?1049h\033[H" + kitty("a=T,f=100,i=8,c=6,r=1", png(27, 36)))
        self.assertEqual(len(self.cells()), 6)
        self.said("\033[?1049l")
        self.assertEqual(self.cells(), before)

    def test_another_client(self):
        """One that comes later sees the same picture under the same number."""
        self.said(kitty("a=T,f=100,i=7,c=4,r=2", png(27, 36)))
        other = self.session.client(80, 24, write=False)
        other.until(lambda c: c.number)
        self.assertEqual(seen(other), self.cells())


class Limit(unittest.TestCase):
    """So many bytes for pictures: the oldest go."""

    def test_oldest_first(self):
        with Session(None, "--picture-bytes", "1000000", size="80x24") as s:
            c = s.client(80, 24)
            c.until(lambda c: c.number)
            numbers = []
            for i in range(1, 31):
                data = bytes([i]) * (100 * 333 * 3)
                self.assertIn("OK", s.program.said("\033[H\033[2J" + kitty("a=T,f=24,s=100,v=333,c=2,r=1,i=%d" % i, data)).decode())
                c.quiet(0.05)
                numbers.append(block(seen(c))[0])
            there = [n for n in numbers if picture(c, n)]
            self.assertEqual(there, numbers[-len(there):])  # the newest
            self.assertIn(len(there), (9, 10))
            self.assertEqual(picture(c, numbers[-1])[6], bytes([30]) * (100 * 333 * 3))
            # what is on the screen stays longer than what is not
            s.program.said("\033_Ga=d,d=A\033\\\033[H\033[2J" + kitty("a=T,f=24,s=100,v=333,c=2,r=1,i=99", data))
            for i in range(100, 120):
                s.program.said(kitty("a=t,f=24,s=100,v=333,i=%d" % i, data))
            c.quiet(0.05)
            self.assertIsNotNone(picture(c, block(seen(c))[0]))
            # one that is too large alone changes nothing
            answer = s.program.said(kitty("a=T,f=24,s=700,v=500,i=200", b"x" * 700 * 500 * 3)).decode()
            self.assertRegex(answer, r"^\033_Gi=200;(EFBIG|ENOSPC):[^\033]*\033\\$")
            self.assertIsNotNone(picture(c, block(seen(c))[0]))

    def test_a_place_that_is_too_large(self):
        """The text under a picture counts, too. When both are too much the program is told, and nothing has changed."""
        with Session(None, "--picture-bytes", "20000", size="80x24") as s:
            c = s.client(80, 24)
            self.assertIn("OK", s.program.said(kitty("a=T,f=24,s=10,v=20,i=2,c=3,r=1", bytes(600))).decode())
            self.assertIn("OK", s.program.said(kitty("a=t,f=24,s=50,v=100,i=1", bytes(15000))).decode())
            answer = s.program.said("\033[5H\033_Ga=p,i=1,c=40,r=15\033\\").decode()
            self.assertRegex(answer, r"^\033_Gi=1;ENOSPC:[^\033]*\033\\$")
            c.quiet()
            self.assertEqual(len(seen(c)), 3)  # nobody had to go for one that has no room anyway
            self.assertIn("OK", s.program.said("\033_Ga=p,i=1,c=4,r=2\033\\").decode())
            c.quiet()
            self.assertEqual(len(seen(c)), 11)

    def test_many_go_at_once(self):
        """A large picture pushes thousands of small ones out. They go together: the keeper does nothing else meanwhile."""
        with Session(None, "--picture-bytes", "4000000", size="300x100") as s:
            c = s.client(300, 100)
            for i in range(0, 4000, 200):
                s.program.said("".join("\033[%d;%dH%s" % (k % 100 + 1, k // 100 + 1, kitty("a=T,f=24,s=10,v=20,i=%d,c=1,r=1,C=1,q=2" % (k + 1), b"x" * 600))
                                       for k in range(i, i + 200)))
            c.quiet()
            self.assertGreater(len(seen(c)), 3000)
            large = "\033[H" + kitty("a=T,f=24,s=1000,v=1300,i=9999,c=2,r=2,C=1,q=2", bytes(3900000))
            took = []
            for _ in range(2):
                before = cpu(s.keeper())
                s.program.said(large)
                c.quiet()
                self.assertLess(len(seen(c)), 200)  # (some have room beside it)
                took.append(cpu(s.keeper()) - before)
            # the second time there is only one to push out
            self.assertLess(took[0] - took[1], 0.1 if not SANITIZED else 0.3)

    def test_many_small(self):
        """Placements and images without end: their number is limited too."""
        with Session(None, size="80x24") as s:
            c = s.client(80, 24)
            one = kitty("a=T,f=24,s=1,v=1,c=1,r=1,q=2", b"abc")
            self.assertEqual(s.program.said(("\033[H" + one) * 20000, 60), b"")
            for i in range(20):
                s.program.said("\033[H" + "".join("\033_Ga=p,i=1,q=2,c=%d,r=%d\033\\" % (j % 80 + 1, j % 24 + 1) for j in range(1000)), 60)
            c.quiet()
            self.assertLess(status(s.keeper(), "RssAnon"), 40 << 20 if not SANITIZED else 100 << 20)


if __name__ == "__main__":
    unittest.main()
