#!/usr/bin/env python3
"""Make gen/android.c: x.c with what talks to X taken out and the Android
front end put in, the way wl-port/mkwl.py makes wl.c. Also gen/config.h and
gen/graphics.c, with the paths Android has."""
import re, sys, os, shutil
d = os.path.dirname(os.path.abspath(__file__))
top = os.path.join(d, '..')
g = os.path.join(d, 'gen')
os.makedirs(os.path.join(g, 'X11'), exist_ok=True)
rd = lambda *n: open(os.path.join(*n)).read()

# the key names are all config.h and x.c take from X
for h in ['keysym.h', 'keysymdef.h']:
    shutil.copy(os.path.join(os.environ.get('X11INC', '/usr/include'), 'X11', h), os.path.join(g, 'X11', h))

s = rd(top, 'x.c')
i = s.index('char *argv0;')
s = rd(d, 'head.c') + s[i:]

def cut(a, b, new=''):
    global s
    i = s.index(a); j = s.index(b, i) + len(b)
    s = s[:i] + new + s[j:]

cut('typedef struct {\n\tDisplay *dpy;', '} XWindow;\n', rd(d, 'xwindow.c'))
cut('static void (*handler[LASTEvent])(XEvent *) = {', '\n};\n')
s = s.replace('\tGC gc;\n', '')

gone = ['clipcopy', 'clippaste', 'selpaste', 'propnotify', 'selnotify', 'xclipcopy',
        'selclear_', 'selrequest', 'setsel', 'xsetsel', 'xresize', 'xhints',
        'xgeommasktogravity', 'ximopen', 'ximinstantiate', 'ximdestroy', 'xicdestroy',
        'xinit', 'xsetenv', 'xseticontitle', 'xsettitle', 'xstartdraw', 'xscroll',
        'xfinishdraw', 'xximspot', 'expose', 'visibility', 'unmap', 'xsetpointermotion',
        'xseturgency', 'xbell', 'focus', 'kpress', 'krelease', 'cmessage', 'resize', 'run', 'main',
        'xdrawundercurl', 'xdndsend', 'xdndpick', 'xdndmessage', 'xdndreceive', 'xuserfiles',
        'xopenurl']
for f in gone:
    m = re.search(r'\n(?:/\*(?:[^*]|\*(?!/))*\*/\n)?(?:static )?[A-Za-z_][\w \*]*\n' + f + r'\([^)]*\)\n\{\n.*?\n\}\n', s, re.S)
    if not m:
        sys.exit('no definition of ' + f)
    keep = rd(top, 'wl-port', 'curl.c') if f == 'xdrawundercurl' else \
        'static void xopenurl(const char *);\n' if f == 'xopenurl' else ''
    s = s[:m.start() + 1] + keep + s[m.end():]

for f in ['xgeommasktogravity', 'ximopen', 'ximinstantiate', 'ximdestroy', 'xicdestroy',
          'expose', 'visibility', 'unmap', 'kpress', 'krelease', 'cmessage', 'resize', 'focus',
          'propnotify', 'selnotify', 'selclear_', 'selrequest', 'xdndmessage', 'xdndreceive', 'xuserfiles']:
    s, n = re.subn(r'\nstatic [\w \*]*\b' + f + r'\([^;]*\);', '', s)
    if n != 1:
        sys.exit('prototype of %s: %d' % (f, n))
s = s.replace('static char *kmap(KeySym, uint);', 'static void kpress(KeySym, uint, char *, int);\nstatic char *kmap(KeySym, uint);')

a = 'void\nxdrawline_back(Line line, int x1, int y1, int x2)\n{'
assert s.count(a) == 1
s = s.replace(a, 'static void\nxdrawline_back_(Line line, int x1, int y1, int x2)\n{')

a = 'static uint buttons; /* bit field of pressed buttons */\n'
assert s.count(a) == 1
s = s.replace(a, a + '\n' + rd(top, 'wl-port', 'shim.c'))
s = s.rstrip('\n') + '\n\n' + rd(d, 'code.c')
open(os.path.join(g, 'android.c'), 'w').write(s)

# the pictures are kept in the app's cache, a path known when it runs
c = rd(top, 'config.def.h')
a = 'const char graphics_cache_dir_template[] = "/tmp/st-images-XXXXXX";'
assert c.count(a) == 1
c = c.replace(a, 'char graphics_cache_dir_template[512] = "/tmp/st-images-XXXXXX";')
open(os.path.join(g, 'config.h'), 'w').write(c)
gr = rd(top, 'graphics.c')
a = 'extern const char graphics_cache_dir_template[];'
assert gr.count(a) == 1
gr = gr.replace(a, 'extern char graphics_cache_dir_template[];')
# bionic has no shared memory of POSIX (pictures come from another machine
# anyway, so only in the escape codes) and no posix_spawn before Android 9
a = '/// Creates a temporary directory.'
assert gr.count(a) == 1
gr = gr.replace(a, '''static int
shm_open(const char *name, int flags, mode_t mode)
{
	errno = ENOSYS;
	return -1;
}

static int
shm_unlink(const char *name)
{
	errno = ENOSYS;
	return -1;
}

#define posix_spawnp(pid, file, fa, attr, argv, envp) (errno = ENOSYS)

''' + a)
open(os.path.join(g, 'graphics.c'), 'w').write(gr)

# the end of the tty does not end the app: the terminal is marked gone
t = rd(top, 'term.c')
a = """		if (ret == 0)
			exit(0);
"""
assert t.count(a) == 1
t = t.replace(a, """		if (ret == 0) {
			uttygone(); /* the Android build: see android/code.c */
			return 0;
		}
""")
a = 'static ssize_t xwrite(int, const char *, size_t);\n'
assert t.count(a) == 1
t = t.replace(a, a + 'void uttygone(void);\n')
open(os.path.join(g, 'term.c'), 'w').write(t)
