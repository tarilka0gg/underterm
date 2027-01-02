#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if !defined(__GLIBC__)
#define TU_THREADS
#endif
#ifdef TU_THREADS
#include <pthread.h>
#include <semaphore.h>
#else
#include <ucontext.h>
#endif

#include "ipc.h"
#include "server.h"

extern unsigned char __tu_data_start[], __tu_data_end[];
extern unsigned char __tu_bss_start[], __tu_bss_end[];

int server_active;
char *term_cwd;
char **term_env;
int term_envc;
char *term_shell;

static unsigned char *base_data;
static size_t data_size, bss_size;
static int base_ready;

__attribute__((constructor))
static void
capture_base(void)
{
	data_size = (size_t)(__tu_data_end - __tu_data_start);
	bss_size = (size_t)(__tu_bss_end - __tu_bss_start);
	if (!data_size)
		return;
	if (!(base_data = malloc(data_size))) {
		fprintf(stderr, "underterm server: out of memory\n");
		exit(1);
	}
	memcpy(base_data, __tu_data_start, data_size);
	base_ready = 1;
}

enum { T_RUN, T_WAIT, T_DEAD };

typedef struct Term Term;
struct Term {
#ifdef TU_THREADS
	pthread_t thread;
	sem_t go;
#else
	ucontext_t ctx;
	void *stack;
	size_t stack_size;
#endif
	unsigned char *data, *bss;
	Term *next;

	int state;
	int id;
	int argc;
	char **argv;
	char *cwd;
	char **env;
	int envc;
	int flags;
	int client_fd;

	pid_t pid;
	int has_pid;
	int child_gone;
	int child_status;
	int exit_status;
	int final_status;
	int in_cleanup;
	sigjmp_buf exit_jmp;

	int wait_nfds;
	int has_r, has_w, has_tv;
	fd_set rfd, wfd, res_rfd, res_wfd;
	struct timespec deadline;
	int res_ret;
	int ticks;
};

static Term *terms;
static Term *cur;
static Term *last_pick;
#ifndef TU_THREADS
static ucontext_t sched_ctx;
#else
/* musl has no ucontext: one thread per terminal, one at a time by semaphores */
static sem_t sched_go;
#endif

static int listen_fd = -1;
static int sigfd[2] = { -1, -1 };
static int server_cwd_fd = -1;
static char socket_path[PATH_MAX];
static int next_id;
static volatile sig_atomic_t server_stop;

static void save_live(Term *);
static void restore_live(Term *);
static void reap_children(void);
static void term_trampoline(void);

static void
server_cwd_restore(void)
{
	if (server_cwd_fd >= 0)
		(void)!fchdir(server_cwd_fd);
}

static void
ctx_switch_to_sched(Term *t)
{
#ifdef TU_THREADS
	sem_post(&sched_go);
	while (sem_wait(&t->go) < 0 && errno == EINTR)
		;
#else
	swapcontext(&t->ctx, &sched_ctx);
#endif
}

static void
ctx_switch_to_term(Term *t)
{
	/* a terminal's relative paths are from its client's directory */
	if (!t->cwd || !*t->cwd || chdir(t->cwd) < 0)
		server_cwd_restore();
#ifdef TU_THREADS
	sem_post(&t->go);
	while (sem_wait(&sched_go) < 0 && errno == EINTR)
		;
#else
	swapcontext(&sched_ctx, &t->ctx);
#endif
	server_cwd_restore();
}

static void
ctx_term_done(Term *t)
{
#ifdef TU_THREADS
	(void)t;
	sem_post(&sched_go);
	pthread_exit(NULL);
#else
	swapcontext(&t->ctx, &sched_ctx);
	_exit(1);
#endif
}

#ifdef TU_THREADS
static void *
term_thread(void *arg)
{
	Term *t = arg;

	while (sem_wait(&t->go) < 0 && errno == EINTR)
		;
	term_trampoline();
	return NULL;
}
#endif

static void
server_wake(int sig)
{
	int e = errno;
	char c = (char)sig;

	if (sigfd[1] >= 0) {
		ssize_t n = write(sigfd[1], &c, 1);
		(void)n;
	}
	errno = e;
}

static void
server_sigchld(int sig)
{
	server_wake(sig);
}

static void
server_sigstop(int sig)
{
	server_stop = sig ? sig : 1;
	server_wake(sig);
}

