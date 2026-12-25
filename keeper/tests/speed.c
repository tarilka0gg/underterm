/*
 * What measure.py measures with: a client of a keeper that is as fast as one
 * can be, and the same things done on a bare pty, for comparison.
 *
 *   speed read COMMAND...          runs it on a pty, reads that and throws it away: bytes, seconds, and the
 *                                  processor's seconds that the reading took
 *   speed keys N GAP KEYS COMMAND...  ... and types N keys, each GAP to 2 GAP ms after the one before: the µs until
 *                                  its echo is read, one line each. KEYS: "x", or "x-" for x and backspace in turn
 *                                  (so a shell's line stays short)
 *   speed keys N GAP KEYS @SOCKET  the same through a keeper: until the frame has come that shows it
 *   speed watch SOCKET             a client that takes every frame at once, until the session ends: frames, bytes
 *   speed first SOCKET             the µs until a new client has its first frame, and the bytes of that
 *   speed start COMMAND...         runs "ut-keeper new" (or whatever prints a line and the socket's path is $UT_PATH):
 *                                  µs until that line, and until a client shows the "hello" that the session's
 *                                  program printed; and the line
 *   speed startbare COMMAND...     runs it on a pty: µs until something comes
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static unsigned char in[32 << 20];
static size_t nin;
static uint32_t frame, written, pushes;
static size_t framebytes;
static int ended;

static double
now(void) /* µs */
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static void
die(const char *what)
{
	perror(what);
	exit(1);
}

/* ---- a bare pty ---- */

static pid_t child;

static int
run(char **argv)
{
	struct winsize w = { 40, 120, 0, 0 };
	int fd;

	if ((child = forkpty(&fd, NULL, NULL, &w)) < 0)
		die("forkpty");
	if (!child) {
		execvp(argv[0], argv);
		_exit(127);
	}
	return fd;
}

static int
bareread(char **argv)
{
	int fd = run(argv);
	double begin = now();
	struct rusage u;
	long long all = 0;
	ssize_t r;

	while ((r = read(fd, in, 64 << 10)) > 0 || (r < 0 && errno == EINTR))
		all += r > 0 ? r : 0;
	begin = now() - begin;
	waitpid(child, NULL, 0);
	getrusage(RUSAGE_SELF, &u);
	printf("%lld %.6f %.6f\n", all, begin / 1e6, u.ru_utime.tv_sec + u.ru_stime.tv_sec +
	       (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6);
	return 0;
}

/* Reads until nothing has come for so many ms. */
static size_t
quiet(int fd, int ms)
{
	struct pollfd p = { fd, POLLIN, 0 };
	size_t all = 0;
	ssize_t r;

	while (poll(&p, 1, ms) > 0) {
		if ((r = read(fd, in, 64 << 10)) <= 0)
			exit(1);
		all += r;
	}
	return all;
}

/* ---- a client ---- */

static void
sendall(int fd, const void *p, size_t n)
{
	ssize_t r;

	for (; n > 0; p = (const char *)p + r, n -= r) {
		if ((r = send(fd, p, n, MSG_NOSIGNAL)) <= 0) {
			if (errno == EPIPE)
				return; /* the session ended: reading tells */
			die("send");
		}
	}
}

static void
tell(int fd, int kind, const void *p, uint32_t n)
{
	unsigned char b[4096];

	memcpy(b, &(uint32_t){ n + 1 }, 4);
	b[4] = kind;
	memcpy(b + 5, p, n);
	sendall(fd, b, n + 5);
}

static int
enter(const char *path)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	char hello[256];

	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)))
		die(path);
	snprintf(hello, sizeof(hello), "{\"v\":1,\"cid\":\"%08x%08x%08x%08x\",\"cols\":120,\"rows\":40,\"cw\":9,\"ch\":18,"
	         "\"write\":true,\"push\":%u,\"pictures\":true,\"name\":\"speed\"}", getpid(), (unsigned)now(), 1, 2, pushes);
	tell(fd, 1, hello, strlen(hello));
	return fd;
}

/* The next message; its bytes are in `in` until the next call. Frames are
 * acknowledged. 0: none came in so many ms. */
