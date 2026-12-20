/* See LICENSE for license details. */
/*
 * libuthost.so: the Java side of the Android terminal (class
 * dev.tarilka0gg.underterm.Native), over libutcore.so.
 *
 * The core is underterm as it is, with one terminal in its static memory.
 * Each terminal here gets its own copy of that memory (the writable,
 * not read-only-after-relocation part of libutcore.so: its .data and
 * .bss), and the copy of the terminal in use is put in place before the
 * core is called: use(). Everything the core keeps on the heap stays where
 * it is, and its pointers with it. All calls into the core hold one lock,
 * so only one terminal is in place at a time.
 *
 * One thread waits on every terminal's tty and on their timers and calls
 * ut_service; the app's input comes on its own threads, under the lock.
 * A terminal's tty is a socket pair: the app reads and writes the other
 * end and carries it to the machine.
 */
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <link.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <fontconfig/fontconfig.h>

#include "android.h"

#define TAG "underterm"
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

typedef struct Term {
	struct Term *next;
	void *state;         /* the core's static memory, while out of place */
	int fd;              /* the core's end of the tty */
	ANativeWindow *win;
	int w, h;
	int full;            /* the surface is new: all of it to copy */
	int64_t deadline;    /* ms, when ut_service wants to be called; -1 */
	int kick;            /* input came: ut_service to be called */
	int dead;
	int gone;            /* its tty ended: not waited on */
	jobject listener;
} Term;

static JavaVM *vm;
static jclass listenercls;
static jmethodID m_copy, m_open, m_bell, m_title, m_clipboard;
static pthread_mutex_t lock;
static Term *terms, *cur;
static char *region;      /* the core's static memory, in place */
static size_t regionsize;
static void *pristine;    /* ... as it was before any terminal */
static int wakefd[2] = { -1, -1 };
static char *cachedir;

static int64_t
nowms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void
wake(void)
{
	char c = 1;

	if (write(wakefd[1], &c, 1) < 0 && errno != EAGAIN)
		LOG("wake: %s", strerror(errno));
}

/* ---- the core's static memory ---- */

static int
findregion(struct dl_phdr_info *info, size_t size, void *data)
{
	uintptr_t lo = UINTPTR_MAX, hi = 0, rlo = 0, rhi = 0, a, b;
	int i;

	if (!info->dlpi_name || !strstr(info->dlpi_name, "libutcore.so"))
		return 0;
	for (i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr) *p = &info->dlpi_phdr[i];

		if (p->p_type == PT_GNU_RELRO) {
			rlo = info->dlpi_addr + p->p_vaddr;
			rhi = rlo + p->p_memsz;
		}
	}
	for (i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr) *p = &info->dlpi_phdr[i];

		if (p->p_type != PT_LOAD || !(p->p_flags & PF_W))
			continue;
		a = info->dlpi_addr + p->p_vaddr;
		b = a + p->p_memsz;
		/* what is read-only after relocation is the same for all */
		if (rlo <= a && b <= rhi)
			continue;
		if (a < rhi && rhi < b)
			a = rhi;
		if (a < lo)
			lo = a;
		if (b > hi)
			hi = b;
	}
	if (hi > lo) {
		region = (char *)lo;
		regionsize = hi - lo;
	}
	return 1;
}

/* Terminal t's memory in place (t NULL: none; what is there is let go). */
static void
use(Term *t)
{
	if (cur == t)
		return;
	if (cur && !cur->dead)
		memcpy(cur->state, region, regionsize);
	if (t)
		memcpy(region, t->state, regionsize);
	cur = t;
}

/* ---- what the core calls back ---- */

