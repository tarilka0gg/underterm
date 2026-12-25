/* The sandbox a keeper shuts itself into, see sandbox.c. */
#ifndef UT_SANDBOX_H
#define UT_SANDBOX_H

/*
 * Before the first byte of a program is read. Only the descriptors 0 to 2 and
 * the two given stay open. level: KEEPER_SANDBOX... Returns -1 when what that
 * level asks for is not to be had; why is on stderr.
 * selftest: tries to break out after each layer and says how it went. Then it
 * returns how many things were possible in the end.
 */
int sandbox_enter(int master, int parent, int level, int selftest);

/* What it is made of here: "namespaces landlock syscalls" when it is all there. */
const char *sandbox_walls(void);

/* The name of the abstract socket the self-test tries to reach, made by the process that starts it. */
#define SELFTEST_SOCKET "ut-keeper-selftest-%d"

#endif
