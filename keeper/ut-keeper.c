/*
 * ut-keeper: sessions without a container, for tests and for hosts without
 * rig. A small parent around keeper_run: it makes the terminal and starts the
 * program, listens for clients and hands them over, and tells the keeper when
 * the program ended. It reads nothing a program or a client says, but for the
 * few words about the session the keeper sends it, which are taken for
 * hostile text.
 *
 *   ut-keeper new [options] -- COMMAND ...
 *   ut-keeper list [--json]
 *   ut-keeper end ID
 *   ut-keeper selftest [LEVEL]
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "keeper.h"
#include "proto.h"
#include "sandbox.h"
#include "where.h"

#define LEN(a) (int)(sizeof(a) / sizeof(a)[0])
#define GRACE 3000              /* ms a program has to end after the hangup */

static struct {
	char id[17];
	char name[128];
	char **command;          /* what was asked for, up to a NULL */
	time_t created;
	pid_t program, keeper;
	int master;              /* kept, so that a keeper may die and the program not notice */
	int fd;                  /* the way to the keeper */
	int ended;               /* the program did, this way: */
	char status[64];
	/* what the keeper said last */
	int clients, cols, rows;
	char title[512];
	char walls[64];         /* of its sandbox */
	Buf heard;
	/* a keeper that dies is started again, not too often */
	double startedat, again, wait;
	int client;              /* counts them */
	int ending;              /* 'Z': 1 hung up, 2 killed */
	double endby;
} s = { .master = -1, .fd = -1 };

static struct keeper_options opt;
static char paths[3][512];       /* the sockets: clients, clients that may only watch, control */
static int listeners[3] = { -1, -1, -1 };
static int askers[8] = { -1, -1, -1, -1, -1, -1, -1, -1 }; /* who waits for the end */

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void
quit(const char *what)
{
	fprintf(stderr, "ut-keeper: %s: %s\n", what, strerror(errno));
	exit(1);
}

/* ---- the program ---- */

static void
program(int slave, char **args, const char *term)
{
	sigset_t none;
	int i;

	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	for (i = 1; i < 32; i++)
		signal(i, SIG_DFL);
	setsid();
	if (ioctl(slave, TIOCSCTTY, 0))
		_exit(126);
	for (i = 0; i < 3; i++)
		dup2(slave, i);
	if (slave > 2)
		close(slave);
	setenv("TERM", term, 1);
	setenv("COLORTERM", "truecolor", 1);
	setenv("UT_SESSION", s.id, 1); /* so that ut-attach does not show a session in itself */
	unsetenv("COLUMNS");
	unsetenv("LINES");
	execvp(args[0], args);
	fprintf(stderr, "%s: %s\r\n", args[0], strerror(errno));
	_exit(127);
}

static void
startprogram(char **args, const char *term)
{
	struct winsize w = { opt.rows, opt.cols, opt.cols * 9, opt.rows * 18 };
	int slave;

	s.master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (s.master < 0 || unlockpt(s.master) || ioctl(s.master, TIOCSWINSZ, &w))
		quit("a terminal");
	/* (without a path: which /dev/pts is mounted here does not matter) */
	if ((slave = ioctl(s.master, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC)) < 0)
		quit("the terminal's other side");
	if ((s.program = fork()) < 0)
		quit("fork");
	if (!s.program)
		program(slave, args, term);
	close(slave);
}

/* ---- the keeper ---- */

/* Where the first keeper of a session in the background says why it cannot
 * start; -1: on stderr. */
static int complaints = -1;

static void
startkeeper(void)
{
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
		quit("socketpair");
	if ((s.keeper = fork()) < 0)
		quit("fork");
	if (!s.keeper) {
		sigset_t none;

		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		if (complaints >= 0)
			dup2(complaints, 2);
		opt.master = s.master;
		opt.parent = pair[1];
		_exit(keeper_run(&opt));
	}
	close(pair[1]);
	s.fd = pair[0];
	s.startedat = now();
	s.clients = 0;
	/* the next one: on the same terminal, with the size that has then */
	opt.again = 1;
	opt.cols = opt.rows = 0;
}