static int
status_code(int stat)
{
	if (WIFEXITED(stat))
		return WEXITSTATUS(stat);
	if (WIFSIGNALED(stat))
		return 128 + WTERMSIG(stat);
	return 1;
}

void
server_child_pid(pid_t pid)
{
	if (cur) {
		cur->pid = pid;
		cur->has_pid = 1;
		cur->child_gone = 0;
	}
}

int
server_child_gone(void)
{
	return !cur || cur->child_gone;
}

int
server_child_code(void)
{
	return cur && cur->child_gone ? status_code(cur->child_status) : 1;
}

static void
term_free_request(Term *t)
{
	int i;

	if (t->argv) {
		for (i = 0; i < t->argc; i++)
			free(t->argv[i]);
		free(t->argv);
	}
	if (t->env) {
		for (i = 0; i < t->envc; i++)
			free(t->env[i]);
		free(t->env);
	}
	free(t->cwd);
}

static void
term_destroy(Term *t)
{
	Term **pp;

	for (pp = &terms; *pp; pp = &(*pp)->next) {
		if (*pp == t) {
			*pp = t->next;
			break;
		}
	}
	if (last_pick == t)
		last_pick = NULL;

#ifdef TU_THREADS
	pthread_join(t->thread, NULL);
	sem_destroy(&t->go);
#else
	if (t->stack && t->stack != MAP_FAILED)
		munmap(t->stack, t->stack_size);
#endif

	if (t->client_fd >= 0 && t->final_status >= 0) {
		struct {
			uint32_t magic;
			int32_t status;
		} reply = { UTERM_IPC_REPLY, t->final_status };
		size_t off = 0;

		while (off < sizeof(reply)) {
			ssize_t n = write(t->client_fd, (char *)&reply + off,
					sizeof(reply) - off);
			if (n > 0) {
				off += n;
				continue;
			}
			if (n < 0 && errno == EINTR)
				continue;
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
				struct pollfd p = { t->client_fd, POLLOUT, 0 };
				if (poll(&p, 1, 1000) > 0)
					continue;
			}
			break;
		}
	}
	if (t->client_fd >= 0)
		close(t->client_fd);

	term_free_request(t);
	free(t->data);
	free(t->bss);
	free(t);
}

static void
term_trampoline(void)
{
	Term *t = cur;
	int code = 0;

	term_cwd = t->cwd;
	term_env = (t->flags & UTERM_IPC_CLIENT_ENV) ? t->env : NULL;
	term_envc = term_env ? t->envc : 0;
	term_shell = NULL;

	if (sigsetjmp(t->exit_jmp, 1) == 0) {
		code = underterm_term_main(t->argc, t->argv);
	} else {
		code = t->exit_status;
	}
	t->in_cleanup = 1;
	term_server_cleanup();
	t->final_status = code;
	t->state = T_DEAD;
	ctx_term_done(t);
}

void
server_term_exit(int status)
{
	if (cur && !cur->in_cleanup) {
		cur->exit_status = status;
		siglongjmp(cur->exit_jmp, 1);
	}
	exit(status);
}

static Term *
term_create(int argc, char **argv, char *cwd, char **env, int envc, int flags)
{
	Term *t;
	Term **pp;

	if (!base_ready)
		return NULL;
	if (!(t = calloc(1, sizeof(*t))))
		return NULL;
	t->client_fd = -1;
	if (!(t->data = malloc(data_size)) ||
	    !(t->bss = calloc(1, bss_size)))
		goto bad;
	memcpy(t->data, base_data, data_size);
	t->argc = argc;
	t->argv = argv;
	t->cwd = cwd;
	t->env = env;
	t->envc = envc;
	t->flags = flags;
	t->state = T_RUN;
	t->id = ++next_id;
	t->final_status = -1;
#ifdef TU_THREADS
	{
		pthread_attr_t a;

		if (sem_init(&t->go, 0, 0) < 0)
			goto bad;
		pthread_attr_init(&a);
		pthread_attr_setstacksize(&a, 4 << 20);
		if (pthread_create(&t->thread, &a, term_thread, t) != 0) {
			pthread_attr_destroy(&a);
			sem_destroy(&t->go);
			goto bad;
		}
		pthread_attr_destroy(&a);
	}
#else
	t->stack_size = 4 << 20;
	t->stack = mmap(NULL, t->stack_size, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS
#ifdef MAP_STACK
			| MAP_STACK
#endif
			, -1, 0);
	if (t->stack == MAP_FAILED)
		goto bad;
	if (getcontext(&t->ctx) < 0)
		goto bad;
	t->ctx.uc_stack.ss_sp = t->stack;
	t->ctx.uc_stack.ss_size = t->stack_size;
	t->ctx.uc_link = NULL;
	makecontext(&t->ctx, term_trampoline, 0);
#endif
	for (pp = &terms; *pp; pp = &(*pp)->next)
		;
	*pp = t;
	return t;
bad:
#ifndef TU_THREADS
	if (t->stack && t->stack != MAP_FAILED)
		munmap(t->stack, t->stack_size);
#endif
	free(t->data);
	free(t->bss);
	free(t);
	return NULL;
}

