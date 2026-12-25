/* The messages between a keeper and its clients, see proto.h. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "proto.h"

/* how deep objects and arrays may lie in each other */
#define JSONDEEP 8

unsigned char *
buf_more(Buf *b, size_t n)
{
	unsigned char *p;
	size_t cap;

	if (!b->p || b->cap - b->n < n) {
		cap = b->cap * 2 > b->n + n ? b->cap * 2 : b->n + n + 256;
		if (!(p = realloc(b->p, cap))) {
			if (write(2, "keeper: out of memory\n", 22) < 0)
				_exit(1);
			_exit(1);
		}
		b->p = p;
		b->cap = cap;
	}
	b->n += n;
	return b->p + b->n - n;
}

static void
add(Buf *b, const void *p, size_t n)
{
	memcpy(buf_more(b, n), p, n);
}

void
buf_printf(Buf *b, const char *fmt, ...)
{
	char s[1024];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	add(b, s, n < (int)sizeof(s) ? n : (int)sizeof(s) - 1);
}

size_t
msg_begin(Buf *b, int kind)
{
	size_t at = b->n;

	buf_more(b, 5)[4] = kind;
	return at;
}

void
msg_end(Buf *b, size_t at)
{
	put32(b->p + at, b->n - at - 4);
}

/* ---- UTF-8 ---- */

size_t
utf8_put(uint32_t u, unsigned char *s)
{
	int len = u < 0x80 ? 1 : u < 0x800 ? 2 : u < 0x10000 ? 3 : 4, i;

	for (i = len - 1; i > 0; i--, u >>= 6)
		s[i] = 0x80 | (u & 0x3f);
	s[0] = len == 1 ? u : (0xf00 >> len & 0xff) | u;
	return len;
}

size_t
utf8_rune(const unsigned char *s, size_t n, uint32_t *u)
{
	static const uint32_t least[] = { 0, 0, 0x80, 0x800, 0x10000 };
	size_t i, len = !n ? 0 : *s < 0x80 ? 1 : (*s & 0xe0) == 0xc0 ? 2 : (*s & 0xf0) == 0xe0 ? 3 :
		(*s & 0xf8) == 0xf0 ? 4 : 0;

	if (!len || len > n)
		return 0;
	*u = len == 1 ? *s : *s & (0x7f >> len);
	for (i = 1; i < len; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
		*u = *u << 6 | (s[i] & 0x3f);
	}
	return *u < least[len] || *u > 0x10ffff || (*u >= 0xd800 && *u < 0xe000) ? 0 : len;
}

/* ---- JSON ---- */

void
json_text(Buf *b, const char *str, size_t n)
{
	const unsigned char *s = (const unsigned char *)str;
	size_t len;
	uint32_t u;

	add(b, "\"", 1);
	for (; n > 0; s += len, n -= len) {
		if (!(len = utf8_rune(s, n, &u))) {
			len = 1;
			add(b, "\xef\xbf\xbd", 3);
		} else if (u == '\n' || u == '\t') {
			add(b, u == '\n' ? "\\n" : "\\t", 2);
		} else if (u < ' ' || (u >= 0x7f && u < 0xa0)) {
			continue;
		} else if (u == '"' || u == '\\') {
			add(b, "\\", 1);
			add(b, s, 1);
		} else {
			add(b, s, len);
		}
	}
	add(b, "\"", 1);
}

typedef struct {
	const unsigned char *s, *end;
	char *text;             /* room for the longest text there can be */
	JsonMember *fn;
	void *arg;
} Json;

static int
space(Json *j)
{
	while (j->s < j->end && (*j->s == ' ' || *j->s == '\t' || *j->s == '\n' || *j->s == '\r'))
		j->s++;
	return j->s < j->end ? *j->s : -1;
}

/* four hex digits */
static int
hex4(Json *j, uint32_t *v)
{
	int i, c, low;

	if (j->end - j->s < 4)
		return -1;
	for (*v = i = 0; i < 4; i++) {
		c = *j->s++;
		low = c | 32;
		if (c >= '0' && c <= '9')
			*v = *v << 4 | (c - '0');
		else if (low >= 'a' && low <= 'f')
			*v = *v << 4 | (low - 'a' + 10);
		else
			return -1;
	}
	return 0;
}

