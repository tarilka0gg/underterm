/*
 * The messages between a keeper and its clients (notes/design.md, section 3),
 * and the little JSON they need. On a unix socket each has a u32 length, its
 * kind byte counted, before it.
 */
#ifndef UT_PROTO_H
#define UT_PROTO_H

#include <stddef.h>
#include <stdint.h>

#include "frame.h" /* Buf */

enum {
	/* from a client */
	M_HELLO = 0x01,
	M_INPUT,
	M_PASTE,
	M_RESIZE,
	M_ACK,
	M_ROWS,
	M_PING,
	M_FOCUS,
	M_PICTURE,
	M_FIND,
	/* from the keeper */
	K_WELCOME = 0x81,
	K_FRAME,
	K_ROWS,
	K_PONG,
	K_EVENT,
	K_PICTURE,
	K_END,
	K_FOUND,
	K_ERROR = 0x8f
};

enum {
	CLIENTMSG = 1 << 20,    /* the longest message of a client, */
	KEEPERMSG = 16 << 20,   /* and of a keeper */
	FRAMEHEAD = 32,         /* a frame's header */
	FRAME_ALT = 1,          /* its flags: the alternate screen, */
	FRAME_MORE = 2,         /* the program has printed more already, */
	FRAME_SECRET = 4,       /* the terminal does not show what is typed: a password */
	FRAME_CUT = 8           /* the next one goes on with this one: not all of the screen is right yet */
};

static inline void
put16(unsigned char *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
}

static inline void
put32(unsigned char *p, uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

static inline uint32_t
get16(const unsigned char *p)
{
	return p[0] | p[1] << 8;
}

static inline uint32_t
get32(const unsigned char *p)
{
	return get16(p) | get16(p + 2) << 16;
}

/* n bytes more at the end of b, to be filled in */
unsigned char *buf_more(Buf *b, size_t n);
__attribute__((format(printf, 2, 3))) void buf_printf(Buf *b, const char *fmt, ...);

/* The length of the character at s, 0 when it is no UTF-8 (nor one that is cut off, too long, or half a pair). */
size_t utf8_rune(const unsigned char *s, size_t n, uint32_t *u);
/* Writes one, 4 bytes at most. Its length. */
size_t utf8_put(uint32_t u, unsigned char *s);

/* A message begins at the end of b: where, for msg_end to fill in its length. */
size_t msg_begin(Buf *b, int kind);
void msg_end(Buf *b, size_t at);

/*
 * One member of a JSON object: its name (with those of the objects it is in,
 * "theme.fg"), and its value: 's' text, 'n' a number, 'b' true or false (num
 * is 1 or 0), '0' null, '[' an array (what is in it is not told).
 */
typedef void JsonMember(void *arg, const char *name, int kind, const char *text, double num);
/* Reads one object and nothing after it. -1: it is none. (What came before the error has been told.) */
int json_read(const void *s, size_t n, JsonMember *fn, void *arg);
/* Text as a JSON string, quotes and all: control characters are left out, what is no UTF-8 becomes U+FFFD. */
void json_text(Buf *b, const char *s, size_t n);

#endif
