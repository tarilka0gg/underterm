/* Where the sessions of ut-keeper are: a socket each for clients (ID.sock) and one to ask and to end it (ID.ctl). */
#ifndef UT_WHERE_H
#define UT_WHERE_H

#include <stddef.h>
#include <sys/types.h>

/* The folder, made when it is not there; NULL when it cannot be trusted (why is on stderr). */
const char *where_dir(void);
/* Connects to a unix socket, however long its path is. -1, errno says why not. */
int where_connect(const char *path);
/* Makes one that only this user can open, instead of one nobody listens at any more. */
int where_listen(const char *path);
/* Whether this user can be told from others at all: not in a user namespace that has no number for it. */
int where_known(void);
/* The user at the other end of a connection. (uid_t)-1: not known. */
uid_t where_peer(int fd);
/* Asks a session (by its .ctl): 'L' how it is, 'Z' to end. The answer, a JSON text to be freed, or NULL. */
char *where_ask(const char *path, int what);
/* Calls fn for every session there is, with its id and what it answered. */
void where_each(void (*fn)(void *arg, const char *id, const char *json), void *arg);

#endif