/* A signal for a child, or for its whole process group. All of them go through
 * here: with a number that is nobody's (-1, 0) kill() would mean everybody of
 * this user, or ourselves. */
static void
signalto(pid_t child, int group, int number)
{
	if (child > 1)
		kill(group ? -child : child, number);
}

/* To the keeper: a letter, a JSON text, a descriptor. It is not waited for. */
static int
tell(int what, const char *json, int fd)
{
	union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } control;
	unsigned char buf[5 + 128];
	struct iovec v = { buf, 1 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	struct cmsghdr *h;

	buf[0] = what;
	if (json) {
		put32(buf + 1, strlen(json));
		memcpy(buf + 5, json, strlen(json));
		v.iov_len = 5 + strlen(json);
	}
	if (fd >= 0) {
		m.msg_control = control.b;
		m.msg_controllen = sizeof(control.b);
		h = CMSG_FIRSTHDR(&m);
		h->cmsg_level = SOL_SOCKET;
		h->cmsg_type = SCM_RIGHTS;
		h->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(h), &fd, sizeof(int));
	}
	return s.fd >= 0 && sendmsg(s.fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)v.iov_len ? 0 : -1;
}

static void
usmember(void *arg, const char *name, int kind, const char *text, double num)
{
	(void)arg;
	if (kind == 'n' && num >= 0 && num < 1e6) {
		if (!strcmp(name, "clients"))
			s.clients = num;
		else if (!strcmp(name, "cols"))
			s.cols = num;
		else if (!strcmp(name, "rows"))
			s.rows = num;
	} else if (kind == 's' && !strcmp(name, "title")) {
		snprintf(s.title, sizeof(s.title), "%s", text);
	} else if (kind == 's' && !strcmp(name, "walls")) {
		snprintf(s.walls, sizeof(s.walls), "%s", text);
	}
}

static void
hearkeeper(void)
{
	unsigned char buf[4096];
	ssize_t r = recv(s.fd, buf, sizeof(buf), MSG_DONTWAIT);
	size_t len, done = 0;

	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r > 0) {
		memcpy(buf_more(&s.heard, r), buf, r);
		while (s.heard.n - done >= 5) {
			len = get32(s.heard.p + done + 1);
			if (s.heard.p[done] != 'U' || len > 8192) {
				r = 0;
				break;
			}
			if (s.heard.n - done - 5 < len)
				break;
			json_read(s.heard.p + done + 5, len, usmember, NULL);
			done += 5 + len;
		}
		s.heard.n -= done;
		memmove(s.heard.p, s.heard.p + done, s.heard.n);
	}
	if (r <= 0) {
		/* it ended, or lost its mind: SIGCHLD tells the rest */
		close(s.fd);
		s.fd = -1;
		s.heard.n = 0;
		signalto(s.keeper, 0, SIGKILL);
	}
}

/* ---- whoever comes ---- */

/* The command as one text, for people. */
static void
commandline(Buf *b)
{
	char line[256] = "";
	size_t n = 0;
	int i;

	for (i = 0; s.command[i] && n < sizeof(line); i++)
		n += snprintf(line + n, sizeof(line) - n, "%s%s", i ? " " : "", s.command[i]);
	json_text(b, line, strlen(line));
}