static int
hear(int fd, int ms, unsigned char **p, size_t *n)
{
	static size_t used;
	struct pollfd pfd = { fd, POLLIN, 0 };
	uint32_t len;
	ssize_t r;

	memmove(in, in + used, nin -= used);
	used = 0;
	for (;;) {
		if (nin >= 4 && (memcpy(&len, in, 4), nin >= 4 + (size_t)len)) {
			*p = in + 5;
			*n = len - 1;
			used = 4 + len;
			if (in[4] == 0x82) {
				memcpy(&frame, *p, 4);
				memcpy(&written, *p + 8, 4);
				framebytes += len + 4;
				tell(fd, 5, &frame, 4);
			}
			ended |= in[4] == 0x87;
			return in[4];
		}
		r = poll(&pfd, 1, ms);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return 0;
		if ((r = recv(fd, in + nin, sizeof(in) - nin, 0)) <= 0) {
			ended = 1;
			return 0;
		}
		nin += r;
	}
}

/* ---- */

static int
keys(int n, int gap, const char *which, char **argv)
{
	int bare = argv[0][0] != '@', fd = bare ? run(argv) : enter(argv[0] + 1), i;
	unsigned char msg[5], *p;
	double begin, took, until;
	uint32_t serial;
	size_t len;

	srandom(1);
	/* the program starts, the first frames come */
	if (bare)
		quiet(fd, 500);
	else
		while (hear(fd, 500, &p, &len))
			;
	for (i = 0; i < n; i++) {
		until = now() + (gap + random() % gap) * 1e3;
		while (now() < until) {
			if (bare)
				quiet(fd, (until - now()) / 1e3 + 1);
			else
				hear(fd, (until - now()) / 1e3 + 1, &p, &len);
		}
		serial = i + 1;
		memcpy(msg, &serial, 4);
		msg[4] = i & 1 && which[1] ? 0x7f : which[0];
		begin = now();
		if (bare) {
			if (write(fd, msg + 4, 1) != 1 || read(fd, in, 4096) <= 0)
				die("pty");
			took = now() - begin;
		} else {
			tell(fd, 2, msg, 5);
			do {
				if (!hear(fd, 3000, &p, &len) || ended) {
					fprintf(stderr, "no frame shows key %d\n", i);
					return 1;
				}
				took = now() - begin;
			} while (in[4] != 0x82 || written < serial || len <= 32);
		}
		printf("%.1f\n", took);
	}
	if (bare)
		kill(child, SIGKILL);
	return 0;
}

static int
watch(const char *path)
{
	int fd = enter(path);
	unsigned char *p;
	size_t n;

	while (!ended)
		hear(fd, -1, &p, &n);
	printf("%u %zu\n", frame, framebytes);
	return 0;
}

static int
first(const char *path)
{
	double begin = now();
	int fd = enter(path);
	unsigned char *p;
	size_t n;

	while (!frame && !ended)
		hear(fd, 5000, &p, &n);
	printf("%.1f %zu\n", now() - begin, framebytes);
	return !frame;
}

static int
start(char **argv)
{
	double begin = now(), line, shown = 0;
	unsigned char *p;
	char c, id[256] = "";
	int out[2], fd;
	size_t n;

	if (pipe2(out, O_CLOEXEC))
		die("pipe");
	if (!(child = fork())) {
		dup2(out[1], 1);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(out[1]);
	for (n = 0; read(out[0], &c, 1) == 1 && c != '\n' && n < sizeof(id) - 1;)
		id[n++] = c;
	line = now() - begin;
	fd = enter(getenv("UT_PATH"));
	while (!shown && !ended) {
		if (hear(fd, 5000, &p, &n) == 0x82 && memmem(p, n, "hello", 5))
			shown = now() - begin;
	}
	printf("%.1f %.1f %s\n", line, shown, id);
	return !shown;
}

static int
startbare(char **argv)
{
	double begin = now();
	int fd = run(argv);

	if (read(fd, in, 4096) <= 0)
		return 1;
	printf("%.1f\n", now() - begin);
	kill(child, SIGKILL);
	return 0;
}

int
main(int argc, char **argv)
{
	const char *what = argc > 2 ? argv[1] : "";

	if (getenv("UT_PUSH"))
		pushes = atoi(getenv("UT_PUSH"));
	if (!strcmp(what, "read"))
		return bareread(argv + 2);
	if (!strcmp(what, "keys") && argc > 5)
		return keys(atoi(argv[2]), atoi(argv[3]), argv[4], argv + 5);
	if (!strcmp(what, "watch"))
		return watch(argv[2]);
	if (!strcmp(what, "first"))
		return first(argv[2]);
	if (!strcmp(what, "start"))
		return start(argv + 2);
	if (!strcmp(what, "startbare"))
		return startbare(argv + 2);
	fprintf(stderr, "usage: see the top of speed.c\n");
	return 2;
}
