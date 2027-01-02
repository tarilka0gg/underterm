/*
 * What fontconfig answered: which file, at which size and drawn how, a font
 * is that was asked for by name, and the one a character is taken from that
 * the terminal's own font lacks. Finding that out means reading all of the
 * configuration, a third of the time a window takes to come up, and memory
 * for as long as it is open. So the answers are kept in a file
 * ($XDG_CACHE_HOME/underterm/fonts), and fontconfig is asked only what is
 * not in it.
 *
 * They hold as long as nothing they depend on changed: the file begins with
 * the version of fontconfig and the environment it looks at, and with every
 * file of its configuration and every directory of fonts, each with what
 * tells that it changed. After an empty line come the answers, one to a
 * line: the question, a tab, and the parts of the pattern that
 * XftFontOpenPattern and xloadfont look at.
 */
#define FONTCACHE
#define FONTSHEAD "underterm fonts 1\n"
#define FONTSMAX (128 * 1024)

static struct {
	int loaded;    /* the file was looked at */
	int asked;     /* fontconfig was */
	int nosave;    /* something changed just before that */
	char *head;    /* what the answers hold for; NULL: there are none */
	char *text;    /* the answers */
	size_t len, cap;
	size_t saved;  /* how much of them the file has */
} fonts;

static const struct { const char *name; int type; } fontparts[] = {
	{ FC_INDEX, FcTypeInteger }, { FC_PIXEL_SIZE, FcTypeDouble },
	{ FC_ANTIALIAS, FcTypeBool }, { FC_HINTING, FcTypeBool },
	{ FC_HINT_STYLE, FcTypeInteger }, { FC_AUTOHINT, FcTypeBool },
	{ FC_EMBEDDED_BITMAP, FcTypeBool }, { FC_EMBOLDEN, FcTypeBool },
	{ FC_SPACING, FcTypeInteger }, { FC_SLANT, FcTypeInteger },
	{ FC_WEIGHT, FcTypeInteger },
};

static void
strput(char **s, size_t *len, size_t *cap, const char *add)
{
	size_t n = strlen(add);

	if (*len + n + 1 > *cap) {
		*cap = (*len + n + 1) * 2;
		*s = xrealloc(*s, *cap);
	}
	memcpy(*s + *len, add, n + 1);
	*len += n;
}

static void
fontsforget(void)
{
	free(fonts.head);
	free(fonts.text);
	memset(&fonts, 0, sizeof(fonts));
}

/* The file, or the directory it is in. */
static int
fontspath(char *buf, size_t size, int dir)
{
	const char *c = getenv("XDG_CACHE_HOME"), *h = getenv("HOME");
	int n;

	if (c && c[0] == '/')
		n = snprintf(buf, size, "%s/underterm%s", c, dir ? "" : "/fonts");
	else if (h && h[0] == '/')
		n = snprintf(buf, size, "%s/.cache/underterm%s", h, dir ? "" : "/fonts");
	else
		return 0;
	return n > 0 && (size_t)n < size;
}

static char *
fontsread(size_t *len)
{
	char path[PATH_MAX], *s = NULL;
	struct stat st;
	ssize_t n;
	int fd;

	if (!fontspath(path, sizeof(path), 0) ||
	    (fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK)) < 0)
		return NULL;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
	    st.st_size <= 4 * FONTSMAX) {
		s = xmalloc(st.st_size + 1);
		if ((n = read(fd, s, st.st_size)) <= 0 || memchr(s, 0, n)) {
			free(s);
			s = NULL;
		} else {
			s[n] = '\0';
			*len = n;
		}
	}
	close(fd);
	return s;
}

/* The version and the environment the answers depend on, as one line. */
static char *
fontsenv(void)
{
	static const char *const names[] = {
		"FONTCONFIG_FILE", "FONTCONFIG_PATH", "FONTCONFIG_SYSROOT",
		"FC_LANG", "LC_ALL", "LC_CTYPE", "LANG", "XDG_CURRENT_DESKTOP",
		"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS",
	};
	char num[32], *s = NULL, *p;
	const char *v;
	size_t i, len = 0, cap = 0;

	snprintf(num, sizeof(num), "%d", FcGetVersion());
	strput(&s, &len, &cap, num);
	for (i = 0; i < LEN(names); i++) {
		strput(&s, &len, &cap, "|");
		if ((v = getenv(names[i])))
			strput(&s, &len, &cap, v);
	}
	for (p = s; *p; p++) {
		if (*p == '\n')
			*p = ' ';
	}
	strput(&s, &len, &cap, "\n");
	return s;
}