static JNIEnv *
env(void)
{
	JNIEnv *e = NULL;

	if ((*vm)->GetEnv(vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK)
		(*vm)->AttachCurrentThread(vm, &e, NULL);
	return e;
}

static jbyteArray
bytes(JNIEnv *e, const char *s)
{
	size_t n = s ? strlen(s) : 0;
	jbyteArray a = (*e)->NewByteArray(e, n);

	if (a && n)
		(*e)->SetByteArrayRegion(e, a, 0, n, (const jbyte *)s);
	return a;
}

static void
callstr(jmethodID m, const char *s)
{
	JNIEnv *e = env();
	jbyteArray a;

	if (!cur || !cur->listener || !e)
		return;
	a = bytes(e, s);
	(*e)->CallVoidMethod(e, cur->listener, m, a);
	(*e)->DeleteLocalRef(e, a);
	if ((*e)->ExceptionCheck(e))
		(*e)->ExceptionClear(e);
}

static void
cbcopy(const char *s)
{
	callstr(m_copy, s);
}

static void
cbopen(const char *s)
{
	callstr(m_open, s);
}

static void
cbtitle(const char *s)
{
	callstr(m_title, s);
}

static void
cbbell(void)
{
	JNIEnv *e = env();

	if (!cur || !cur->listener || !e)
		return;
	(*e)->CallVoidMethod(e, cur->listener, m_bell);
	if ((*e)->ExceptionCheck(e))
		(*e)->ExceptionClear(e);
}

static char *
cbclipboard(void)
{
	JNIEnv *e = env();
	jbyteArray a;
	char *s = NULL;
	jsize n;

	if (!cur || !cur->listener || !e)
		return NULL;
	a = (*e)->CallObjectMethod(e, cur->listener, m_clipboard);
	if ((*e)->ExceptionCheck(e))
		(*e)->ExceptionClear(e);
	if (!a)
		return NULL;
	n = (*e)->GetArrayLength(e, a);
	if ((s = malloc(n + 1))) {
		(*e)->GetByteArrayRegion(e, a, 0, n, (jbyte *)s);
		s[n] = '\0';
	}
	(*e)->DeleteLocalRef(e, a);
	return s;
}

/* The rows that changed, to the surface: the core's pixels are 0xXXRRGGBB,
 * the surface's bytes R, G, B, X. */
static void
cbpresent(const uint32_t *px, int w, int h, const unsigned char *dmg)
{
	Term *t = cur;
	ANativeWindow_Buffer b;
	ARect r;
	int y, x, y0 = -1, y1 = 0, cw;
	uint32_t *d, s;
	const uint32_t *src;

	if (!t || !t->win)
		return;
	for (y = 0; y < h; y++) {
		if (dmg[y] || t->full) {
			if (y0 < 0)
				y0 = y;
			y1 = y + 1;
		}
	}
	if (y0 < 0)
		return;
	r = (ARect){ .left = 0, .top = y0, .right = w, .bottom = y1 };
	if (ANativeWindow_lock(t->win, &b, &r) != 0)
		return;
	cw = w < b.width ? w : b.width;
	if (r.top < 0)
		r.top = 0;
	if (r.bottom > h)
		r.bottom = h;
	if (r.bottom > b.height)
		r.bottom = b.height;
	for (y = r.top; y < r.bottom; y++) {
		src = px + (size_t)y * w;
		d = (uint32_t *)b.bits + (size_t)y * b.stride;
		for (x = 0; x < cw; x++) {
			s = src[x];
			d[x] = 0xff000000 | (s & 0xff00) | (s >> 16 & 0xff) | (s & 0xff) << 16;
		}
	}
	ANativeWindow_unlockAndPost(t->win);
	t->full = 0;
}

static const UtCallbacks callbacks = {
	.present = cbpresent,
	.copy = cbcopy,
	.open = cbopen,
	.bell = cbbell,
	.title = cbtitle,
	.clipboard = cbclipboard,
};

/* ---- the thread that serves the terminals ---- */

static void
reap(void)
{
	Term **pp = &terms, *t;
	JNIEnv *e = env();

	while ((t = *pp)) {
		if (!t->dead) {
			pp = &t->next;
			continue;
		}
		*pp = t->next;
		if (cur == t)
			cur = NULL;
		close(t->fd);
		if (t->win)
			ANativeWindow_release(t->win);
		if (t->listener && e)
			(*e)->DeleteGlobalRef(e, t->listener);
		free(t->state);
		free(t);
	}
}

static void *
loop(void *arg)
{
	struct pollfd pfd[65];
	Term *list[65];
	int n, i, wait, w;
	int64_t now;
	char buf[64];

	env();
	/* fontconfig reads the fonts once, here, before a terminal needs it */
	pthread_mutex_lock(&lock);
	if (!FcInit())
		LOG("fontconfig could not start");
	pthread_mutex_unlock(&lock);

	for (;;) {
		pthread_mutex_lock(&lock);
		reap();
		pfd[0] = (struct pollfd){ .fd = wakefd[0], .events = POLLIN };
		n = 1;
		wait = -1;
		now = nowms();
		for (Term *t = terms; t && n < 65; t = t->next) {
			pfd[n] = (struct pollfd){ .fd = t->gone ? -1 : t->fd, .events = POLLIN };
			list[n++] = t;
			if (t->kick)
				wait = 0;
			else if (t->deadline >= 0) {
				w = t->deadline > now ? (int)(t->deadline - now) : 0;
				if (wait < 0 || w < wait)
					wait = w;
			}
		}
		pthread_mutex_unlock(&lock);

		if (poll(pfd, n, wait) < 0 && errno != EINTR)
			LOG("poll: %s", strerror(errno));
		if (pfd[0].revents & POLLIN)
			while (read(wakefd[0], buf, sizeof(buf)) > 0)
				;

		pthread_mutex_lock(&lock);
		now = nowms();
		for (i = 1; i < n; i++) {
			Term *t = list[i];
			int ready = (pfd[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0;
			int due = t->deadline >= 0 && now >= t->deadline;

			if (t->dead || !(ready || due || t->kick))
				continue;
			use(t);
			t->kick = 0;
			w = ut_service(ready);
			if (w == -2)
				t->gone = 1;
			t->deadline = w < 0 ? -1 : nowms() + w;
		}
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

/* What the core writes on stderr goes to the log. */
static void *
logpipe(void *arg)
{
	FILE *f = fdopen((int)(intptr_t)arg, "r");
	char line[1024];

	while (f && fgets(line, sizeof(line), f))
		__android_log_write(ANDROID_LOG_WARN, TAG, line);
	return NULL;
}

/* ---- Java ---- */

#define T ((Term *)(intptr_t)h)

static char *
cstr(JNIEnv *e, jbyteArray a)
{
	jsize n = a ? (*e)->GetArrayLength(e, a) : 0;
	char *s = malloc(n + 1);

	if (!s)
		return NULL;
	if (n)
		(*e)->GetByteArrayRegion(e, a, 0, n, (jbyte *)s);
	s[n] = '\0';
	return s;
}

/* The start, once: where the fonts, the settings and the pictures are. */
static jboolean
jinit(JNIEnv *e, jclass c, jbyteArray jcache, jbyteArray jfonts,
		jbyteArray jconfig, jbyteArray jcolors)
{
	static int done;
	pthread_t th;
	pthread_mutexattr_t ma;
	int lp[2];
	char *s;

	if (done)
		return JNI_TRUE;
	cachedir = cstr(e, jcache);
	if ((s = cstr(e, jfonts)))
		setenv("FONTCONFIG_FILE", s, 1), free(s);
	if ((s = cstr(e, jconfig)))
		setenv("UNDERTERM_CONFIG", s, 1), free(s);
	if ((s = cstr(e, jcolors)))
		setenv("UNDERTERM_COLORS", s, 1), free(s);
	setenv("TMPDIR", cachedir, 1);

	if (pipe(lp) == 0) {
		dup2(lp[1], 2);
		close(lp[1]);
		setvbuf(stderr, NULL, _IOLBF, 0);
		pthread_create(&th, NULL, logpipe, (void *)(intptr_t)lp[0]);
		pthread_detach(th);
	}

	dl_iterate_phdr(findregion, NULL);
	if (!region) {
		LOG("libutcore.so: no writable memory found");
		return JNI_FALSE;
	}
	pristine = malloc(regionsize);
	memcpy(pristine, region, regionsize);
	LOG("core memory: %zu bytes a terminal", regionsize);

	pthread_mutexattr_init(&ma);
	pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&lock, &ma);
	ut_setcallbacks(&callbacks);
	/* the callbacks are now part of every terminal's start */
	memcpy(pristine, region, regionsize);

	if (pipe2(wakefd, O_CLOEXEC | O_NONBLOCK) < 0)
		return JNI_FALSE;
	pthread_create(&th, NULL, loop, NULL);
	pthread_detach(th);
	done = 1;
	return JNI_TRUE;
}

/* A new terminal; fdout[0] gets the app's end of its tty. */
static jlong
jcreate(JNIEnv *e, jclass c, jobject listener, jint cols, jint rows, jintArray fdout)
{
	Term *t;
	int sv[2];
	jint app;

	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
		return 0;
	t = calloc(1, sizeof(*t));
	t->state = malloc(regionsize);
	t->fd = sv[0];
	t->deadline = -1;
	t->listener = (*e)->NewGlobalRef(e, listener);
	app = sv[1];
	(*e)->SetIntArrayRegion(e, fdout, 0, 1, &app);

	pthread_mutex_lock(&lock);
	use(NULL);
	memcpy(region, pristine, regionsize);
	cur = t;
	ut_init(t->fd, cols, rows, cachedir);
	t->next = terms;
	terms = t;
	t->kick = 1;
	pthread_mutex_unlock(&lock);
	wake();
	return (jlong)(intptr_t)t;
}

static void
jdestroy(JNIEnv *e, jclass c, jlong h)
{
	pthread_mutex_lock(&lock);
	if (cur == T)
		cur = NULL;
	T->dead = 1;
	pthread_mutex_unlock(&lock);
	wake();
}

#define CALL(...) do { \
	pthread_mutex_lock(&lock); \
	if (!T->dead) { use(T); __VA_ARGS__; T->kick = 1; } \
	pthread_mutex_unlock(&lock); \
	wake(); \
} while (0)

static void
jsurface(JNIEnv *e, jclass c, jlong h, jobject surface, jint w, jint hh)
{
	pthread_mutex_lock(&lock);
	if (T->win) {
		ANativeWindow_release(T->win);
		T->win = NULL;
	}
	if (surface && w > 0 && hh > 0) {
		T->win = ANativeWindow_fromSurface(e, surface);
		if (T->win)
			ANativeWindow_setBuffersGeometry(T->win, w, hh,
					WINDOW_FORMAT_RGBX_8888);
		T->full = 1;
	}
	if (!T->dead) {
		use(T);
		ut_surface(w, hh, T->win != NULL);
	}
	pthread_mutex_unlock(&lock);
}

static jint
jcapacity(JNIEnv *e, jclass c, jlong h, jint w, jint hh)
{
	int cols = 1, rows = 1;

	pthread_mutex_lock(&lock);
	if (!T->dead) {
		use(T);
		ut_capacity(w, hh, &cols, &rows);
	}
	pthread_mutex_unlock(&lock);
	return cols << 16 | rows;
}

static void
jsetsize(JNIEnv *e, jclass c, jlong h, jint cols, jint rows)
{
	CALL(ut_setsize(cols, rows));
}

static void
jfontsize(JNIEnv *e, jclass c, jlong h, jdouble px)
{
	CALL(ut_fontsize(px));
}

static jdouble
jgetfontsize(JNIEnv *e, jclass c, jlong h)
{
	double px = 0;

	pthread_mutex_lock(&lock);
	if (!T->dead) {
		use(T);
		px = ut_getfontsize();
	}
	pthread_mutex_unlock(&lock);
	return px;
}

static void
jtext(JNIEnv *e, jclass c, jlong h, jbyteArray a, jint mods)
{
	char *s = cstr(e, a);

	if (s)
		CALL(ut_text(s, mods));
	free(s);
}

static void
jkey(JNIEnv *e, jclass c, jlong h, jint sym, jint mods)
{
	CALL(ut_key(sym, mods));
}

static void
jpaste(JNIEnv *e, jclass c, jlong h, jbyteArray a)
{
	char *s = cstr(e, a);

	if (s)
		CALL(ut_paste(s));
	free(s);
}

static jboolean
jtap(JNIEnv *e, jclass c, jlong h, jint x, jint y)
{
	int r = 0;

	CALL(r = ut_tap(x, y));
	return r ? JNI_TRUE : JNI_FALSE;
}

static void
jdrag(JNIEnv *e, jclass c, jlong h, jdouble dy, jint x, jint y)
{
	CALL(ut_drag(dy, x, y));
}

static void
jselstart(JNIEnv *e, jclass c, jlong h, jint x, jint y)
{
	CALL(ut_selstart(x, y));
}

static void
jselmove(JNIEnv *e, jclass c, jlong h, jint x, jint y)
{
	CALL(ut_selmove(x, y));
}

static void
jselclear(JNIEnv *e, jclass c, jlong h)
{
	CALL(ut_selclear());
}

static jbyteArray
textof(JNIEnv *e, jlong h, char *(*get)(void))
{
	char *s = NULL;
	jbyteArray a;

	pthread_mutex_lock(&lock);
	if (!T->dead) {
		use(T);
		s = get();
	}
	pthread_mutex_unlock(&lock);
	if (!s)
		return NULL;
	a = bytes(e, s);
	free(s);
	return a;
}

static jbyteArray
jseltext(JNIEnv *e, jclass c, jlong h)
{
	return textof(e, h, ut_seltext);
}

static jbyteArray
jalltext(JNIEnv *e, jclass c, jlong h)
{
	return textof(e, h, ut_alltext);
}

static void
jscrollbottom(JNIEnv *e, jclass c, jlong h)
{
	CALL(ut_scrollbottom());
}

static void
jclear(JNIEnv *e, jclass c, jlong h)
{
	CALL(ut_clear());
}

static void
jpreedit(JNIEnv *e, jclass c, jlong h, jbyteArray a)
{
	char *s = cstr(e, a);

	CALL(ut_preedit(s));
	free(s);
}

static void
jredraw(JNIEnv *e, jclass c, jlong h)
{
	pthread_mutex_lock(&lock);
	if (!T->dead) {
		use(T);
		T->full = 1;
		ut_redraw();
	}
	pthread_mutex_unlock(&lock);
}

static const JNINativeMethod methods[] = {
	{ "init", "([B[B[B[B)Z", (void *)jinit },
	{ "create", "(Ljava/lang/Object;II[I)J", (void *)jcreate },
	{ "destroy", "(J)V", (void *)jdestroy },
	{ "surface", "(JLandroid/view/Surface;II)V", (void *)jsurface },
	{ "capacity", "(JII)I", (void *)jcapacity },
	{ "setSize", "(JII)V", (void *)jsetsize },
	{ "fontSize", "(JD)V", (void *)jfontsize },
	{ "getFontSize", "(J)D", (void *)jgetfontsize },
	{ "text", "(J[BI)V", (void *)jtext },
	{ "key", "(JII)V", (void *)jkey },
	{ "paste", "(J[B)V", (void *)jpaste },
	{ "tap", "(JII)Z", (void *)jtap },
	{ "drag", "(JDII)V", (void *)jdrag },
	{ "selStart", "(JII)V", (void *)jselstart },
	{ "selMove", "(JII)V", (void *)jselmove },
	{ "selClear", "(J)V", (void *)jselclear },
	{ "selText", "(J)[B", (void *)jseltext },
	{ "allText", "(J)[B", (void *)jalltext },
	{ "scrollBottom", "(J)V", (void *)jscrollbottom },
	{ "clear", "(J)V", (void *)jclear },
	{ "preedit", "(J[B)V", (void *)jpreedit },
	{ "redraw", "(J)V", (void *)jredraw },
};

JNIEXPORT jint
JNI_OnLoad(JavaVM *jvm, void *reserved)
{
	JNIEnv *e;
	jclass c;

	vm = jvm;
	if ((*vm)->GetEnv(vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK)
		return JNI_ERR;
	if (!(c = (*e)->FindClass(e, "dev/tarilka0gg/underterm/Native")) ||
	    (*e)->RegisterNatives(e, c, methods, sizeof(methods) / sizeof(*methods)))
		return JNI_ERR;
	if (!(c = (*e)->FindClass(e, "dev/tarilka0gg/underterm/Listener")))
		return JNI_ERR;
	listenercls = (*e)->NewGlobalRef(e, c);
	m_copy = (*e)->GetMethodID(e, c, "onCopy", "([B)V");
	m_open = (*e)->GetMethodID(e, c, "onOpen", "([B)V");
	m_bell = (*e)->GetMethodID(e, c, "onBell", "()V");
	m_title = (*e)->GetMethodID(e, c, "onTitle", "([B)V");
	m_clipboard = (*e)->GetMethodID(e, c, "clipboard", "()[B");
	if (!m_copy || !m_open || !m_bell || !m_title || !m_clipboard)
		return JNI_ERR;
	return JNI_VERSION_1_6;
}