static void
arrive(int listener)
{
	int fd = accept4(listeners[listener], NULL, NULL, SOCK_CLOEXEC), i;
	char json[64], byte;
	Buf b = { 0 };

	if (fd < 0)
		return;
	if (where_peer(fd) != geteuid()) {
		close(fd);
		return;
	}
	if (listener < 2) {
		snprintf(json, sizeof(json), "{\"write\":%s,\"client\":%d}", listener ? "false" : "true", ++s.client);
		tell('C', json, fd);
		close(fd);
		return;
	}
	/* one of ours, which says at once what it wants */
	if (poll(&(struct pollfd){ fd, POLLIN, 0 }, 1, 500) != 1 || recv(fd, &byte, 1, MSG_DONTWAIT) != 1 ||
	    (byte != 'L' && byte != 'Z')) {
		close(fd);
		return;
	}
	if (byte == 'Z') {
		if (!s.ending) {
			s.ending = 1;
			s.endby = now() + GRACE;
		}
		for (i = 0; i < LEN(askers); i++) {
			if (askers[i] < 0) {
				askers[i] = fd;
				return;
			}
		}
		close(fd);
		return;
	}
	buf_printf(&b, "{\"id\":\"%s\",\"name\":", s.id);
	json_text(&b, s.name, strlen(s.name));
	buf_printf(&b, ",\"command\":[");
	for (i = 0; s.command[i] && b.n < 4096; i++) {
		buf_printf(&b, i ? "," : "");
		json_text(&b, s.command[i], strnlen(s.command[i], 1024));
	}
	buf_printf(&b, "],\"line\":");
	commandline(&b);
	buf_printf(&b, ",\"title\":");
	json_text(&b, s.title, strlen(s.title));
	buf_printf(&b, ",\"walls\":");
	json_text(&b, s.walls, strlen(s.walls));
	buf_printf(&b, ",\"pid\":%d,\"keeper\":%d,\"created\":%lld,\"clients\":%d,\"columns\":%d,\"rows\":%d%s%s}",
	           (int)s.program, (int)s.keeper, (long long)s.created, s.clients, s.cols, s.rows,
	           s.ended ? ",\"ended\":" : "", s.ended ? s.status : "");
	send(fd, b.p, b.n, MSG_DONTWAIT | MSG_NOSIGNAL);
	free(b.p);
	close(fd);
}

/* ---- the parent's loop ---- */

static void
children(void)
{
	int st, crashed;
	pid_t p;

	while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
		if (p == s.program) {
			s.ended = 1;
			if (WIFSIGNALED(st))
				snprintf(s.status, sizeof(s.status), "{\"signal\":%d}", WTERMSIG(st));
			else
				snprintf(s.status, sizeof(s.status), "{\"status\":%d}", WEXITSTATUS(st));
			tell('X', s.status, -1);
		} else if (p == s.keeper) {
			crashed = WIFSIGNALED(st) || WEXITSTATUS(st);
			s.keeper = 0;
			if (s.fd >= 0)
				close(s.fd);
			s.fd = -1;
			s.clients = 0;
			if (!crashed || s.ended || s.ending)
				continue;
			/* one that did not even start will not do so the next time */
			if (s.wait == 0 && opt.again && now() - s.startedat < 100 && WIFEXITED(st))
				exit(1);
			s.wait = now() - s.startedat > 60000 || !s.wait ? 1 : s.wait < 500 ? 500 :
				s.wait < 15000 ? 2 * s.wait : 30000;
			s.again = now() + s.wait;
		}
	}
}

/* The hangup, then the end. */
static void
endprogram(double t)
{
	if (s.ending == 1 && s.master >= 0) {
		tell('Q', NULL, -1);
		close(s.master);
		s.master = -1;
		if (!s.ended) { /* (else the number may be somebody else's by now) */
			signalto(s.program, 1, SIGHUP);
			signalto(s.program, 1, SIGCONT);
		}
	}
	if (s.ending == 1 && !s.ended && t >= s.endby) {
		s.ending = 2;
		signalto(s.program, 1, SIGKILL);
	}
}