static void
save_live(Term *t)
{
	if (data_size)
		memcpy(t->data, __tu_data_start, data_size);
	if (bss_size)
		memcpy(t->bss, __tu_bss_start, bss_size);
}

static void
restore_live(Term *t)
{
	if (data_size)
		memcpy(__tu_data_start, t->data, data_size);
	if (bss_size)
		memcpy(__tu_bss_start, t->bss, bss_size);
}

static Term *
pick_run(void)
{
	Term *start, *t;

	if (!terms)
		return NULL;
	start = last_pick && last_pick->next ? last_pick->next : terms;
	t = start;
	for (;;) {
		if (t->state == T_RUN) {
			last_pick = t;
			return t;
		}
		t = t->next ? t->next : terms;
		if (t == start)
			break;
	}
	return NULL;
}

static void
server_turn(Term *t)
{
	t->state = T_RUN;
	ctx_switch_to_sched(t);
}

#define YIELD_TICKS 64

int
server_pselect(int nfds, fd_set *rfd, fd_set *wfd, const struct timespec *tv)
{
	Term *t = cur;
	fd_set in_r, in_w, pr, pw;
	int has_r = rfd != NULL, has_w = wfd != NULL;
	int n, zero;
	struct timespec z = { 0, 0 };

	if (!t)
		return pselect(nfds, rfd, wfd, NULL, tv, NULL);
	reap_children();

	if (has_r)
		in_r = *rfd;
	if (has_w)
		in_w = *wfd;
	zero = tv && tv->tv_sec == 0 && tv->tv_nsec == 0;

	if (zero) {
		n = pselect(nfds, rfd, wfd, NULL, tv ? tv : &z, NULL);
		if (n < 0)
			return -1;
		if (++t->ticks >= YIELD_TICKS) {
			t->ticks = 0;
			server_turn(t);
		}
		return n;
	}

	pr = in_r;
	pw = in_w;
	n = pselect(nfds, has_r ? &pr : NULL, has_w ? &pw : NULL, NULL,
			&z, NULL);
	if (n < 0)
		return -1;
	if (n > 0) {
		if (has_r)
			*rfd = pr;
		if (has_w)
			*wfd = pw;
		if (++t->ticks >= YIELD_TICKS) {
			t->ticks = 0;
			server_turn(t);
		}
		return n;
	}

	t->wait_nfds = nfds;
	t->has_r = has_r;
	t->has_w = has_w;
	if (has_r)
		t->rfd = in_r;
	if (has_w)
		t->wfd = in_w;
	t->has_tv = tv != NULL;
	if (tv) {
		struct timespec now;

		clock_gettime(CLOCK_MONOTONIC, &now);
		t->deadline.tv_sec = now.tv_sec + tv->tv_sec;
		t->deadline.tv_nsec = now.tv_nsec + tv->tv_nsec;
		if (t->deadline.tv_nsec >= 1000000000L) {
			t->deadline.tv_sec++;
			t->deadline.tv_nsec -= 1000000000L;
		}
	}
	t->res_ret = 0;
	FD_ZERO(&t->res_rfd);
	FD_ZERO(&t->res_wfd);
	t->state = T_WAIT;
	t->ticks = 0;
	ctx_switch_to_sched(t);

	if (has_r)
		*rfd = t->res_rfd;
	if (has_w)
		*wfd = t->res_wfd;
	return t->res_ret;
}


typedef struct Conn Conn;
struct Conn {
	int fd;
	int eof;
	unsigned char *buf;
	size_t len, cap;
	Conn *next;
};

static Conn *conns;

