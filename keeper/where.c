/* Where the sessions of ut-keeper are, see where.h. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "where.h"

#define MOSTANSWER (16 << 10) /* (the command alone may be 7 KB) */

const char *
where_dir(void)
{
	static char dir[256];
	const char *run = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	int n;

	if (dir[0])
		return dir;
	if (run && *run == '/')
		n = snprintf(dir, sizeof(dir), "%s/underterm", run);
	else
		n = snprintf(dir, sizeof(dir), "/tmp/underterm-%u", (unsigned)getuid());
	if (n >= (int)sizeof(dir)) {
		fprintf(stderr, "XDG_RUNTIME_DIR is too long\n");
		dir[0] = '\0';
		return NULL;
	}
	/* in /tmp somebody else may have made it first */
	if ((mkdir(dir, 0700) && errno != EEXIST) || lstat(dir, &st) || !S_ISDIR(st.st_mode) ||
	    st.st_uid != getuid() || (st.st_mode & 077)) {
		fprintf(stderr, "%s has to be a folder of this user's that nobody else can enter\n", dir);
		dir[0] = '\0';
		return NULL;
	}
	return dir;
}

/*
 * The address of a path. One that is too long for it is reached by its
 * folder, opened (*folder, to be closed).
 */
static int
address(const char *path, struct sockaddr_un *a, int *folder)
{
	const char *name = strrchr(path, '/');
	char dir[4096];

	*folder = -1;
	memset(a, 0, sizeof(*a));
	a->sun_family = AF_UNIX;
	if (strlen(path) < sizeof(a->sun_path)) {
		strcpy(a->sun_path, path);
		return 0;
	}
	if (!name || (size_t)(name - path) >= sizeof(dir) || strlen(name) > 64) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(dir, path, name - path);
	dir[name - path] = '\0';
	if ((*folder = open(dir, O_PATH | O_DIRECTORY | O_CLOEXEC)) < 0)
		return -1;
	snprintf(a->sun_path, sizeof(a->sun_path), "/proc/self/fd/%d%.70s", *folder, name);
	return 0;
}

static int
closeboth(int fd, int folder)
{
	int e = errno;

	if (fd >= 0)
		close(fd);
	if (folder >= 0)
		close(folder);
	errno = e;
	return -1;
}

int
where_connect(const char *path)
{
	struct sockaddr_un a;
	int fd, folder;

	if (address(path, &a, &folder))
		return -1;
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)))
		return closeboth(fd, folder);
	closeboth(-1, folder);
	return fd;
}

/*
 * A socket that serves, at a path. A name that nobody listens to is what a
 * dead session leaves, and where_each() takes it away: so it is made under
 * another one, and gets its own when it can be connected to.
 */
int
where_listen(const char *path)
{
	struct sockaddr_un a;
	struct stat st;
	char early[600];
	int fd, folder, bad, e;
	mode_t mask;

	/* one that is there: is anybody listening? */
	if (!lstat(path, &st)) {
		if (!S_ISSOCK(st.st_mode)) {
			errno = EEXIST;
			return -1;
		}
		if ((fd = where_connect(path)) >= 0) {
			close(fd);
			errno = EADDRINUSE;
			return -1;
		}
		if (errno == ECONNREFUSED)
			unlink(path);
	}
	snprintf(early, sizeof(early), "%s.%d", path, (int)getpid());
	if (address(early, &a, &folder))
		return -1;
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	mask = umask(0177);
	bad = fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a));
	umask(mask);
	if (bad)
		return closeboth(fd, folder);
	bad = listen(fd, 16) || link(early, path);
	e = errno;
	unlink(early);
	errno = e;
	closeboth(bad ? fd : -1, folder);
	return bad ? -1 : fd;
}

/* All who have no number in a user namespace are shown as the same user. */
int
where_known(void)
{
	unsigned long nobody = 65534, count = 0;
	FILE *f;

	if ((f = fopen("/proc/sys/kernel/overflowuid", "re"))) {
		if (fscanf(f, "%lu", &nobody) != 1)
			nobody = 65534;
		fclose(f);
	}
	if (geteuid() != nobody)
		return 1;
	/* where everybody has one, outside of all containers, it is a user like any other */
	if ((f = fopen("/proc/self/uid_map", "re"))) {
		if (fscanf(f, "%*u %*u %lu", &count) != 1)
			count = 0;
		fclose(f);
	}
	return count == 4294967295;
}

uid_t
where_peer(int fd)
{
	struct ucred c;
	socklen_t n = sizeof(c);

	return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &n) ? (uid_t)-1 : c.uid;
}

char *
where_ask(const char *path, int what)
{
	int fd = where_connect(path), wait = what == 'Z' ? 15000 : 3000;
	char byte = what, *s = NULL;
	size_t n = 0;
	ssize_t r = 0;
	struct pollfd p = { fd, POLLIN, 0 };

	if (fd < 0)
		return NULL;
	if (send(fd, &byte, 1, MSG_NOSIGNAL) == 1) {
		s = malloc(MOSTANSWER);
		while (s && n < MOSTANSWER - 1 && poll(&p, 1, wait) > 0 && (r = read(fd, s + n, MOSTANSWER - 1 - n)) > 0)
			n += r;
		if (s)
			s[n] = '\0';
	}
	close(fd);
	if (s && !n) {
		free(s);
		s = NULL;
		errno = ETIMEDOUT;
	}
	return s;
}

void
where_each(void (*fn)(void *arg, const char *id, const char *json), void *arg)
{
	const char *dir = where_dir();
	char path[600], id[256], *json;
	struct dirent *e;
	size_t n;
	DIR *d;

	if (!dir || !(d = opendir(dir)))
		return;
	while ((e = readdir(d))) {
		n = strlen(e->d_name);
		if (n < 5 || strcmp(e->d_name + n - 4, ".ctl"))
			continue;
		snprintf(id, sizeof(id), "%.*s", (int)n - 4, e->d_name);
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if ((json = where_ask(path, 'L'))) {
			fn(arg, id, json);
			free(json);
		} else if (errno == ECONNREFUSED) {
			/* its process was killed */
			unlink(path);
			snprintf(path, sizeof(path), "%s/%s.sock", dir, id);
			unlink(path);
		}
	}
	closedir(d);
}