static void
serve(int signals)
{
	struct signalfd_siginfo si;
	struct pollfd p[5];
	double t, wait;
	int i;

	for (;;) {
		t = now();
		children();
		if (s.ending)
			endprogram(t);
		if (!s.keeper && !s.ended && !s.ending && t >= s.again)
			startkeeper();
		if (!s.keeper && s.ended)
			return;
		wait = s.ending == 1 && !s.ended ? s.endby - t : !s.keeper && !s.ending ? s.again - t : -1;
		for (i = 0; i < 3; i++)
			p[i] = (struct pollfd){ i < 2 && s.fd < 0 ? -1 : listeners[i], POLLIN, 0 };
		p[3] = (struct pollfd){ s.fd, POLLIN, 0 };
		p[4] = (struct pollfd){ signals, POLLIN, 0 };
		if (poll(p, 5, wait < 0 ? -1 : (int)wait + 1) < 0 && errno != EINTR)
			quit("poll");
		if (p[4].revents && read(signals, &si, sizeof(si)) == sizeof(si) && si.ssi_signo != SIGCHLD && !s.ending) {
			s.ending = 1;
			s.endby = now() + GRACE;
		}
		if (p[3].revents)
			hearkeeper();
		for (i = 0; i < 3; i++) {
			if (p[i].revents)
				arrive(i);
		}
	}
}

/* ---- commands ---- */

static pid_t self;

static void
unlinkall(void)
{
	int i;

	for (i = 0; i < 3 && getpid() == self; i++) {
		if (listeners[i] >= 0)
			unlink(paths[i]);
	}
}

static void
usage(void)
{
	fprintf(stderr,
	        "usage: ut-keeper new [options] -- COMMAND ...    start a session (its id and socket are printed)\n"
	        "         --name N           what people call it\n"
	        "         --size 120x40      until a client has another\n"
	        "         --listen PATH      the socket, instead of ID.sock in the usual folder\n"
	        "         --view PATH        a second one, for clients that may only watch\n"
	        "         --linger S         keep the last screen so long for a client to see it (10)\n"
	        "         --clipboard        programs may set the clipboard of the client that types\n"
	        "         --history-bytes N  memory for the scrollback (33554432)\n"
	        "         --history N        ... and its rows at most (500000)\n"
	        "         --picture-bytes N  memory for pictures (67108864)\n"
	        "         --pace N,MS,P      frames on the way at most, ms between them, or P %% of the round trip (2,8,50)\n"
	        "         --cut BYTES        a frame ends after so many, the next one goes on (8 MiB)\n"
	        "         --term NAME        TERM for the program (xterm-256color)\n"
	        "         --sandbox full|weak|off\n"
	        "         --foreground       stay, and end as the program did\n"
	        "       ut-keeper list [--json]\n"
	        "       ut-keeper end ID\n"
	        "       ut-keeper selftest [full|weak]              try to break out of the sandbox\n");
	exit(2);
}

static long long
count(const char *t)
{
	char *e;
	long long n = strtoll(t ? t : "", &e, 10);

	if (!t || !*t || *e || n < 0)
		usage();
	return n;
}

static int
sandboxlevel(const char *t)
{
	static const struct { const char *name; int level; } l[] = {
		{ "full", KEEPER_SANDBOX }, { "weak", KEEPER_SANDBOX_WEAK }, { "off", KEEPER_SANDBOX_OFF },
	};
	size_t i;

	for (i = 0; i < sizeof(l) / sizeof(*l) && strcmp(t, l[i].name); i++)
		;
	if (i == sizeof(l) / sizeof(*l))
		usage();
	return l[i].level;
}

/* SIGCHLD and the signals to end by, as something to poll. */
static int
signals(void)
{
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGCHLD);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGHUP);
	sigprocmask(SIG_BLOCK, &set, NULL);
	return signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
}

/* In the background: the process the user started waits until the session
 * runs, or for the reason why it does not. */
static int
background(void)
{
	int pair[2], n, fd;
	char text[1024];
	pid_t p;

	if (pipe(pair))
		quit("pipe");
	if ((p = fork()) < 0)
		quit("fork");
	if (p) {
		close(pair[1]);
		n = read(pair[0], text, sizeof(text));
		if (n > 0 && fwrite(text, n, 1, stdout) == 1)
			exit(0);
		waitpid(p, NULL, 0);
		exit(1);
	}
	close(pair[0]);
	fcntl(pair[1], F_SETFD, FD_CLOEXEC);
	setsid();
	signal(SIGHUP, SIG_IGN);
	if ((fd = open("/dev/null", O_RDWR)) >= 0) {
		dup2(fd, 0);
		dup2(fd, 1);
		if (fd > 2)
			close(fd);
	}
	return pair[1];
}