static void
conn_close(Conn *c)
{
	Conn **pp;

	for (pp = &conns; *pp; pp = &(*pp)->next) {
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	}
	if (c->fd >= 0)
		close(c->fd);
	free(c->buf);
	free(c);
}

static int
get_u32(const unsigned char *b, size_t len, size_t *at, uint32_t *v)
{
	if (*at + 4 > len)
		return 0;
	memcpy(v, b + *at, 4);
	*at += 4;
	return 1;
}

static int
parse_request(Conn *c, int *argcp, char ***argvp, char **cwp,
		char ***envp, int *envcp, int *flagsp)
{
	const unsigned char *b = c->buf;
	size_t at = 0, len = c->len;
	uint32_t magic, flags, argc, envc, slen;
	char **argv = NULL, **env = NULL, *cwd = NULL;
	uint32_t i;

	if (!get_u32(b, len, &at, &magic) || !get_u32(b, len, &at, &flags) ||
	    !get_u32(b, len, &at, &argc) || !get_u32(b, len, &at, &envc))
		return 0;
	if (magic != UTERM_IPC_MAGIC || (flags & ~(UTERM_IPC_NOWAIT |
			UTERM_IPC_CLIENT_ENV)) || argc < 1 ||
	    argc > UTERM_IPC_MAXARG || envc > UTERM_IPC_MAXENV)
		return -1;
	if (argc > (len - at) / 4 + 1 || envc > (len - at) / 4 + 1)
		return len > UTERM_IPC_MAXREQ ? -1 : 0;
	if (!get_u32(b, len, &at, &slen) || slen > UTERM_IPC_MAXSTR)
		return len >= UTERM_IPC_MAXREQ ? -1 : 0;
	if (at + slen > len)
		return 0;
	cwd = malloc(slen + 1);
	if (!cwd)
		return -1;
	memcpy(cwd, b + at, slen);
	cwd[slen] = '\0';
	at += slen;

	argv = calloc(argc + 1, sizeof(*argv));
	if (!argv)
		goto bad;
	for (i = 0; i < argc; i++) {
		if (!get_u32(b, len, &at, &slen))
			goto incomplete;
		if (slen > UTERM_IPC_MAXSTR)
			goto bad;
		if (at + slen > len)
			goto incomplete;
		if (!(argv[i] = malloc(slen + 1)))
			goto bad;
		memcpy(argv[i], b + at, slen);
		argv[i][slen] = '\0';
		at += slen;
	}
	env = calloc(envc + 1, sizeof(*env));
	if (!env)
		goto bad;
	for (i = 0; i < envc; i++) {
		if (!get_u32(b, len, &at, &slen))
			goto incomplete;
		if (slen > UTERM_IPC_MAXSTR)
			goto bad;
		if (at + slen > len)
			goto incomplete;
		if (!(env[i] = malloc(slen + 1)))
			goto bad;
		memcpy(env[i], b + at, slen);
		env[i][slen] = '\0';
		at += slen;
	}
	if (at != len)
		goto bad;
	*argcp = (int)argc;
	*argvp = argv;
	*cwp = cwd;
	*envp = env;
	*envcp = (int)envc;
	*flagsp = (int)flags;
	return 1;

incomplete:
	for (i = 0; i < argc; i++)
		free(argv ? argv[i] : NULL);
	free(argv);
	if (env) {
		for (i = 0; i < envc; i++)
			free(env[i]);
		free(env);
	}
	free(cwd);
	return 0;

bad:
	if (argv) {
		for (i = 0; i < argc; i++)
			free(argv[i]);
		free(argv);
	}
	if (env) {
		for (i = 0; i < envc; i++)
			free(env[i]);
		free(env);
	}
	free(cwd);
	return -1;
}

static void
start_client(Conn *c)
{
	int argc, envc, flags;
	char **argv, **env, *cwd;
	Term *t;
	int done = parse_request(c, &argc, &argv, &cwd, &env, &envc, &flags);
	int fd = c->fd, eof;

	if (done == 0) {
		if (c->eof)
			conn_close(c);
		return;
	}
	if (done < 0) {
		conn_close(c);
		return;
	}
	t = term_create(argc, argv, cwd, env, envc, flags);
	if (!t) {
		int i;
		for (i = 0; i < argc; i++)
			free(argv[i]);
		free(argv);
		free(cwd);
		for (i = 0; i < envc; i++)
			free(env[i]);
		free(env);
		conn_close(c);
		return;
	}
	eof = c->eof;
	c->fd = -1;
	conn_close(c);
	if ((flags & UTERM_IPC_NOWAIT) || eof) {
		close(fd);
	} else {
		t->client_fd = fd;
	}
}

