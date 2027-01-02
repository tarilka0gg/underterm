#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "ipc.h"

extern char **environ;

struct buf {
	unsigned char *p;
	size_t len, cap;
};

static void
die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	exit(220);
}

static void
grow(struct buf *b, size_t need)
{
	size_t cap = b->cap ? b->cap : 1024;
	unsigned char *p;

	while (cap < b->len + need)
		cap *= 2;
	if (cap > UTERM_IPC_MAXREQ)
		die("undertermclient: request is too big\n");
	if (!(p = realloc(b->p, cap)))
		die("undertermclient: out of memory\n");
	b->p = p;
	b->cap = cap;
}

static void
put_u32(struct buf *b, uint32_t v)
{
	grow(b, 4);
	memcpy(b->p + b->len, &v, 4);
	b->len += 4;
}

static void
put_str(struct buf *b, const char *s)
{
	size_t n = strlen(s);

	if (n > UTERM_IPC_MAXSTR || b->len + 4 + n > UTERM_IPC_MAXREQ)
		die("undertermclient: request is too big\n");
	put_u32(b, (uint32_t)n);
	grow(b, n);
	memcpy(b->p + b->len, s, n);
	b->len += n;
}

static int
default_socket(const char *xdg, const char *wl, char *buf, size_t size)
{
	if (!xdg || !*xdg)
		return 0;
	if (wl && *wl)
		return snprintf(buf, size, "%s/underterm-%s.sock", xdg, wl) < (int)size;
	return snprintf(buf, size, "%s/underterm.sock", xdg) < (int)size;
}

static int
connect_first(const char *path, char *tried, size_t triedlen)
{
	struct sockaddr_un un;
	int fd;

	if (!path || strlen(path) >= sizeof(un.sun_path))
		return -1;
	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	snprintf(un.sun_path, sizeof(un.sun_path), "%s", path);
	if ((fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0)
		die("undertermclient: socket: %s\n", strerror(errno));
	if (connect(fd, (struct sockaddr *)&un, sizeof(un)) < 0) {
		if (tried && triedlen)
			snprintf(tried, triedlen, "%s", path);
		close(fd);
		return -1;
	}
	return fd;
}

static int
connect_server(const char *given)
{
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	const char *wl = getenv("WAYLAND_DISPLAY");
	char path[PATH_MAX], tried[PATH_MAX] = "";
	int fd;

	if (given && *given) {
		if ((fd = connect_first(given, tried, sizeof(tried))) >= 0)
			return fd;
		die("undertermclient: cannot connect to %s: %s\n",
				given, strerror(errno));
	}
	if (default_socket(xdg, wl, path, sizeof(path)) &&
	    (fd = connect_first(path, tried, sizeof(tried))) >= 0)
		return fd;
	if (xdg && *xdg &&
	    snprintf(path, sizeof(path), "%s/underterm.sock", xdg) < (int)sizeof(path) &&
	    (fd = connect_first(path, tried, sizeof(tried))) >= 0)
		return fd;
	die("undertermclient: no server at %s\n",
			*tried ? tried : "the default socket");
	return -1;
}

static void
write_all(int fd, const void *p, size_t len)
{
	const char *s = p;
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, s + off, len - off);
		if (n > 0) {
			off += n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		die("undertermclient: write: %s\n",
				n < 0 ? strerror(errno) : "short write");
	}
}

static void
usage(void)
{
	fprintf(stderr,
		"usage: undertermclient [-N] [-E] [-s socket] [-D dir]"
		" [underterm args ...]\n");
	exit(220);
}

int
main(int argc, char *argv[])
{
	const char *sock = NULL, *dir = NULL;
	int nowait = 0, clientenv = 0, i, envc = 0, nargv;
	struct buf b = {0};
	int fd, status;
	unsigned char reply[8];
	size_t off = 0;
	char cwd[PATH_MAX];
	uint32_t flags = 0;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!strcmp(a, "--")) {
			i++;
			break;
		}
		if (!strcmp(a, "-N") || !strcmp(a, "--no-wait")) {
			nowait = 1;
		} else if (!strcmp(a, "-E") || !strcmp(a, "--client-environment")) {
			clientenv = 1;
		} else if (!strcmp(a, "-s") || !strcmp(a, "--server-socket")) {
			if (++i >= argc)
				usage();
			sock = argv[i];
		} else if (!strncmp(a, "--server-socket=", 16)) {
			sock = a + 16;
		} else if (!strcmp(a, "-D") || !strcmp(a, "--working-directory")) {
			if (++i >= argc)
				usage();
			dir = argv[i];
		} else if (!strncmp(a, "--working-directory=", 20)) {
			dir = a + 20;
		} else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage();
		} else {
			break;
		}
	}
	if (!dir) {
		if (!getcwd(cwd, sizeof(cwd)))
			die("undertermclient: getcwd: %s\n", strerror(errno));
		dir = cwd;
	} else if (dir[0] != '/') {
		char base[PATH_MAX];

		if (!getcwd(base, sizeof(base)))
			die("undertermclient: getcwd: %s\n", strerror(errno));
		if (snprintf(cwd, sizeof(cwd), "%s/%s", base, dir) >=
		    (int)sizeof(cwd))
			die("undertermclient: working directory path is too long\n");
		dir = cwd;
	}
	if (clientenv) {
		flags |= UTERM_IPC_CLIENT_ENV;
		while (environ && environ[envc])
			envc++;
	}
	if (nowait)
		flags |= UTERM_IPC_NOWAIT;

	nargv = 1 + (argc - i);
	if (nargv > (int)UTERM_IPC_MAXARG)
		die("undertermclient: too many arguments\n");
	if (envc > (int)UTERM_IPC_MAXENV)
		die("undertermclient: too many environment variables\n");

	put_u32(&b, UTERM_IPC_MAGIC);
	put_u32(&b, flags);
	put_u32(&b, (uint32_t)nargv);
	put_u32(&b, (uint32_t)envc);
	put_str(&b, dir);
	put_str(&b, "underterm");
	for (; i < argc; i++)
		put_str(&b, argv[i]);
	if (clientenv) {
		for (i = 0; i < envc; i++)
			put_str(&b, environ[i]);
	}

	signal(SIGPIPE, SIG_IGN);
	fd = connect_server(sock);
	write_all(fd, b.p, b.len);
	free(b.p);

	if (nowait) {
		close(fd);
		return 0;
	}

	while (off < sizeof(reply)) {
		ssize_t n = read(fd, reply + off, sizeof(reply) - off);
		if (n > 0) {
			off += n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			die("undertermclient: read: %s\n", strerror(errno));
		break;
	}
	close(fd);
	if (off != sizeof(reply))
		die("undertermclient: server closed the connection\n");
	{
		uint32_t magic;
		int32_t code;
		memcpy(&magic, reply, 4);
		memcpy(&code, reply + 4, 4);
		if (magic != UTERM_IPC_REPLY)
			die("undertermclient: bad reply from the server\n");
		status = code;
	}
	return status & 0xff;
}
