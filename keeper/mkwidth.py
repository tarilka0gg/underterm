#!/usr/bin/env python3
"""How many cells a character takes: one table for the core (gen/width.h) and
for the page (gen/width.js), made from the data files of Unicode. Their license is
in LICENSE-UNICODE and goes with the tables.

    mkwidth.py UCD                      makes both. UCD is a folder with
                                        EastAsianWidth.txt, emoji-data.txt,
                                        DerivedGeneralCategory.txt and
                                        DerivedCoreProperties.txt
    mkwidth.py UCD --compare FILE ...   says where other tables differ. FILE has
                                        a line for every code point: its number
                                        (hexadecimal) and its width
    mkwidth.py UCD --disputed FILE ...  makes width-disputed.txt anew: where any
                                        of these tables says something else

The rules are those of glibc (localedata/unicode-gen/utf8_gen.py), because the
programs in a terminal count with its wcwidth:

  0  marks (Mn, Me) and characters that are ignorable by default (joiners,
     selectors, direction marks), and the parts of a Hangul syllable that
     follow its first, which has both cells
  2  East Asian Width W or F (an emoji shown as one by default is W)
  1  the rest; unassigned and private ones too. The soft hyphen is seen here.

For every character glibc knows the table says what glibc 2.43 says. It differs
for places not assigned yet, where glibc says nothing (-1): those Unicode keeps
for ideographs have two cells here, as they will once they are filled.

Of the characters without a cell of their own those that change how the one
before looks join its cell (clusters, term.c): marks, joiners, variation
selectors, tags and the parts of a syllable. The others (direction marks, zero
width spaces) show nothing, can turn a whole row around in a browser, and are
left out as they always were.
"""
import os, re, sys
here = os.path.dirname(os.path.abspath(__file__))
MAX = 0x110000


def ranges(name):
    """(first, last, property) for each line of a data file; the @missing
    lines, which come first, are defaults."""
    out, missing = [], []
    for line in open(os.path.join(sys.argv[1], name), encoding='utf-8'):
        m = re.match(r'(# @missing: )?([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*(\w+)', line)
        if m:
            (missing if m[1] else out).append((int(m[2], 16), int(m[3] or m[2], 16), m[4]))
    return missing + out


def version():
    line = open(os.path.join(sys.argv[1], 'EastAsianWidth.txt'), encoding='utf-8').readline()
    return re.search(r'-(\d+\.\d+)\.\d+\.txt', line)[1]


def table():
    w = bytearray([1]) * MAX
    short = {'Wide': 'W', 'Neutral': 'N'}
    for a, b, p in ranges('EastAsianWidth.txt'):
        w[a:b + 1] = bytes([2 if short.get(p, p) in 'WF' else 1]) * (b + 1 - a)
    assigned = bytearray(MAX)
    for a, b, p in ranges('DerivedGeneralCategory.txt'):
        if p != 'Cn' and p != 'Unassigned':
            assigned[a:b + 1] = b'\1' * (b + 1 - a)
        if p in ('Mn', 'Me'):
            w[a:b + 1] = bytes(b + 1 - a)
    for a, b, p in ranges('DerivedCoreProperties.txt'):
        if p == 'Default_Ignorable_Code_Point':
            for u in range(a, b + 1):
                if assigned[u] and u != 0x115f:     # (a first part that is left out)
                    w[u] = 0
    for u in [*range(0x1160, 0x1200), *range(0xd7b0, 0xd7fc)]:
        if assigned[u]:
            w[u] = 0                                # second and third parts
    # as glibc has it, beside these rules
    w[0xad] = 1                                     # soft hyphen
    w[0x3248:0x3250] = b'\2' * 8                    # numbers in circles on black squares
    w[0x4dc0:0x4e00] = b'\2' * 0x40                 # hexagrams (W since Unicode 16)
    # an emoji that is one without being asked for has two cells; the letters
    # that make a flag in pairs have one each
    for a, b, p in ranges('emoji-data.txt'):
        if p == 'Emoji_Presentation' and a != 0x1f1e6:
            assert w[a:b + 1] == b'\2' * (b + 1 - a), '%x..%x' % (a, b)
    # control characters never come this far
    w[0:32] = bytes(32)
    w[0x7f:0xa0] = bytes(0xa0 - 0x7f)
    return w


def joining(w):
    j = bytearray(MAX)
    for a, b, p in ranges('DerivedGeneralCategory.txt'):
        if p in ('Mn', 'Me'):
            j[a:b + 1] = b'\1' * (b + 1 - a)
    for a, b in (0x1160, 0x11ff), (0xd7b0, 0xd7fb), (0x200c, 0x200d), (0xe0020, 0xe007f):
        j[a:b + 1] = b'\1' * (b + 1 - a)
    return bytes(j[u] and w[u] == 0 for u in range(MAX))


def load(name):
    w = bytearray(MAX)
    for line in open(name):
        u, n = line.split()
        # not printable (-1) is one cell in underterm and most others
        w[int(u, 16)] = 1 if n == '-1' else int(n)
    return w


def runs(f):
    """(first, last, value) wherever f(code point) is not None"""
    out = []
    for u in range(MAX):
        v = f(u)
        if v is None:
            continue
        if out and out[-1][1] == u - 1 and out[-1][2] == v:
            out[-1][1] = u
        else:
            out.append([u, u, v])
    return out


