/*
 * The keeper: underterm's core without a window, one process for each
 * terminal session. It always reads the program's terminal, remembers the
 * screen and the scrollback, answers the program's questions, and tells any
 * number of clients what changed. A client may come and go as it likes.
 *
 * keeper_run is all of it. It is given two descriptors and opens nothing
 * itself: whoever starts it (rig-run's holder, ut-keeper) makes the terminal,
 * decides who may connect, and hands the connections over.
 */
#ifndef UT_KEEPER_H
#define UT_KEEPER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* how much of the sandbox there has to be (sandbox.c) */
enum {
	/* All of it, or keeper_run fails before it reads a byte. But a kernel may have no Landlock, or have it built in
	 * and not switched on, as Proxmox' has: then the others stand without it. That is said once on stderr, and
	 * in "walls" below */
	KEEPER_SANDBOX,
	KEEPER_SANDBOX_WEAK,    /* what this kernel lets it have, but the filter of system calls */
	KEEPER_SANDBOX_OFF      /* none: for a debugger or a sanitizer */
};

/* A field that is 0 (or NULL) means its default. */
struct keeper_options {
	int master;             /* the terminal's master side */
	int parent;             /* a unix stream socket to whoever started it, see below */
	const char *id;         /* the session's id and name, for the clients to see */
	const char *name;
	int cols, rows;         /* the size at the start; default: what the terminal has */
	int linger;             /* seconds the last screen is kept for a client to come and see it, when
	                         * the program ended with none there; default: not at all */
	int clipboard;          /* 1: a program may set the clipboard of the client that types (OSC 52) */
	int sandbox;            /* KEEPER_SANDBOX... */
	int selftest;           /* 1: try to break out of the sandbox, say on stderr how it went, and return */
	size_t histbytes;       /* the memory the scrollback takes; default 32 MiB */
	int histrows;           /* ... and rows at most, whatever their width; default and most: 500000 */
	size_t picturebytes;    /* the memory pictures take; default 64 MiB */
	int clients;            /* connections at a time; default and most: 32 */
	/* The pace of the frames. */
	int ahead;              /* frames on the way to a client, not yet acknowledged; default 2. One more goes for
	                         * a key's answer; but after so many bytes that a slow line is busy with them, none */
	int interval;           /* ms between frames while output keeps coming; default 8, -1: none */
	int roundtrip;          /* ... or this part of the client's round trip, in percent; default 50, -1: none */
	int settle;             /* ms a program has to answer a key before a frame says it did not; default 50 */
	size_t cut;             /* a frame ends after the row with which it has so many bytes, and the next one goes
	                         * on from there: for slow lines, where a picture is long on its way. Default and most:
	                         * 8 MiB */
	int again;              /* 1: the keeper before this one died: the program is made to draw its screen again
	                         * (the terminal has a row more for a moment, a second at most) */
	const char *term;       /* TERM as the program has it, for the clients to know; default: not told */
};

/*
 * Runs a session until it is over: in a process of its own, which it shuts
 * into a sandbox. Returns 0 when it ended as it was told to, 1 when it could
 * not start (why is on stderr).
 *
 * What the parent writes to its end of the socket. Numbers are little-endian,
 * the length is the JSON's:
 *   'C' u32 length, JSON {"write":true,"client":3}, with one descriptor
 *       (SCM_RIGHTS): a client's connection. Without write it may only watch.
 *   'X' u32 length, JSON {"status":0} or {"signal":9}: the program ended.
 *   'Q' (nothing else): hang up now.
 * What it reads, whenever any of it changes:
 *   'U' u32 length, JSON {"clients":2,"cols":120,"rows":40,"title":"...","walls":"namespaces landlock syscalls"}
 *       The title comes from the program: nobody may take it for more than text.
 *       walls: what the sandbox is made of here; one that is missing is not named.
 */
int keeper_run(const struct keeper_options *);

#ifdef __cplusplus
}
#endif
#endif