/* What changes when the file or directory does; an absent one is 0. */
static void
fontsstamp(const char *path, char *buf, size_t size, time_t *newest)
{
	struct stat st;

	if (stat(path, &st) < 0) {
		snprintf(buf, size, "0");
		return;
	}
	if (newest && st.st_mtim.tv_sec > *newest)
		*newest = st.st_mtim.tv_sec;
	snprintf(buf, size, "%lld.%09ld,%lld,%llu,%llu",
			(long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec,
			(long long)st.st_size, (unsigned long long)st.st_ino,
			(unsigned long long)st.st_dev);
}

/* Whether everything the head names is as it was; it ends at `end`. */
static int
fontscurrent(const char *head, const char *end)
{
	char *env, stamp[128], path[PATH_MAX];
	const char *p, *sp, *nl;
	size_t n;
	int ok;

	if (strncmp(head, FONTSHEAD, strlen(FONTSHEAD)))
		return 0;
	p = head + strlen(FONTSHEAD);
	env = fontsenv();
	n = strlen(env);
	ok = (size_t)(end - p) >= n && !strncmp(p, env, n);
	free(env);
	for (p += n; ok && p < end; p = nl + 1) {
		if (!(nl = memchr(p, '\n', end - p)) ||
		    !(sp = memchr(p, ' ', nl - p)) ||
		    (size_t)(nl - sp) > sizeof(path))
			return 0;
		memcpy(path, sp + 1, nl - sp - 1);
		path[nl - sp - 1] = '\0';
		fontsstamp(path, stamp, sizeof(stamp), NULL);
		ok = strlen(stamp) == (size_t)(sp - p) && !strncmp(p, stamp, sp - p);
	}
	return ok;
}

static void
fontsload(void)
{
	char *s, *end;
	size_t len;

	fonts.loaded = 1;
	if (!(s = fontsread(&len)))
		return;
	if (s[len-1] == '\n' && (end = strstr(s, "\n\n")) && fontscurrent(s, end + 1)) {
		end += 2;
		fonts.cap = s + len + 1 - end;
		fonts.text = xmalloc(fonts.cap);
		memcpy(fonts.text, end, fonts.cap);
		fonts.saved = fonts.len = fonts.cap - 1;
		end[-1] = '\0';
		fonts.head = s;
		return;
	}
	free(s);
}

static void
fontsplace(char **s, size_t *len, size_t *cap, const char *path, time_t *newest)
{
	char stamp[128], line[PATH_MAX + 3];

	if (strchr(path, '\n'))
		fonts.nosave = 1;
	snprintf(line, sizeof(line), " %s\n", path);
	if (strstr(*s, line))
		return;
	fontsstamp(path, stamp, sizeof(stamp), newest);
	strput(s, len, cap, stamp);
	strput(s, len, cap, line);
}

/* Fontconfig is about to be asked: whatever it says holds for what its
 * configuration is made of now. */
static void
fontsask(void)
{
	static const char *const own[] = { ".fonts", ".fonts.conf", ".fonts.conf.d",
		".config/fontconfig", ".config/fontconfig/conf.d",
		".config/fontconfig/fonts.conf", ".local/share/fonts" };
	char *head = NULL, *env, path[PATH_MAX], *p;
	const char *h = getenv("HOME");
	FcStrList *(*const lists[])(FcConfig *) = { FcConfigGetConfigFiles,
		FcConfigGetFontDirs };
	FcStrList *l;
	FcChar8 *f;
	size_t i, len = 0, cap = 0;
	time_t start = time(NULL), newest = 0;

	if (fonts.asked)
		return;
	fonts.asked = 1;
	if (!FcInit())
		die("could not init fontconfig.\n");
	strput(&head, &len, &cap, FONTSHEAD);
	env = fontsenv();
	strput(&head, &len, &cap, env);
	free(env);
	for (i = 0; i < LEN(lists); i++) {
		if (!(l = lists[i](NULL)))
			continue;
		while ((f = FcStrListNext(l))) {
			fontsplace(&head, &len, &cap, (char *)f, &newest);
			/* a file of the configuration may come to be beside
			 * another (not in the home directory, which changes
			 * all the time: see own) */
			snprintf(path, sizeof(path), "%s", (char *)f);
			if (i == 0 && (p = strrchr(path, '/')) && p > path) {
				*p = '\0';
				if (!h || strcmp(path, h))
					fontsplace(&head, &len, &cap, path, &newest);
			}
		}
		FcStrListDone(l);
	}
	for (i = 0; h && i < LEN(own); i++) {
		snprintf(path, sizeof(path), "%s/%s", h, own[i]);
		fontsplace(&head, &len, &cap, path, &newest);
	}
	/* (what changed a moment ago may have done so after it was read) */
	if (newest >= start - 2)
		fonts.nosave = 1;
	if (fonts.head && !strcmp(fonts.head, head)) {
		free(head);
		return;
	}
	free(fonts.head);
	fonts.head = head;
	fonts.len = fonts.saved = 0;
}

/* The question as a line of the file has it: the font asked for, at which
 * scale, and the character if it is for one. */
static int
fontsquestion(char *buf, size_t size, FcPattern *p, Rune r, int want)
{
	FcChar8 *name = FcNameUnparse(p);
	double px = 0, pt = 0;
	int n;

	if (!name)
		return 0;
	FcPatternGetDouble(p, FC_PIXEL_SIZE, 0, &px);
	FcPatternGetDouble(p, FC_SIZE, 0, &pt);
	n = snprintf(buf, size, "%s|%.17g|%.17g|%d|%x|%d\t", (char *)name, px, pt,
			xw.scale, (uint)r, want);
	free(name);
	return n > 1 && (size_t)n < size && !strchr(buf, '\n') &&
		strchr(buf, '\t') == buf + n - 1;
}

/* The font that was the answer the last time, opened; NULL: not known. */
static XftFont *
fontknown(FcPattern *asked, Rune r, int want)
{
	char q[2048], file[PATH_MAX], *l, *e;
	size_t n, i;
	double v[LEN(fontparts)];
	FcPattern *p;
	FcMatrix m;
	XftFont *f;
	int set;

	if (!fonts.loaded)
		fontsload();
	if (!fonts.len || !fontsquestion(q, sizeof(q), asked, r, want))
		return NULL;
	/* the last one: it was asked for again when an earlier one was no good */
	n = strlen(q);
	for (l = NULL, e = fonts.text; e && *e; e = strchr(e, '\n')) {
		e += *e == '\n';
		if (!strncmp(e, q, n))
			l = e + n;
	}
	if (!l)
		return NULL;
	if (!(e = strchr(l, '\t')) || !strchr(e, '\n') || e - l >= (ssize_t)sizeof(file) ||
	    memchr(l, '\n', e - l))
		return NULL;
	memcpy(file, l, e - l);
	file[e - l] = '\0';

	p = FcPatternCreate();
	FcPatternAddString(p, FC_FILE, (FcChar8 *)file);
	for (i = 0, l = e; i < LEN(fontparts) && *l == '\t'; i++) {
		if (*++l == '-' && (l[1] == '\t' || l[1] == '\n')) {
			l++;
			continue;
		}
		v[i] = strtod(l, &l);
		if (fontparts[i].type == FcTypeDouble)
			FcPatternAddDouble(p, fontparts[i].name, v[i]);
		else if (fontparts[i].type == FcTypeBool)
			FcPatternAddBool(p, fontparts[i].name, (int)v[i]);
		else
			FcPatternAddInteger(p, fontparts[i].name, (int)v[i]);
	}
	set = sscanf(l, "\t%lf %lf %lf %lf", &m.xx, &m.xy, &m.yx, &m.yy);
	if (set == 4)
		FcPatternAddMatrix(p, FC_MATRIX, &m);
	if (i < LEN(fontparts) || *l != '\t' ||
	    !(f = XftFontOpenPattern(xw.dpy, p))) {
		FcPatternDestroy(p);
		return NULL;
	}
	return f;
}

/* That is the answer. */
static void
fonttell(FcPattern *asked, Rune r, int want, FcPattern *p)
{
	char q[2048], num[128];
	FcChar8 *file;
	FcMatrix *m;
	FcBool b;
	size_t i;
	double d;
	int n;

	if (!fonts.head || fonts.nosave || fonts.len > FONTSMAX ||
	    FcPatternGetString(p, FC_FILE, 0, &file) != FcResultMatch ||
	    strpbrk((char *)file, "\t\n") ||
	    !fontsquestion(q, sizeof(q), asked, r, want))
		return;
	strput(&fonts.text, &fonts.len, &fonts.cap, q);
	strput(&fonts.text, &fonts.len, &fonts.cap, (char *)file);
	for (i = 0; i < LEN(fontparts); i++) {
		snprintf(num, sizeof(num), "\t-");
		if (fontparts[i].type == FcTypeDouble) {
			if (FcPatternGetDouble(p, fontparts[i].name, 0, &d) == FcResultMatch)
				snprintf(num, sizeof(num), "\t%.17g", d);
		} else if (fontparts[i].type == FcTypeBool) {
			if (FcPatternGetBool(p, fontparts[i].name, 0, &b) == FcResultMatch)
				snprintf(num, sizeof(num), "\t%d", (int)b);
		} else if (FcPatternGetInteger(p, fontparts[i].name, 0, &n) == FcResultMatch) {
			snprintf(num, sizeof(num), "\t%d", n);
		}
		strput(&fonts.text, &fonts.len, &fonts.cap, num);
	}
	snprintf(num, sizeof(num), "\t-\n");
	if (FcPatternGetMatrix(p, FC_MATRIX, 0, &m) == FcResultMatch)
		snprintf(num, sizeof(num), "\t%.17g %.17g %.17g %.17g\n",
				m->xx, m->xy, m->yx, m->yy);
	strput(&fonts.text, &fonts.len, &fonts.cap, num);
}

/* The answers that are new go to the file: when nothing else is to be done. */
static void
fontssave(void)
{
	char path[PATH_MAX], tmp[PATH_MAX + 8], *s, *p;
	size_t len, hlen, n;
	int fd, same = 0, ok;

	if (fonts.len == fonts.saved || fonts.nosave || !fonts.head ||
	    !fontspath(path, sizeof(path), 0))
		return;
	n = fonts.len - fonts.saved;
	hlen = strlen(fonts.head);
	if ((s = fontsread(&len))) {
		same = len > hlen && !strncmp(s, fonts.head, hlen) &&
			s[hlen] == '\n' && s[len-1] == '\n' && len + n <= FONTSMAX;
		free(s);
	}
	if (same) {
		if ((fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC)) >= 0) {
			if (write(fd, fonts.text + fonts.saved, n) != (ssize_t)n)
				fonts.nosave = 1;
			close(fd);
		}
		fonts.saved = fonts.len;
		return;
	}
	/* a new file, of what this window knows, if that still holds */
	fonts.saved = fonts.len;
	if (!fontscurrent(fonts.head, fonts.head + hlen)) {
		fonts.nosave = 1;
		return;
	}
	if (fontspath(tmp, PATH_MAX, 1)) {
		if ((p = strrchr(tmp, '/'))) {
			*p = '\0';
			mkdir(tmp, 0700);
			*p = '/';
		}
		mkdir(tmp, 0700);
	}
	snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
	if ((fd = mkstemp(tmp)) < 0)
		return;
	ok = write(fd, fonts.head, hlen) == (ssize_t)hlen && write(fd, "\n", 1) == 1 &&
		write(fd, fonts.text, fonts.len) == (ssize_t)fonts.len;
	close(fd);
	if (!ok || rename(tmp, path) < 0)
		unlink(tmp);
}
