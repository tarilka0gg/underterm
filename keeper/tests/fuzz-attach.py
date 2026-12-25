"""Random and hostile output of a program, seen through ut-attach: it must stay, and its terminal must show what the session shows.

    python3 fuzz-attach.py [SECONDS [SEED]]
    python3 fuzz-attach.py FILE         what a round that failed has left: the least of it that is enough

The terminal is a session of a second keeper (Nested), whose client tells exactly what is on it. It has the session's size,
or another one: then ut-attach only watches, and shows the part where the cursor is. Now and then it gets another size."""

import ast
import itertools
import os
import random
import re
import sys
import tempfile
import time

from client import SANITIZED, Bad, Session, ground
from fuzz import Printer
from test_attach import AFTER, Nested

BLANK = (" ", "", "")
WAIT = 10 if SANITIZED else 3
WIDTHS, HEIGHTS = (20, 21, 40, 79, 80, 100), (4, 5, 10, 23, 24, 40)


def plain(cell):
    """Pictures have other numbers in the terminal than in the session."""
    char, looks, link = cell
    if char.startswith("\U0010eeee"):
        char, looks = char[:3], re.sub(r"(^|;)(38;2;\d+;\d+;\d+|38;5;\d+|3[0-7]|9[0-7])", "", looks)
    return char, looks, link


def seen(client):
    rows, *rest = client.screen.seen()
    return [[plain(cell) for cell in row] for row in rows], rest


def part(row, left, cols):
    """What a terminal of so many columns shows of a row: no half of a wide character at its edges, that is blank."""
    row = row[left : left + cols + 1] + [BLANK] * (left + cols + 1 - len(row))
    for x, half in (0, row[0][0] == ""), (cols - 1, row[cols][0] == "" and row[cols - 1][0] != ""):
        if half:
            row[x] = (" ", ground(row[x][1], True), row[x][2])
    return row[:cols]


def differences(inside, outside):
    inside.step(0)
    (rows, (x, y, modes, *rest)), (its, (itsx, itsy, itsmodes, *itsrest)) = seen(inside), seen(outside)
    if not rows or not its:
        return ["nothing there yet"]
    if (modes | {1004, 2004}, rest) != (itsmodes, itsrest):  # (these two are always on, for ut-attach itself)
        return ["modes, keypad, keyboard, shape, colours: %s %s, but %s %s" % (modes, rest, itsmodes, itsrest)]
    cols, lines = len(its[0]), len(its)
    lefts, tops = range(max(0, len(rows[0]) - cols) + 1), range(max(0, len(rows) - lines) + 1)
    if 25 in modes:  # the cursor tells which part it is
        if x - itsx not in lefts or y - itsy not in tops:
            return ["the cursor is at %d %d, but here at %d %d" % (x, y, itsx, itsy)]
        lefts, tops = (x - itsx,), (y - itsy,)

    def wrong(left, top):
        for i, row in enumerate(its):
            want = part(rows[top + i] if top + i < len(rows) else [], left, cols)
            if row != want:
                yield i, "row %d (from %d %d): %s" % (i, left, top, [(k, a, b) for k, (a, b) in enumerate(zip(want, row)) if a != b][:5])

    best = -1, 0, 0  # the place where the most rows are right before the first wrong one
    for left, top in itertools.product(lefts, tops):
        first = next(wrong(left, top), None)
        if not first:
            return []
        best = max(best, (first[0], left, top))
    return [text for _, text in wrong(*best[1:])]


def play(size, terminal, pieces, wait=WAIT):
    """Prints these one by one, or gives the terminal this size; what differs then, or None."""
    with Session(size=size) as s:
        inside = s.client(*map(int, size.split("x")))
        with Nested(s, size=terminal, options="" if terminal == size else "--view") as n:
            for piece in (b"", *pieces):
                if isinstance(piece, tuple):
                    n.outside.resize(*piece)
                    n.outside.until(lambda c: (c.screen.cols, c.screen.rows) == piece, wait)
                else:
                    s.program.said(piece)
                inside.quiet(0.03)
                end = time.monotonic() + wait
                while wrong := differences(inside, n.outside):
                    if time.monotonic() > end:
                        if any(AFTER in row for row in n.outside.screen.text()):
                            wrong.insert(0, "ut-attach has ended")
                        return wrong
                    n.outside.quiet(0.02)
    return None


def fails(*what):
    try:
        return play(*what)
    except (AssertionError, Bad, OSError, ValueError) as e:
        return ["%s: %s" % (type(e).__name__, str(e)[-500:])]


def least(size, terminal, pieces):
    """Leaves out what is not needed for it, in smaller and smaller parts."""
    def enough(some):
        return fails(size, terminal, some, 1)

    while len(pieces) > 1 and enough(pieces[1:]):
        pieces = pieces[1:]
    before = None
    while pieces != before:
        before = pieces
        for i, piece in enumerate(pieces):
            step = 0 if isinstance(piece, tuple) else max(len(piece) // 2, 1)
            while step:
                at = 0
                while at < len(pieces[i]):
                    less = pieces[:i] + [pieces[i][:at] + pieces[i][at + step :]] + pieces[i + 1 :]
                    if enough(less):
                        pieces = less
                    else:
                        at += step
                step //= 2
    return pieces, enough(pieces) or ["not always"]


def main():
    if len(sys.argv) > 1 and os.path.exists(sys.argv[1]):
        with open(sys.argv[1]) as f:
            what = ast.literal_eval(f.read())
        if fails(*what):
            pieces, wrong = least(*what)
            print(pieces, *wrong, sep="\n")
        else:
            print("nothing is wrong")
        return 0
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 60
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(1 << 30)
    end = time.monotonic() + seconds
    rounds = steps = 0
    while time.monotonic() < end:
        rand = random.Random(seed)
        printer = Printer(rand)
        size = "%dx%d" % (rand.choice((20, 40, 80, 131, 200)), rand.choice((4, 10, 24, 50)))
        terminal = rand.choice((size, "%dx%d" % (rand.choice(WIDTHS), rand.choice(HEIGHTS))))
        # (an address that is longer than 2083 bytes in a frame is none in this terminal)
        pieces = [(rand.choice(WIDTHS), rand.choice(HEIGHTS)) if rand.random() < 0.1 else
                  re.sub(rb"\]8;;u{2084,}", b"]8;;u", printer.some(rand.randrange(1, 60))) for _ in range(rand.randrange(3, 25))]
        wrong = fails(size, terminal, pieces)
        if wrong:
            with tempfile.NamedTemporaryFile("w", prefix="fuzz-attach-", delete=False) as f:
                f.write(repr((size, terminal, pieces)))
            print("seed %d, %s in %s:" % (seed, size, terminal), *wrong[:8], "python3 fuzz-attach.py %s" % f.name, sep="\n   ")
            return 1
        rounds, steps, seed = rounds + 1, steps + len(pieces), seed + 1
    print("%d rounds, %d pieces of output; next seed %d" % (rounds, steps, seed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