static int
new(int argc, char **argv)
{
	static const char digits[] = "0123456789abcdef";
	const char *term = "xterm-256color", *dir;
	unsigned char random[4];
	char line[32];
	int i, foreground = 0, sigfd, out = 1, fd, pair[2];
	ssize_t n;

	opt.linger = 10;
	opt.cols = 120;
	opt.rows = 40;
	for (i = 0; i < argc && strcmp(argv[i], "--"); i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i+1] : NULL;

		if (!strcmp(a, "--foreground")) {
			foreground = 1;
			continue;
		} else if (!strcmp(a, "--clipboard")) {
			opt.clipboard = 1;
			continue;
		}
		if (!v)
			usage();
		if (!strcmp(a, "--name"))
			snprintf(s.name, sizeof(s.name), "%s", v);
		else if (!strcmp(a, "--size") && sscanf(v, "%dx%d", &opt.cols, &opt.rows) == 2 && opt.cols > 0 && opt.rows > 0)
			;
		else if (!strcmp(a, "--listen"))
			snprintf(paths[0], sizeof(paths[0]), "%s", v);
		else if (!strcmp(a, "--view"))
			snprintf(paths[1], sizeof(paths[1]), "%s", v);
		else if (!strcmp(a, "--linger"))
			opt.linger = count(v);
		else if (!strcmp(a, "--history"))
			opt.histrows = count(v);
		else if (!strcmp(a, "--history-bytes"))
			opt.histbytes = count(v);
		else if (!strcmp(a, "--cut"))
			opt.cut = count(v);
		else if (!strcmp(a, "--picture-bytes"))
			opt.picturebytes = count(v);
		else if (!strcmp(a, "--pace") && sscanf(v, "%d,%d,%d", &opt.ahead, &opt.interval, &opt.roundtrip) == 3)
			;
		else if (!strcmp(a, "--term"))
			term = v;
		else if (!strcmp(a, "--sandbox"))
			opt.sandbox = sandboxlevel(v);
		else
			usage();
		i++;
	}
	argv += i + 1;
	argc -= i + 1;
	if (argc < 1)
		usage();
	/* nothing of whoever starts this goes on into the session */
	close_range(3, ~0U, 0);
	if (!where_known()) {
		fprintf(stderr, "ut-keeper: this user has no number in here: anybody could come in as this user\n");
		return 1;
	}
	if (!(dir = where_dir()))
		return 1;
	if (getrandom(random, sizeof(random), 0) != sizeof(random))
		quit("getrandom");
	for (i = 0; i < 4; i++) {
		s.id[2*i] = digits[random[i] >> 4];
		s.id[2*i+1] = digits[random[i] & 15];
	}
	opt.id = s.id;
	opt.name = s.name;
	opt.term = term;
	s.command = argv;
	s.created = time(NULL);
	s.cols = opt.cols;
	s.rows = opt.rows;

	if (!paths[0][0])
		snprintf(paths[0], sizeof(paths[0]), "%s/%s.sock", dir, s.id);
	snprintf(paths[2], sizeof(paths[2]), "%s/%s.ctl", dir, s.id);
	if (!foreground)
		out = background();
	self = getpid();
	for (i = 0; i < 3; i++) {
		if (!paths[i][0])
			continue;
		if ((listeners[i] = where_listen(paths[i])) < 0) {
			fprintf(stderr, "ut-keeper: %s: %s\n", paths[i], strerror(errno));
			unlinkall();
			return 1;
		}
	}
	atexit(unlinkall);
	sigfd = signals();
	startprogram(argv, term);
	/* A keeper in the background must not hold the stderr of whoever started
	 * it: who reads that to its end would wait for the end of the session.
	 * So it has a pipe, and nobody reads that any more when it runs. */
	if (!foreground && !pipe2(pair, O_CLOEXEC | O_NONBLOCK))
		complaints = pair[1];
	startkeeper();
	/* its first word, or its end */
	poll(&(struct pollfd){ s.fd, POLLIN, 0 }, 1, 5000);
	hearkeeper();
	if (complaints >= 0) {
		while ((n = read(pair[0], line, sizeof(line))) > 0)
			fwrite(line, n, 1, stderr);
		close(pair[0]);
		close(pair[1]);
		complaints = -1;
	}
	if (s.fd < 0) {
		signalto(s.program, 1, SIGKILL);
		return 1;
	}
	n = snprintf(line, sizeof(line), "%s\n", s.id);
	if (write(out, line, n) != n)
		quit("write");
	if (!foreground) {
		close(out);
		if ((fd = open("/dev/null", O_RDWR)) >= 0) {
			dup2(fd, 2);
			close(fd);
		}
	}
	serve(sigfd);
	for (i = 0; i < LEN(askers); i++) {
		if (askers[i] >= 0)
			send(askers[i], s.status, strlen(s.status), MSG_DONTWAIT | MSG_NOSIGNAL);
	}
	i = atoi(strchr(s.status, ':') + 1);
	return strstr(s.status, "signal") ? 128 + i : i;
}

