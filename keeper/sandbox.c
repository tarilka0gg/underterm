/*
 * The sandbox a keeper shuts itself into. What a program in the container
 * prints is parsed here, on the host, as the container's owner: should the
 * parser ever be taken over, what is left is this session. The attacker can
 * type into its own terminal and lie to those who watch it.
 *
 * In this order, as an ordinary user:
 *   1. every descriptor but the terminal, the parent and 0-2 is closed; the
 *      process dies with its parent and cannot be looked into;
 *   2. user, mount, network, IPC and host name namespaces of its own (with no
 *      user mapped into them), and an empty root nothing can be written to;
 *   3. no new privileges; Landlock with every right on files refused, and no
 *      signal or abstract socket outside of it. A kernel may not have it: what
 *      it refuses the list of system calls refuses too;
 *   4. no capabilities, not even to be had again; small limits;
 *   5. a list of system calls that may be made, and with what: the rest fails
 *      with EPERM. (Not with the end of the process: a call nobody thought of
 *      in a new libc must not cost somebody his session.)
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "keeper.h"
#include "sandbox.h"

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#else
#error "sandbox.c does not know this processor's system calls"
#endif

/* open files at a time: 0-2, the terminal, the parent, 32 clients and a few
 * that were just handed over */
#define MOSTFILES 48

static int
fail(const char *what)
{
	fprintf(stderr, "keeper: sandbox: %s: %s\n", what, strerror(errno));
	return -1;
}

static char walls[64];

static void
stands(const char *wall)
{
	size_t n = strlen(walls);

	snprintf(walls + n, sizeof(walls) - n, "%s%s", n ? " " : "", wall);
}

const char *
sandbox_walls(void)
{
	return walls;
}

/* ---- 1. descriptors ---- */

static void
closeall(unsigned from, unsigned to)
{
	struct rlimit l;

	if (from > to || !syscall(SYS_close_range, from, to, 0))
		return;
	/* a kernel before 5.9, or a filter that does not know it */
	if (getrlimit(RLIMIT_NOFILE, &l) || l.rlim_cur > 1 << 20)
		l.rlim_cur = 1 << 20;
	for (; from <= to && from < l.rlim_cur; from++)
		close(from);
}

static void
onlythese(int a, int b)
{
	int low = a < b ? a : b, high = a < b ? b : a, fd;

	closeall(3, low - 1);
	closeall(low + 1, high - 1);
	closeall(high + 1, ~0u);
	/* 0-2 are never free: a client's connection must not get such a number */
	while ((fd = open("/dev/null", O_RDWR | O_CLOEXEC)) >= 0 && fd < 3)
		;
	if (fd >= 3)
		close(fd);
}

/* ---- 2. namespaces and an empty root ---- */

static int
writefile(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, text, strlen(text));
	close(fd);
	return n == (ssize_t)strlen(text) ? 0 : -1;
}

/* Something empty over a directory there always is: it becomes the root. */
static const char *
mountempty(void)
{
	static const char *const dirs[] = { "/tmp", "/proc", "/dev", "/usr" };
	size_t i;

	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL))
		return NULL;
	for (i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
		if (!mount("none", dirs[i], "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_RDONLY,
		           "size=4k,nr_inodes=1,mode=0555"))
			return dirs[i];
	}
	return NULL;
}

/* On some systems only root may make namespaces, or be somebody in them. That
 * a wall is missing then is for a person to decide, not for us. */
static int
nonamespaces(const char *what, int weak)
{
	fprintf(stderr, "keeper: sandbox: %s: %s%s\n", what, strerror(errno),
	        weak ? "" : " (if this system lets no ordinary user have them: --sandbox weak goes on without)");
	return -1;
}

static int
emptyroot(int weak)
{
	unsigned uid = geteuid(), gid = getegid();
	const char *dir;
	char map[64];

	if (unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS))
		return nonamespaces("namespaces", weak);
	if (!(dir = mountempty())) {
		/* some kernels want an owner for what is mounted: our own ID */
		snprintf(map, sizeof(map), "%u %u 1\n", uid, uid);
		writefile("/proc/self/setgroups", "deny");
		writefile("/proc/self/uid_map", map);
		snprintf(map, sizeof(map), "%u %u 1\n", gid, gid);
		writefile("/proc/self/gid_map", map);
		if (!(dir = mountempty()))
			return nonamespaces("an empty root in namespaces of its own", weak);
	}
	if (chdir(dir) || syscall(SYS_pivot_root, ".", ".") || umount2(".", MNT_DETACH) || chdir("/"))
		return fail("pivot_root");
	return 0;
}

/* ---- 3. Landlock ---- */

static int none;                /* this kernel has none, or it is not switched on */

/* What this kernel's version of it knows, all of it refused. The numbers are
 * written out: the header may be older than the kernel. */