static void
handle_conn(Conn *c)
{
	for (;;) {
		ssize_t n;

		if (c->len == c->cap) {
			size_t cap = c->cap ? c->cap * 2 : 4096;
			unsigned char *p;
			if (cap > UTERM_IPC_MAXREQ)
				cap = UTERM_IPC_MAXREQ;
			if (c->len >= UTERM_IPC_MAXREQ) {
				conn_close(c);
				return;
			}
			if (!(p = realloc(c->buf, cap))) {
				conn_close(c);
				return;
			}
			c->buf = p;
			c->cap = cap;
		}
		n = read(c->fd, c->buf + c->len, c->cap - c->len);
		if (n > 0) {
			c->len += n;
			continue;
		}
		if (n == 0) {
			c->eof = 1;
			break;
		}
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			break;
		conn_close(c);
		return;
	}
	start_client(c);
}


enum { P_LISTEN, P_SIG, P_CONN, P_TERM, P_CLIENT };
struct PInfo {
	int kind;
	Conn *conn;
	Term *term;
	int rd, wr;
};

static struct pollfd *pfds;
static struct PInfo *pinfos;
static int npfds, pcap;

static void
add_poll(int fd, short events, int kind, Conn *conn, Term *term, int rd, int wr)
{
	if (npfds == pcap) {
		int cap = pcap ? pcap * 2 : 64;
		struct pollfd *np = realloc(pfds, cap * sizeof(*np));
		struct PInfo *ni = realloc(pinfos, cap * sizeof(*ni));
		if (!np || !ni) {
			fprintf(stderr, "underterm server: out of memory\n");
			exit(1);
		}
		pfds = np;
		pinfos = ni;
		pcap = cap;
	}
	pfds[npfds].fd = fd;
	pfds[npfds].events = events;
	pfds[npfds].revents = 0;
	pinfos[npfds].kind = kind;
	pinfos[npfds].conn = conn;
	pinfos[npfds].term = term;
	pinfos[npfds].rd = rd;
	pinfos[npfds].wr = wr;
	npfds++;
}

static void
reap_children(void)
{
	int stat;
	pid_t p;

	while ((p = waitpid(-1, &stat, WNOHANG)) > 0) {
		Term *t;
		for (t = terms; t; t = t->next) {
			if (!t->has_pid || t->pid != p)
				continue;
			t->has_pid = 0;
			t->child_gone = 1;
			t->child_status = stat;
			if (t->state == T_WAIT)
				t->state = T_RUN;
			break;
		}
	}
}

static void
drain_sig(void)
{
	char b[64];
	while (read(sigfd[0], b, sizeof(b)) > 0)
		;
}