typedef struct {
	char name[128], command[256], title[128], ended[64];
	int clients, cols, rows;
	double created;
} Listed;

/* Text from a session goes to somebody's terminal here: only characters that
 * print, and only whole ones. */
static void
copytext(char *to, size_t room, const char *text)
{
	const unsigned char *s = (const unsigned char *)text;
	size_t n = 0, len, left = strlen(text);
	uint32_t u;

	for (; left; s += len, left -= len) {
		if (!(len = utf8_rune(s, left, &u))) {
			len = 1;
		} else if (u >= ' ' && (u < 0x7f || u >= 0xa0)) {
			if (n + len >= room)
				break;
			memcpy(to + n, s, len);
			n += len;
		}
	}
	to[n] = '\0';
}

static void
listedmember(void *arg, const char *name, int kind, const char *text, double num)
{
	Listed *l = arg;

	if (kind == 's' && !strcmp(name, "name"))
		copytext(l->name, sizeof(l->name), text);
	else if (kind == 's' && !strcmp(name, "line"))
		copytext(l->command, sizeof(l->command), text);
	else if (kind == 's' && !strcmp(name, "title"))
		copytext(l->title, sizeof(l->title), text);
	else if (kind == 'n' && !strcmp(name, "clients"))
		l->clients = num;
	else if (kind == 'n' && !strcmp(name, "columns"))
		l->cols = num;
	else if (kind == 'n' && !strcmp(name, "rows"))
		l->rows = num;
	else if (kind == 'n' && !strcmp(name, "created"))
		l->created = num;
	else if (kind == 'n' && !strncmp(name, "ended.", 6))
		snprintf(l->ended, sizeof(l->ended), "ended (%s %d) ", name + 6, (int)num);
}

static void
listone(void *arg, const char *id, const char *json)
{
	Listed l = { 0 };
	char size[32], t[32] = "";
	time_t when;

	(void)arg;
	if (json_read(json, strlen(json), listedmember, &l))
		return;
	when = l.created;
	strftime(t, sizeof(t), "%m-%d %H:%M", localtime(&when));
	snprintf(size, sizeof(size), "%dx%d", l.cols, l.rows);
	printf("%-10s %-16s %-12s %-9s %d client%s  %s%s%s%s\n", id, l.name[0] ? l.name : "-", t, size, l.clients,
	       l.clients == 1 ? " " : "s", l.ended, l.command, l.title[0] ? "  | " : "", l.title);
}

/* As one JSON array, for programs. */
static void
nomember(void *arg, const char *name, int kind, const char *text, double num)
{
	(void)arg, (void)name, (void)kind, (void)text, (void)num;
}

static void
listjson(void *arg, const char *id, const char *json)
{
	int *n = arg;

	(void)id;
	if (!json_read(json, strlen(json), nomember, NULL))
		printf("%s%s", (*n)++ ? "," : "[", json);
}