def marks():
    """the marks a picture's cells are counted with (rowcolumn_diacritics_helpers.c)"""
    s = open(os.path.join(here, '..', 'rowcolumn_diacritics_helpers.c')).read()
    return [int(m, 16) for m in re.findall(r'case (0x[0-9a-fA-F]+):', s)]


HEAD = '/* Made by keeper/mkwidth.py from the data of Unicode %s: not to be changed by hand. */\n'


def make(w):
    joins = joining(w)
    disputed = bytearray(MAX)
    for line in open(os.path.join(here, 'width-disputed.txt')):
        m = re.match(r'([0-9a-f]+)(?:\.\.([0-9a-f]+))?', line)
        if m:
            a, b = int(m[1], 16), int(m[2] or m[1], 16)
            disputed[a:b + 1] = b'\1' * (b + 1 - a)
    for u in marks():
        assert w[u] == 0, 'a mark for pictures takes a cell: %x' % u

    # blocks of 128 characters, each different one once
    seen, first, blocks = {}, [], []
    for a in range(0, MAX, 128):
        b = bytes(w[u] | disputed[u] << 2 | joins[u] << 3 for u in range(a, a + 128))
        if b not in seen:
            seen[b] = len(blocks)
            blocks.append(b)
        first.append(seen[b])
    assert len(blocks) < 256
    with open(os.path.join(here, 'gen', 'width.h'), 'w') as f:
        f.write(HEAD % version())
        f.write('/* The cells a character takes (0, 1 or 2), 4 where terminals do not agree, and 8\n'
                ' * for what joins the cell before it. */\n')
        f.write('#define WIDTH_UNICODE "%s"\n' % version())
        f.write('static const unsigned char widthblock[%d] = {\n' % len(first))
        for i in range(0, len(first), 32):
            f.write(','.join(map(str, first[i:i + 32])) + ',\n')
        f.write('};\nstatic const unsigned char widthof[%d][128] = {\n' % len(blocks))
        for b in blocks:
            f.write('{' + ','.join(map(str, b)) + '},\n')
        f.write('};\n\n'
                'static inline int\nwidthbits(unsigned u)\n{\n'
                '\treturn u < 0x110000 ? widthof[widthblock[u >> 7]][u & 127] : 1;\n}\n')

    # for the page: what is not 1, as how far on, how many, in base 36
    s, at = [], 0
    for a, b, v in runs(lambda u: w[u] if w[u] != 1 and u >= 0xa0 else None):
        s.append(np36(a - at) + ('' if b == a else ',' + np36(b - a)) + (':' if v else '.'))
        at = b
    with open(os.path.join(here, 'gen', 'width.js'), 'w') as f:
        f.write(HEAD % version())
        f.write("""// The cells a character takes: 0, 1 or 2, as the keeper counts.
export const unicode = '%s';

// all that do not take one: how far on from the last, how many more, then '.' for none and ':' for two
const list = '%s';
const low = new Uint8Array(0x20000).fill(1), high = [];
low.fill(0, 0, 32).fill(0, 0x7f, 0xa0);
let at = 0;
for (const [, on, more, two] of list.matchAll(/([0-9a-z]+)(?:,([0-9a-z]+))?([.:])/g)) {
\tconst from = at + parseInt(on, 36), w = two === ':' ? 2 : 0;
\tat = from + (more ? parseInt(more, 36) : 0);
\tif (from < low.length)
\t\tlow.fill(w, from, at + 1);
\telse
\t\thigh.push([from, at, w]);
}

export function width(cp) {
\tif (cp < low.length)
\t\treturn low[cp];
\tfor (const [a, b, w] of high)
\t\tif (cp >= a && cp <= b)
\t\t\treturn w;
\treturn 1;
}
""" % (version(), ''.join(s)))
    print('%d blocks: %d bytes in C; %d ranges for the page' % (len(blocks), len(first) + 128 * len(blocks), len(s)))


def np36(n):
    d = '0123456789abcdefghijklmnopqrstuvwxyz'
    s = ''
    while True:
        s = d[n % 36] + s
        n //= 36
        if not n:
            return s


def main():
    w = table()
    how = sys.argv[2] if len(sys.argv) > 2 else ''
    if how == '--compare':
        cat = {}
        for a, b, p in ranges('DerivedGeneralCategory.txt'):
            for u in range(a, b + 1):
                cat[u] = p
        for name in sys.argv[3:]:
            o = load(name)
            r = runs(lambda u: (w[u], o[u], 'unassigned' if cat.get(u, 'Cn') == 'Cn' else cat[u])
                     if w[u] != o[u] and u >= 0xa0 else None)
            print('%s: %d characters in %d ranges differ' % (name, sum(b - a + 1 for a, b, v in r), len(r)))
            for a, b, v in r:
                print('  %04x..%04x here %d, there %d  %s' % (a, b, *v))
        return
    if how == '--disputed':
        t = [load(n) for n in sys.argv[3:]]
        r = runs(lambda u: 1 if u >= 0xa0 and any(o[u] != w[u] for o in t) else None)
        with open(os.path.join(here, 'width-disputed.txt'), 'w') as f:
            f.write('# Where one of these tables has another width than gen/width.h (mkwidth.py --disputed):\n')
            f.write(''.join('#   %s\n' % os.path.basename(n) for n in sys.argv[3:]))
            f.write(''.join('%x\n' % a if a == b else '%x..%x\n' % (a, b) for a, b, v in r))
        print('%d ranges, %d characters' % (len(r), sum(b - a + 1 for a, b, v in r)))
    os.makedirs(os.path.join(here, 'gen'), exist_ok=True)
    make(w)


main()
