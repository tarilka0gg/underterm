"""What a keeper costs: memory, wake-ups, and the time it puts between a program and who looks at it.

    python3 measure.py -o FILE [-t TEXT] [-r ROUNDS] [memory] [idle] [keys] [flood] [interrupt] [start] [rewrap]

Prints a line for each thing measured (the median of the rounds, and the smallest and largest), and adds every single number
to FILE as JSON lines. TEXT is some 100 MB of text; the first lines of it fill the scrollbacks too. Needs `speed` (made by
"make speed") and a keeper; UT_KEEPER says which. A sandboxed keeper cannot be looked at by its own user: start this as root
with UT_USER=NAME, then only one child stays root, to read /proc/PID/smaps_rollup, and everything else runs as NAME."""

import argparse
import json
import os
import pty
import pwd
import random
import re
import select
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import time

from client import HERE, KEEPER, Client, Session, cpu, status

SPEED = os.environ.get("UT_SPEED", os.path.join(HERE, "..", "speed"))
ROWS_OF_ART = 100000


def looker():
    """The child that stays root, and we become the user."""
    user = pwd.getpwnam(os.environ["UT_USER"])
    ours, its = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    if os.fork() == 0:
        ours.close()
        while pid := its.recv(100):
            try:
                with open("/proc/%d/smaps_rollup" % int(pid)) as f:
                    its.send(f.read().encode())
            except OSError as e:
                its.send(str(e).encode())
        os._exit(0)
    its.close()
    os.setgroups([])
    os.setgid(user.pw_gid)
    os.setuid(user.pw_uid)
    os.environ.update(HOME=user.pw_dir, USER=user.pw_name)
    return ours