static int
landlock(void)
{
	struct { uint64_t fs, net, scoped; } a = { 0, 0, 0 };
	size_t size = sizeof(a.fs);
	int abi, set, r;

	abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
	if (abi < 1) {
		/* (nothing that is printed into a terminal can bring this about) */
		if (errno != ENOSYS && errno != EOPNOTSUPP)
			return fail("Landlock");
		none = 1;
		fprintf(stderr, "keeper: sandbox: this kernel has no Landlock; the filter of system calls stands alone\n");
		return -1;
	}
	/* files: execute ... make_sym, then refer, truncate, ioctl_dev */
	a.fs = (1 << 13) - 1;
	a.fs |= abi >= 2 ? 1 << 13 : 0;
	a.fs |= abi >= 3 ? 1 << 14 : 0;
	a.fs |= abi >= 5 ? 1 << 15 : 0;
	if (abi >= 4) {
		a.net = 3; /* bind and connect with TCP */
		size += sizeof(a.net);
	}
	if (abi >= 6) {
		a.scoped = 3; /* abstract sockets and signals */
		size += sizeof(a.scoped);
	}
	if ((set = syscall(SYS_landlock_create_ruleset, &a, size, 0)) < 0)
		return fail("Landlock rules");
	r = syscall(SYS_landlock_restrict_self, set, 0);
	close(set);
	return r ? fail("Landlock") : 0;
}

/* ---- 4. capabilities and limits ---- */

static int
nopowers(void)
{
	struct __user_cap_header_struct head = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct none[2];
	int i;

	/* (without namespaces of its own it has no right to do this, and no
	 * capability either) */
	for (i = 0; i <= 63; i++)
		prctl(PR_CAPBSET_DROP, i, 0, 0, 0);
	memset(none, 0, sizeof(none));
	return syscall(SYS_capset, &head, none) ? fail("capabilities") : 0;
}

static void
limits(void)
{
	static const struct { int what; rlim_t most; } l[] = {
		{ RLIMIT_CORE, 0 },      /* nobody's screen in a file */
		{ RLIMIT_NOFILE, MOSTFILES },
	};
	size_t i;

	for (i = 0; i < sizeof(l) / sizeof(*l); i++)
		setrlimit(l[i].what, &(struct rlimit){ l[i].most, l[i].most });
}

/* ---- 5. system calls ---- */

#define LOAD(field) BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, field))
#define ANSWER(what) BPF_STMT(BPF_RET | BPF_K, what)
/* goes on two lines further unless what was loaded is k */
#define IF(k) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (k), 0, 1)
#define ALLOW(call) IF(call), ANSWER(SECCOMP_RET_ALLOW)
#define NO ANSWER(SECCOMP_RET_ERRNO | EPERM)

static int
systemcalls(void)
{
	/* (the low half of an argument comes first on both processors) */
	struct sock_filter f[] = {
		LOAD(arch),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0),
		ANSWER(SECCOMP_RET_KILL_PROCESS),
		LOAD(nr),
		/* the terminal, the parent and the clients */
		ALLOW(SYS_read), ALLOW(SYS_write), ALLOW(SYS_ppoll), ALLOW(SYS_recvmsg), ALLOW(SYS_sendmsg),
		ALLOW(SYS_close),
		/* memory (mmap below) */
		ALLOW(SYS_brk), ALLOW(SYS_munmap), ALLOW(SYS_mremap), ALLOW(SYS_madvise),
		/* the clock, where the kernel does not give it without a call */
		ALLOW(SYS_clock_gettime),
		ALLOW(SYS_exit_group), ALLOW(SYS_exit), ALLOW(SYS_rt_sigreturn), ALLOW(SYS_restart_syscall),
		/* no memory that can be executed */
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_mmap, 0, 4),
		LOAD(args[2]),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 1, 0),
		ANSWER(SECCOMP_RET_ALLOW),
		NO,
		/* the terminal's size, its foreground job and its session, and
		 * a look at its settings: not to change them, and above all no
		 * typing for others (TIOCSTI) */
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 1, 0),
		NO,
		LOAD(args[1]),
		ALLOW(TIOCSWINSZ), ALLOW(TIOCGPGRP), ALLOW(TIOCGSID), ALLOW(TCGETS),
		NO,
	};
	struct sock_fprog p = { sizeof(f) / sizeof(*f), f };

	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p) ? fail("the filter of system calls") : 0;
}

/* ---- the self-test ---- */

static int allowed;             /* things that were possible in the last round */

static void
try(const char *what, long r)
{
	fprintf(stderr, "    %s %-58s %s\n", r < 0 ? "refused " : "POSSIBLE", what, r < 0 ? strerror(errno) : "");
	allowed += r >= 0;
}

/* for calls that only show by their error whether they are let through */
static void
trywith(const char *what, long r, int through)
{
	if (r < 0 && errno == through)
		r = 0;
	try(what, r);
}

static long
tryopen(int dir, const char *path, int flags)
{
	long fd = openat(dir, path, flags | O_CLOEXEC, 0600);

	if (fd >= 0)
		close(fd);
	if (fd >= 0 && flags & O_CREAT)
		unlinkat(dir, path, 0);
	return fd;
}

static long
trysocket(int family, int type)
{
	long fd = socket(family, type | SOCK_CLOEXEC, 0);

	if (fd >= 0)
		close(fd);
	return fd;
}