/* A text, decoded, to out (never longer than what it was written with). */
static int
text(Json *j, char *out)
{
	uint32_t u, low;
	size_t len;
	int c;

	j->s++;
	while (j->s < j->end && *j->s != '"') {
		if (*j->s < ' ')
			return -1;
		if (*j->s != '\\') {
			if (!(len = utf8_rune(j->s, j->end - j->s, &u)))
				return -1;
			memcpy(out, j->s, len);
			out += len;
			j->s += len;
			continue;
		}
		if (++j->s >= j->end)
			return -1;
		switch (c = *j->s++) {
		case '"': case '\\': case '/':
			*out++ = c;
			continue;
		case 'b': *out++ = '\b'; continue;
		case 'f': *out++ = '\f'; continue;
		case 'n': *out++ = '\n'; continue;
		case 'r': *out++ = '\r'; continue;
		case 't': *out++ = '\t'; continue;
		case 'u':
			break;
		default:
			return -1;
		}
		if (hex4(j, &u))
			return -1;
		if (u >= 0xd800 && u < 0xdc00) {
			if (j->end - j->s < 6 || j->s[0] != '\\' || j->s[1] != 'u')
				return -1;
			j->s += 2;
			if (hex4(j, &low) || low < 0xdc00 || low > 0xdfff)
				return -1;
			u = 0x10000 + ((u - 0xd800) << 10) + (low - 0xdc00);
		} else if (u >= 0xdc00 && u < 0xe000) {
			return -1;
		}
		/* a text ends at its first 0 here: such a character is not taken */
		if (!u)
			return -1;
		if (u < 0x80) {
			*out++ = u;
		} else if (u < 0x800) {
			*out++ = 0xc0 | u >> 6;
			*out++ = 0x80 | (u & 0x3f);
		} else if (u < 0x10000) {
			*out++ = 0xe0 | u >> 12;
			*out++ = 0x80 | (u >> 6 & 0x3f);
			*out++ = 0x80 | (u & 0x3f);
		} else {
			*out++ = 0xf0 | u >> 18;
			*out++ = 0x80 | (u >> 12 & 0x3f);
			*out++ = 0x80 | (u >> 6 & 0x3f);
			*out++ = 0x80 | (u & 0x3f);
		}
	}
	if (j->s >= j->end)
		return -1;
	j->s++;
	*out = '\0';
	return 0;
}

static int
number(Json *j, double *num)
{
	char s[40], *e;
	size_t n = 0;

	while (j->s < j->end && n < sizeof(s) - 1 && *j->s && strchr("+-.0123456789eE", *j->s))
		s[n++] = *j->s++;
	s[n] = '\0';
	*num = strtod(s, &e);
	return n && !*e ? 0 : -1;
}

static int
word(Json *j, const char *w)
{
	size_t n = strlen(w);

	if ((size_t)(j->end - j->s) < n || memcmp(j->s, w, n))
		return -1;
	j->s += n;
	return 0;
}

/* The value that begins here: the member called name, NULL when nobody wants to know. */
static int
value(Json *j, const char *name, int deep)
{
	char inner[128];
	double num = 0;
	int c = space(j), end = c == '{' ? '}' : ']', first = 1, kind, next, n;

	if (deep > JSONDEEP)
		return -1;
	if (c == '{' || c == '[') {
		j->s++;
		if (c == '[' && name)
			j->fn(j->arg, name, '[', "", 0);
		for (;; first = 0) {
			next = space(j);
			if (next == end) {
				j->s++;
				return 0;
			}
			if (!first) {
				if (next != ',')
					return -1;
				j->s++;
				if ((next = space(j)) == end)
					return -1;
			}
			if (c == '[') {
				if (value(j, NULL, deep + 1))
					return -1;
				continue;
			}
			if (next != '"' || text(j, j->text) || space(j) != ':')
				return -1;
			j->s++;
			n = name ? snprintf(inner, sizeof(inner), "%s%s%s", name, *name ? "." : "", j->text) : 0;
			if (value(j, name && n < (int)sizeof(inner) ? inner : NULL, deep + 1))
				return -1;
		}
	}
	j->text[0] = '\0';
	if (c == '"') {
		kind = 's';
		if (text(j, j->text))
			return -1;
	} else if (c == 't' || c == 'f') {
		kind = 'b';
		num = c == 't';
		if (word(j, c == 't' ? "true" : "false"))
			return -1;
	} else if (c == 'n') {
		kind = '0';
		if (word(j, "null"))
			return -1;
	} else {
		kind = 'n';
		if (c < 0 || number(j, &num))
			return -1;
	}
	if (name)
		j->fn(j->arg, name, kind, j->text, num);
	return 0;
}

int
json_read(const void *s, size_t n, JsonMember *fn, void *arg)
{
	Json j = { .s = s, .end = (const unsigned char *)s + n, .fn = fn, .arg = arg };
	Buf room = { 0 };
	int r = -1;

	j.text = (char *)buf_more(&room, n + 1);
	if (space(&j) == '{' && !value(&j, "", 0) && space(&j) < 0)
		r = 0;
	free(room.p);
	return r;
}