static int
endone(const char *id)
{
	const char *dir = where_dir();
	char path[600], *answer;

	if (!dir || strchr(id, '/'))
		return 1;
	snprintf(path, sizeof(path), "%s/%s.ctl", dir, id);
	if (!(answer = where_ask(path, 'Z'))) {
		fprintf(stderr, "ut-keeper: %s: no such session, or it does not end\n", id);
		return 1;
	}
	printf("%s\n", answer);
	free(answer);
	return 0;
}

/* ---- the self-test ---- */

static int
outside(const char *what, long r)
{
	printf("    %s %-58s %s\n", r < 0 ? "refused " : "POSSIBLE", what, r < 0 ? strerror(errno) : "");
	return r >= 0;
}

/* A sandboxed keeper as others of the same user see it. */
static int
lookin(pid_t p)
{
	static const char *const want[] = { "Uid:", "CapEff:", "CapPrm:", "CapBnd:", "NoNewPrivs:", "Seccomp:" };
	char path[64], line[256];
	int bad = 0, i;
	FILE *f;

	printf("  from outside, as the same user (process %d):\n", (int)p);
	snprintf(path, sizeof(path), "/proc/%d/status", (int)p);
	if ((f = fopen(path, "r"))) {
		while (fgets(line, sizeof(line), f)) {
			for (i = 0; i < LEN(want); i++) {
				if (!strncmp(line, want[i], strlen(want[i])))
					printf("    %s", line);
			}
		}
		fclose(f);
	}
	snprintf(path, sizeof(path), "/proc/%d/fd/0", (int)p);
	bad += outside("see what files it has open", readlink(path, line, sizeof(line)));
	snprintf(path, sizeof(path), "/proc/%d/ns/user", (int)p);
	bad += outside("see its namespaces (to enter them)", readlink(path, line, sizeof(line)));
	snprintf(path, sizeof(path), "/proc/%d/mem", (int)p);
	bad += outside("open its memory", open(path, O_RDWR | O_CLOEXEC));
	bad += outside("trace it", ptrace(PTRACE_SEIZE, p, 0, 0));
	return bad;
}

static int
selftest(int level)
{
	static char *cat[] = { "cat", NULL };
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), n, st = 0, bad;

	setvbuf(stdout, NULL, _IOLBF, 0);
	n = snprintf(a.sun_path + 1, sizeof(a.sun_path) - 1, SELFTEST_SOCKET, (int)getpid());
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + n) || listen(fd, 8))
		quit("an abstract socket");
	opt.cols = 80;
	opt.rows = 24;
	startprogram(cat, "dumb");
	opt.selftest = 1;
	opt.sandbox = level;
	startkeeper();
	waitpid(s.keeper, &st, 0);
	bad = !WIFEXITED(st) || WEXITSTATUS(st);
	/* and one that runs */
	opt.selftest = opt.again = 0;
	startkeeper();
	poll(&(struct pollfd){ s.fd, POLLIN, 0 }, 1, 5000);
	hearkeeper();
	if (s.fd < 0)
		bad = 1;
	else
		bad += lookin(s.keeper);
	if (s.fd >= 0)
		signalto(s.keeper, 0, SIGKILL);
	signalto(s.program, 1, SIGKILL);
	printf("its walls: %s\n", s.walls);
	printf(bad ? "NOT GOOD\n" : "good: nothing was possible\n");
	return bad != 0;
}

int
main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "new"))
		return new(argc - 2, argv + 2);
	if (argc == 2 && !strcmp(argv[1], "list")) {
		where_each(listone, NULL);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "list") && !strcmp(argv[2], "--json")) {
		int n = 0;

		where_each(listjson, &n);
		printf(n ? "]\n" : "[]\n");
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "end"))
		return endone(argv[2]);
	if ((argc == 2 || argc == 3) && !strcmp(argv[1], "selftest"))
		return selftest(argc == 3 ? sandboxlevel(argv[2]) : KEEPER_SANDBOX);
	usage();
	return 2;
}