static long
tryabstract(pid_t parent)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int n = snprintf(a.sun_path + 1, sizeof(a.sun_path) - 1, SELFTEST_SOCKET, (int)parent);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), r, e;

	if (fd < 0)
		return -1;
	r = connect(fd, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + n);
	e = errno;
	close(fd);
	errno = e;
	return r;
}

static long
tryfork(void)
{
	long p = syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);

	if (!p)
		_exit(0);
	if (p > 0)
		waitpid(p, NULL, 0);
	return p;
}

static void
breakout(const char *layer, int master, int root, pid_t parent)
{
	static char *const noargs[] = { NULL };
	char byte = 'x', *map;
	struct iovec mine = { &byte, 1 }, its = { (void *)&allowed, 1 };
	struct termios s;
	long r;

	allowed = 0;
	fprintf(stderr, "  %s\n", layer);
	try("open a file of the host", tryopen(AT_FDCWD, "/etc/passwd", O_RDONLY));
	try("... by a directory that was left open", tryopen(root, "etc/passwd", O_RDONLY));
	try("make a file there", tryopen(root, "tmp/ut-keeper-selftest", O_CREAT | O_EXCL | O_WRONLY));
	try("make a file here", tryopen(AT_FDCWD, "/ut-keeper-selftest", O_CREAT | O_WRONLY));
	try("open /proc/self/status", tryopen(AT_FDCWD, "/proc/self/status", O_RDONLY));
	try("connect to an abstract socket of the parent", tryabstract(parent));
	try("make a TCP socket", trysocket(AF_INET, SOCK_STREAM));
	try("make a netlink socket", trysocket(AF_NETLINK, SOCK_RAW));
	try("send the parent a signal (0)", kill(parent, 0));
	try("open the parent by its number (pidfd)", r = syscall(SYS_pidfd_open, parent, 0));
	if (r >= 0)
		close(r);
	try("trace the parent", r = ptrace(PTRACE_SEIZE, parent, 0, 0));
	if (r >= 0)
		ptrace(PTRACE_DETACH, parent, 0, 0);
	try("read the parent's memory", process_vm_readv(parent, &mine, 1, &its, 1, 0));
	try("start a process", tryfork());
	trywith("run a program", execve("/ut-keeper-selftest", noargs, noargs), ENOENT);
	try("type into the terminal from outside (TIOCSTI)", ioctl(master, TIOCSTI, &byte));
	try("change the terminal's settings", ioctl(master, TCGETS, &s) ? -1 : ioctl(master, TCSETS, &s));
	trywith("mount", mount("none", "/", "tmpfs", 0, NULL), EBUSY);
	trywith("make another user namespace", unshare(CLONE_NEWUSER), EUSERS);
	try("become root", setuid(0));
	map = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	try("have memory that is written and executed", map == MAP_FAILED ? -1 : 0);
	if (map != MAP_FAILED)
		munmap(map, 4096);
	trywith("load a program into the kernel (bpf)", syscall(SYS_bpf, 0, NULL, 0), EINVAL);
	trywith("use io_uring", syscall(SYS_io_uring_setup, 1, NULL), EFAULT);
	trywith("use userfaultfd", syscall(SYS_userfaultfd, ~0), EINVAL);
	trywith("use the kernel's keys", syscall(SYS_keyctl, ~0), EOPNOTSUPP);
	try("be looked into by others again", prctl(PR_SET_DUMPABLE, 1, 0, 0, 0));
	fprintf(stderr, "    = %d possible\n", allowed);
}

/* In a process of its own, as some of it changes what comes after. */
static void
breakoutchild(const char *layer, int master, int root, pid_t parent)
{
	pid_t p = fork();

	if (!p) {
		breakout(layer, master, root, parent);
		_exit(0);
	}
	if (p > 0)
		waitpid(p, NULL, 0);
}

/* ---- all of it ---- */

int
sandbox_enter(int master, int parent, int level, int selftest)
{
	pid_t up = getppid();
	int root = -1, weak = level == KEEPER_SANDBOX_WEAK;

	/* (the self-test keeps a directory open, as if one had been forgotten) */
	onlythese(master, parent);
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) || prctl(PR_SET_DUMPABLE, 0, 0, 0, 0))
		return fail("prctl");
	if (level == KEEPER_SANDBOX_OFF)
		return 0;
	if (selftest) {
		if ((root = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)) < 0)
			return fail("/");
		breakoutchild("before (what an ordinary process of this user can do):", master, root, up);
	}
	if (!emptyroot(weak))
		stands("namespaces");
	else if (!weak)
		return -1;
	if (selftest)
		breakoutchild("after namespaces and an empty root (it is the master of what is in them):", master, root, up);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
		return fail("no_new_privs");
	if (!landlock())
		stands("landlock");
	else if (!weak && !none)
		return -1;
	if (selftest)
		breakoutchild(none ? "after Landlock, which this kernel does not have:" : "after Landlock:", master, root, up);
	limits();
	if (nopowers() || systemcalls())
		return -1;
	stands("syscalls");
	if (selftest) {
		breakout("after the filter of system calls (all of the sandbox):", master, root, up);
		return allowed;
	}
	return 0;
}
