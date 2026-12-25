#!/usr/bin/env python3
"""Make wl.c: x.c with what talks to X taken out and the Wayland code put in."""
import re, sys, os
d = os.path.dirname(os.path.abspath(__file__))
rd = lambda n: open(os.path.join(d, n)).read()
s = open(os.path.join(d, '..', 'x.c')).read()

# the includes
i = s.index('char *argv0;')
s = rd('head.c') + s[i:]

def cut(a, b, new=''):
    global s
    i = s.index(a); j = s.index(b, i) + len(b)
    s = s[:i] + new + s[j:]

cut('typedef struct {\n\tDisplay *dpy;', '} XWindow;\n', rd('xwindow.c'))
cut('static void (*handler[LASTEvent])(XEvent *) = {', '\n};\n')
s = s.replace('\tGC gc;\n', '')

gone = ['clipcopy', 'clippaste', 'selpaste', 'propnotify', 'selnotify', 'xclipcopy',
        'selclear_', 'selrequest', 'setsel', 'xsetsel', 'xresize', 'xhints',
        'xgeommasktogravity', 'ximopen', 'ximinstantiate', 'ximdestroy', 'xicdestroy',
        'xinit', 'xsetenv', 'xseticontitle', 'xsettitle', 'xstartdraw', 'xscroll',
        'xfinishdraw', 'xximspot', 'expose', 'visibility', 'unmap', 'xsetpointermotion',
        'xseturgency', 'xbell', 'focus', 'kpress', 'krelease', 'cmessage', 'resize', 'run', 'main',
        'xdrawundercurl', 'xdndsend', 'xdndpick', 'xdndmessage', 'xdndreceive', 'xuserfiles']
for f in gone:
    m = re.search(r'\n(?:/\*(?:[^*]|\*(?!/))*\*/\n)?(?:static )?[A-Za-z_][\w \*]*\n' + f + r'\([^)]*\)\n\{\n.*?\n\}\n', s, re.S)
    if not m:
        sys.exit('no definition of ' + f)
    keep = rd('curl.c') if f == 'xdrawundercurl' else ''
    s = s[:m.start() + 1] + keep + s[m.end():]

# prototypes of what is gone or has other arguments
for f in ['xgeommasktogravity', 'ximopen', 'ximinstantiate', 'ximdestroy', 'xicdestroy',
          'expose', 'visibility', 'unmap', 'kpress', 'krelease', 'cmessage', 'resize', 'focus',
          'propnotify', 'selnotify', 'selclear_', 'selrequest', 'xdndmessage', 'xdndreceive', 'xuserfiles']:
    s, n = re.subn(r'\nstatic [\w \*]*\b' + f + r'\([^;]*\);', '', s)
    if n != 1:
        sys.exit('prototype of %s: %d' % (f, n))
s = s.replace('static char *kmap(KeySym, uint);', 'static void kpress(KeySym, uint, char *, int);\nstatic char *kmap(KeySym, uint);')

# the size of a font in points is read back in pixels of the scaled window
a = '''		FcPatternGetDouble(dc.font.match->pattern,
		                   FC_PIXEL_SIZE, 0, &fontval);
'''
assert s.count(a) == 1
s = s.replace(a, a + '\t\tfontval /= xw.scale / 120.0;\n')

# wl.c has its own xdrawline_back, around that of x.c
a = 'void\nxdrawline_back(Line line, int x1, int y1, int x2)\n{'
assert s.count(a) == 1
s = s.replace(a, 'static void\nxdrawline_back_(Line line, int x1, int y1, int x2)\n{')

a = 'static uint buttons; /* bit field of pressed buttons */\n'
assert s.count(a) == 1
s = s.replace(a, a + '\n' + rd('shim.c') + '\n' + rd('fonts.c'))
s = s.rstrip('\n') + '\n\n' + rd('wlcode.c')
open(os.path.join(d, '..', 'wl.c'), 'w').write(s)