class Measure:
    def __init__(self, args, look):
        self.args, self.look = args, look
        self.folder = tempfile.mkdtemp(prefix="utk-measure-")
        self.file = open(args.o, "a") if args.o else None

    def note(self, what, **numbers):
        """One raw result."""
        if self.file:
            self.file.write(json.dumps({"at": time.strftime("%H:%M:%S"), "load": os.getloadavg()[0], "what": what, **numbers}) + "\n")
            self.file.flush()

    def say(self, what, values, unit, digits=1):
        values = sorted(values)
        print("%-62s %9.*f %s  (%.*f to %.*f)" % (what, digits, statistics.median(values), unit, digits, values[0], digits, values[-1]), flush=True)

    # ---- memory

    def rollup(self, pid):
        """Memory in MiB: rss, pss (what is shared counts only in part), private (goes away with the process)."""
        if self.look:
            self.look.send(b"%d" % pid)
            text = self.look.recv(65536).decode()
        else:
            with open("/proc/%d/smaps_rollup" % pid) as f:
                text = f.read()
        kb = {name: int(n) for name, n in re.findall(r"^(\w+): +(\d+) kB$", text, re.M)}
        return {"rss": kb["Rss"] / 1024, "pss": kb["Pss"] / 1024, "private": (kb["Private_Clean"] + kb["Private_Dirty"]) / 1024}

    def art(self):
        """Rows of 120 half blocks, each with two colours of its own, as picture viewers print them."""
        path = os.path.join(self.folder, "art")
        if not os.path.exists(path):
            rand = random.Random(1)
            rows = []
            for y in range(2000):
                a, b, c = (rand.randrange(256) for _ in range(3))
                rows.append("".join("\033[38;2;%d;%d;%d;48;2;%d;%d;%dm▀" % (
                    (a + 2 * x) % 256, (b + x) % 256, (c + y) % 256, (a + 2 * x + 1) % 256, (b + 3 * x) % 256, (c + y + 9) % 256)
                    for x in range(120)) + "\033[m\n")
            with open(path, "w") as f:
                for i in range(ROWS_OF_ART // len(rows)):
                    f.writelines(rows)
        return path

    def memory(self):
        text = self.args.t
        cases = [
            ("empty, nobody ever there", "exec cat", 0),
            ("empty, one client", "exec cat", 1),
            ("10,000 rows of text, one client", "head -n 10000 %s; echo; echo filled; exec cat" % text, 1),
            ("100,000 rows of text, one client", "head -n 100000 %s; echo; echo filled; exec cat" % text, 1),
            ("100,000 rows of full-colour art, one client", "cat %s; echo; echo filled; exec cat" % self.art(), 1),
        ]
        for name, command, clients in cases:
            sums = {}
            for _ in range(self.args.r):
                with Session(command, size="120x40") as s:
                    for _ in range(clients):
                        c = s.client(120, 40)
                        c.until(lambda c: c.number, 20)
                    if "filled" in command:
                        c.shows("filled", 60)
                        c.quiet(0.3)
                    time.sleep(1)
                    keeper = self.rollup(s.keeper())
                    parent = self.rollup(s.process.pid)
                    peak = status(s.keeper(), "VmHWM") / (1 << 20)
                    rows = [c.top, c.top - c.rows(0, 1)[1]] if clients else [0, 0]
                    self.note("memory: " + name, keeper=keeper, parent=parent, peak=peak, rows=rows)
                for key in keeper:
                    sums.setdefault("keeper " + key, []).append(keeper[key])
                sums.setdefault("keeper peak rss", []).append(peak)
                sums.setdefault("parent private", []).append(parent["private"])
            for key in sums:
                self.say("%s: %s" % (name, key), sums[key], "MiB", 2)
            if rows[0]:
                print("    rows that scrolled off: %d, still there: %d" % tuple(rows))

    # ---- wake-ups

    def idle(self):
        for clients in 0, 1, 3:
            wakes = {"keeper": [], "parent": []}
            for _ in range(self.args.r):
                with Session("exec cat", size="120x40") as s:
                    held = [s.client(120, 40) for _ in range(clients)]
                    for c in held:
                        c.quiet(0.3)
                    time.sleep(7)  # what is left to do after someone came or went is over in 5 s
                    pids = {"keeper": s.keeper(), "parent": s.process.pid}
                    count = {who: status(pid, "voluntary_ctxt_switches") + status(pid, "nonvoluntary_ctxt_switches") for who, pid in pids.items()}
                    used = {who: cpu(pid) for who, pid in pids.items()}
                    time.sleep(10)
                    for who, pid in pids.items():
                        n = status(pid, "voluntary_ctxt_switches") + status(pid, "nonvoluntary_ctxt_switches") - count[who]
                        wakes[who].append(n / 10)
                        self.note("idle", who=who, clients=clients, switches=n, seconds=10, cpu=cpu(pid) - used[who])
            for who in wakes:
                self.say("idle, %d clients: wake-ups of the %s" % (clients, who), wakes[who], "/s")

    # ---- a key

    def keys(self):
        cat = ["sh", "-c", "stty raw -echo; exec cat -u"]
        bash = ["bash", "--norc", "--noprofile", "-i"]
        n, gap = "300", "20"
        results = {}

        def one(name, which, line):
            took = sorted(float(x) for x in subprocess.run([SPEED, "keys", n, gap, which] + line, stdout=subprocess.PIPE, check=True, text=True).stdout.split())
            mine = {"median": statistics.median(took), "p99": took[int(len(took) * 0.99)], "largest": took[-1]}
            self.note("key: " + name, n=len(took), **mine)
            for key, value in mine.items():
                results.setdefault((name, key), []).append(value)

        for _ in range(self.args.r):
            for program, which, command in ("cat -u", "x", cat), ("bash", "x-", bash):
                one("%s, bare pty" % program, which, command)
                with Session(command, size="120x40") as s:
                    one("%s, keeper" % program, which, ["@" + s.path])
        for name, key in results:
            self.say("a key until its echo, %s: %s" % (name, key), results[name, key], "µs", 0)

    # ---- a lot of output

    def flood(self):
        size = os.path.getsize(self.args.t)
        subprocess.run(["cat", self.args.t], stdout=subprocess.DEVNULL)  # from now on it is in memory
        go, done = os.path.join(self.folder, "go"), os.path.join(self.folder, "done")
        script = ("while [ ! -e %s ]; do sleep 0.02; done; a=$EPOCHREALTIME; cat %s; b=$EPOCHREALTIME; echo $a $b > %s.new; mv %s.new %s; read x" %
                  (go, self.args.t, done, done, done))
        command = ["bash", "-c", script]

        def timed():
            for path in go, done:
                if os.path.exists(path):
                    os.unlink(path)

            def wait():
                with open(go, "w"):
                    pass
                while not os.path.exists(done):
                    time.sleep(0.02)
                with open(done) as f:
                    a, b = f.read().split()
                return float(b) - float(a)

            return wait

        results = {}

        def result(name, seconds, **more):
            self.note("flood: " + name, bytes=size, seconds=seconds, **more)
            results.setdefault(name, []).append(seconds)

        for _ in range(self.args.r):
            wait = timed()
            reader = subprocess.Popen([SPEED, "read"] + command, stdout=subprocess.PIPE)
            time.sleep(0.3)
            result("trivial reader", wait())
            reader.kill()
            reader.wait()
            for clients in 0, 1, 3:
                wait = timed()
                with Session(command, size="120x40") as s:
                    watchers = [subprocess.Popen([SPEED, "watch", s.path], stdout=subprocess.PIPE, text=True) for _ in range(clients)]
                    time.sleep(0.3)
                    before = cpu(s.keeper())
                    took = wait()
                    used = cpu(s.keeper()) - before
                for w in watchers:
                    w.wait()
                result("keeper, %d clients" % clients, took, cpu=used, frames=[w.stdout.read().split() for w in watchers])
            if shutil.which("tmux"):
                wait = timed()
                name = "utk-%d" % os.getpid()
                subprocess.run(["tmux", "-L", name, "-f", "/dev/null", "new-session", "-d", "-x", "120", "-y", "40", *command], check=True)
                result("tmux, nobody attached", wait())
                subprocess.run(["tmux", "-L", name, "kill-server"])
        for name in results:
            self.say("%d MB printed by cat: %s" % (size // 1000000, name), results[name], "s", 2)

    # ---- Ctrl-C while it pours

    def interrupt(self):
        """A program prints as fast as it can: the time from Ctrl-C until the shell's next prompt, on a bare pty whose
        reader throws everything away, and on a client's screen."""
        os.environ["PS1"] = "ready> "
        shell = ["bash", "--norc", "--noprofile", "-i"]
        pour = "yes 'the quick brown fox jumps over the lazy dog'\r"
        rand = random.Random(1)
        results = {"bare pty": [], "a client's screen": []}

        pid, fd = pty.fork()
        if pid == 0:
            os.execvp(shell[0], shell)

        def read(seconds, until=None):
            tail, end = b"", time.monotonic() + seconds
            while time.monotonic() < end:
                if select.select([fd], [], [], 0.05)[0]:
                    tail = tail[-10:] + os.read(fd, 65536)
                    if until and until in tail:
                        return
            if until:
                raise AssertionError("no prompt came")

        def prompt(c):
            rows = [row for row in c.screen.text() if row.strip()]
            return rows and rows[-1].strip() == "ready>"

        read(10, b"ready> ")
        with Session(shell, size="120x40") as s:
            c = s.client(120, 40)
            c.until(prompt, 10)
            for _ in range(self.args.r * 4):
                os.write(fd, pour.encode())
                read(0.3 + rand.random() / 2)
                at = time.monotonic()
                os.write(fd, b"\x03")
                read(20, b"ready> ")
                results["bare pty"].append((time.monotonic() - at) * 1e3)

                c.type(pour)
                end = time.monotonic() + 0.3 + rand.random() / 2
                while time.monotonic() < end:
                    c.step(0.05)
                at = time.monotonic()
                c.type("\x03")
                c.until(prompt, 20)
                results["a client's screen"].append((time.monotonic() - at) * 1e3)
        os.close(fd)
        os.waitpid(pid, 0)
        for name in results:
            self.note("interrupt: " + name, ms=results[name])
            self.say("Ctrl-C during a flood until the prompt: " + name, results[name], "ms")

    # ---- the beginning

    def start(self):
        results = {}
        program = ["sh", "-c", "echo hello; exec cat"]
        env = dict(os.environ, XDG_RUNTIME_DIR=self.folder, UT_PATH=os.path.join(self.folder, "start"))

        def add(name, value):
            self.note("start: " + name, us=value)
            results.setdefault(name, []).append(value)

        for _ in range(self.args.r * 10):
            out = subprocess.run([SPEED, "startbare", *program], stdout=subprocess.PIPE, check=True, text=True).stdout
            add("the program's first output, bare pty", float(out))
            for sandbox in "full", "off":
                out = subprocess.run([SPEED, "start", KEEPER, "new", "--sandbox", sandbox, "--listen", env["UT_PATH"], "--", *program],
                                     stdout=subprocess.PIPE, check=True, text=True, env=env).stdout.split()
                add("sandbox %s, the socket serves" % sandbox, float(out[0]))
                add("sandbox %s, a client shows the first output" % sandbox, float(out[1]))
                subprocess.run([KEEPER, "end", out[2]], env=env, check=True, stdout=subprocess.DEVNULL)
        with Session("exec cat", size="120x40") as s:
            for _ in range(self.args.r * 10):
                out = subprocess.run([SPEED, "first", s.path], stdout=subprocess.PIPE, check=True, text=True).stdout.split()
                add("one more client has its first frame", float(out[0]))
        for name in results:
            self.say(name, results[name], "µs", 0)

    # ---- another width

    def rewrap(self):
        cases = [("text, 100,000 rows", "head -n 100000 %s; echo; echo filled; exec cat" % self.args.t),
                 ("full-colour art, 32 MiB", "cat %s; echo; echo filled; exec cat" % self.art())]
        for name, command in cases:
            for to in 60, 20:
                took, peaks = [], []
                for _ in range(self.args.r):
                    with Session(command, size="120x40") as s:
                        c = s.client(120, 40)
                        c.shows("filled", 60)
                        c.quiet(0.5)
                        keeper = s.keeper()
                        before, top = status(keeper, "VmHWM"), c.top
                        at = time.monotonic()
                        c.resize(to, 40)
                        c.until(lambda c: c.screen.cols == to, 30)
                        ms = (time.monotonic() - at) * 1e3
                        peak = status(keeper, "VmHWM")
                        self.note("rewrap: " + name, to=to, ms=ms, before=before, peak=peak, rows=[top, c.top])
                        took.append(ms)
                        peaks.append(peak / (1 << 20))
                self.say("120 to %d columns, %s: time" % (to, name), took, "ms")
                self.say("120 to %d columns, %s: most memory" % (to, name), peaks, "MiB")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-o")
    p.add_argument("-t", default="/var/tmp/ctp-work/utweb/bench/meter/corpora/plain100")
    p.add_argument("-r", type=int, default=5)
    p.add_argument("what", nargs="*", default=["memory", "idle", "keys", "flood", "interrupt", "start", "rewrap"])
    args = p.parse_args()
    file = open(args.o, "a") if args.o else None  # (as root, if we are: the folder may be somebody else's)
    look = looker() if os.geteuid() == 0 else None
    m = Measure(argparse.Namespace(**{**vars(args), "o": None}), look)
    m.file = file
    with open("/proc/loadavg") as f:
        load = f.read().strip()
    head = {"command": " ".join(sys.argv), "keeper": KEEPER, "options": os.environ.get("UT_KEEPER_OPTIONS", ""), "kernel": os.uname().release,
            "load": load, "date": time.strftime("%Y-%m-%d %H:%M")}
    m.note("begin", **head)
    print("# " + json.dumps(head), flush=True)
    try:
        for what in args.what:
            getattr(m, what)()
    finally:
        shutil.rmtree(m.folder)
    with open("/proc/loadavg") as f:
        print("# load at the end: " + f.read().strip())


if __name__ == "__main__":
    main()