static void
accept_clients(void)
{
	for (;;) {
		int fd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
		Conn *c;

		if (fd < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		if (!(c = calloc(1, sizeof(*c)))) {
			close(fd);
			continue;
		}
		c->fd = fd;
		c->next = conns;
		conns = c;
	}
}

static int
bitcount(fd_set *s, int n)
{
	int i, k = 0;
	for (i = 0; i < n; i++)
		if (FD_ISSET(i, s))
			k++;
	return k;
}

static int
server_loop(void)
{
	for (;;) {
		Term *t, *run;
		Conn *c;
		int i, n;
		struct timespec tmo, now, *tmop = NULL;
		int have_deadline = 0, have_run = 0;
		struct timespec deadline = { 0, 0 };

		npfds = 0;
		if (!server_active || server_stop)
			break;

		add_poll(listen_fd, POLLIN, P_LISTEN, NULL, NULL, 0, 0);
		add_poll(sigfd[0], POLLIN, P_SIG, NULL, NULL, 0, 0);
		for (c = conns; c; c = c->next)
			add_poll(c->fd, POLLIN, P_CONN, c, NULL, 0, 0);

		for (t = terms; t; t = t->next) {
			if (t->state == T_WAIT) {
				FD_ZERO(&t->res_rfd);
				FD_ZERO(&t->res_wfd);
				t->res_ret = 0;
				for (i = 0; i < t->wait_nfds; i++) {
					int rd = t->has_r && FD_ISSET(i, &t->rfd);
					int wr = t->has_w && FD_ISSET(i, &t->wfd);
					short ev;
					if (!rd && !wr)
						continue;
					ev = (rd ? POLLIN : 0) | (wr ? POLLOUT : 0);
					add_poll(i, ev, P_TERM, NULL, t, rd, wr);
				}
				if (t->has_tv) {
					if (!have_deadline ||
					    t->deadline.tv_sec < deadline.tv_sec ||
					    (t->deadline.tv_sec == deadline.tv_sec &&
					     t->deadline.tv_nsec < deadline.tv_nsec)) {
						deadline = t->deadline;
						have_deadline = 1;
					}
				}
			} else if (t->state == T_RUN) {
				have_run = 1;
			}
			if (t->client_fd >= 0)
				add_poll(t->client_fd, 0, P_CLIENT, NULL, t, 0, 0);
		}

		if (have_run) {
			tmo.tv_sec = 0;
			tmo.tv_nsec = 0;
			tmop = &tmo;
		} else if (have_deadline) {
			clock_gettime(CLOCK_MONOTONIC, &now);
			if (deadline.tv_sec < now.tv_sec ||
			    (deadline.tv_sec == now.tv_sec &&
			     deadline.tv_nsec <= now.tv_nsec)) {
				tmo.tv_sec = 0;
				tmo.tv_nsec = 0;
			} else {
				tmo.tv_sec = deadline.tv_sec - now.tv_sec;
				tmo.tv_nsec = deadline.tv_nsec - now.tv_nsec;
				if (tmo.tv_nsec < 0) {
					tmo.tv_sec--;
					tmo.tv_nsec += 1000000000L;
				}
			}
			tmop = &tmo;
		}

		n = ppoll(pfds, npfds, tmop, NULL);
		if (n < 0) {
			if (errno == EINTR) {
				if (server_stop)
					break;
				continue;
			}
			fprintf(stderr, "underterm server: poll: %s\n",
					strerror(errno));
			exit(1);
		}
		if (server_stop)
			break;

		for (i = 0; i < npfds; i++) {
			short rev = pfds[i].revents;
			if (!rev)
				continue;
			if (pinfos[i].kind == P_LISTEN && (rev & POLLIN)) {
				accept_clients();
			} else if (pinfos[i].kind == P_SIG) {
				drain_sig();
			} else if (pinfos[i].kind == P_CONN &&
				   (rev & (POLLIN | POLLHUP | POLLERR))) {
				handle_conn(pinfos[i].conn);
			} else if (pinfos[i].kind == P_CLIENT) {
				Term *ct = pinfos[i].term;
				if (rev & (POLLHUP | POLLERR | POLLNVAL)) {
					if (ct->client_fd >= 0) {
						close(ct->client_fd);
						ct->client_fd = -1;
					}
				}
			}
		}
		reap_children();

		for (i = 0; i < npfds; i++) {
			Term *wt = pinfos[i].term;
			short rev = pfds[i].revents;
			if (pinfos[i].kind != P_TERM || !rev)
				continue;
			if (pinfos[i].rd &&
			    (rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
				FD_SET(pfds[i].fd, &wt->res_rfd);
				wt->res_ret = 1;
			}
			if (pinfos[i].wr &&
			    (rev & (POLLOUT | POLLHUP | POLLERR | POLLNVAL))) {
				FD_SET(pfds[i].fd, &wt->res_wfd);
				wt->res_ret = 1;
			}
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
		for (t = terms; t; t = t->next) {
			if (t->state != T_WAIT)
				continue;
			if (t->res_ret) {
				t->state = T_RUN;
				t->res_ret = bitcount(&t->res_rfd, t->wait_nfds) +
					bitcount(&t->res_wfd, t->wait_nfds);
				if (!t->res_ret)
					t->res_ret = 1;
			} else if (t->has_tv &&
				   (now.tv_sec > t->deadline.tv_sec ||
				    (now.tv_sec == t->deadline.tv_sec &&
				     now.tv_nsec >= t->deadline.tv_nsec))) {
				t->state = T_RUN;
				t->res_ret = 0;
			}
		}

		run = pick_run();
		if (!run)
			continue;
		if (run->state == T_DEAD) {
			term_destroy(run);
			continue;
		}
		if (!base_ready)
			continue;
		restore_live(run);
		cur = run;
		ctx_switch_to_term(run);
		if (run->state == T_DEAD) {
			cur = NULL;
			term_destroy(run);
		} else {
			save_live(run);
			cur = NULL;
		}
	}
	return 0;
}

static void
default_socket_path(char *buf, size_t size)
{
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	const char *wl = getenv("WAYLAND_DISPLAY");

	if (!xdg || !*xdg) {
		fprintf(stderr, "underterm server: XDG_RUNTIME_DIR is not set\n");
		exit(1);
	}
	if (wl && *wl) {
		if ((size_t)snprintf(buf, size, "%s/underterm-%s.sock",
				xdg, wl) >= size) {
			fprintf(stderr, "underterm server: socket path is too long\n");
			exit(1);
		}
	} else {
		if ((size_t)snprintf(buf, size, "%s/underterm.sock", xdg) >= size) {
			fprintf(stderr, "underterm server: socket path is too long\n");
			exit(1);
		}
	}
}

int
server_main(const char *path)
{
	char defpath[PATH_MAX];
	int inherited = 0;
	struct sigaction sa;
	struct sockaddr_un un;

	if (!path) {
		default_socket_path(defpath, sizeof(defpath));
		path = defpath;
	}
	if (*path && strspn(path, "0123456789") == strlen(path)) {
		listen_fd = atoi(path);
		inherited = 1;
	} else {
		int probe;

		if (strlen(path) >= sizeof(un.sun_path)) {
			fprintf(stderr, "underterm server: socket path is too long\n");
			return 1;
		}
		snprintf(socket_path, sizeof(socket_path), "%s", path);
		memset(&un, 0, sizeof(un));
		un.sun_family = AF_UNIX;
		snprintf(un.sun_path, sizeof(un.sun_path), "%s", path);

		probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (probe >= 0) {
			if (connect(probe, (struct sockaddr *)&un, sizeof(un)) == 0) {
				fprintf(stderr, "underterm server: already running at %s\n",
						path);
				close(probe);
				return 1;
			}
			close(probe);
		}
		unlink(path);
		listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK |
				SOCK_CLOEXEC, 0);
		if (listen_fd < 0) {
			fprintf(stderr, "underterm server: socket: %s\n",
					strerror(errno));
			return 1;
		}
		if (bind(listen_fd, (struct sockaddr *)&un, sizeof(un)) < 0) {
			fprintf(stderr, "underterm server: bind %s: %s\n", path,
					strerror(errno));
			close(listen_fd);
			return 1;
		}
		chmod(path, 0600);
		if (listen(listen_fd, 128) < 0) {
			fprintf(stderr, "underterm server: listen: %s\n",
					strerror(errno));
			close(listen_fd);
			unlink(path);
			return 1;
		}
	}
	if (inherited) {
		int fl = fcntl(listen_fd, F_GETFL);
		if (fl >= 0)
			fcntl(listen_fd, F_SETFL, fl | O_NONBLOCK);
		fcntl(listen_fd, F_SETFD, FD_CLOEXEC);
	}

	if (pipe2(sigfd, O_NONBLOCK | O_CLOEXEC) < 0) {
		fprintf(stderr, "underterm server: pipe: %s\n", strerror(errno));
		return 1;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = server_sigchld;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_RESTART;
	sigaction(SIGCHLD, &sa, NULL);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = server_sigstop;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGUSR1, SIG_IGN);

#ifdef TU_THREADS
	if (sem_init(&sched_go, 0, 0) < 0) {
		fprintf(stderr, "underterm server: sem: %s\n",
				strerror(errno));
		return 1;
	}
#endif
#ifdef O_PATH
	server_cwd_fd = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
#else
	server_cwd_fd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
	if (server_cwd_fd < 0) {
		fprintf(stderr, "underterm server: cwd: %s\n", strerror(errno));
		return 1;
	}
	server_active = 1;
	server_loop();
#ifdef TU_THREADS
	sem_destroy(&sched_go);
#endif
	if (server_cwd_fd >= 0)
		close(server_cwd_fd);
	if (listen_fd >= 0)
		close(listen_fd);
	if (sigfd[0] >= 0)
		close(sigfd[0]);
	if (sigfd[1] >= 0)
		close(sigfd[1]);
	if (!inherited && socket_path[0])
		unlink(socket_path);
	return 0;
}
