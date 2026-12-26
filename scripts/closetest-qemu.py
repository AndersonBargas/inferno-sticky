#!/usr/bin/env python3
"""What an app leaves behind when it goes: every window program of the
Sticky opened and ended over and over in QEMU, the way a finger does it.

The soak test (scripts/soak-qemu.py) ends its programs with killgrp from a
shell, all but Virgil.  A person taps the X, or the start menu's "kill" and
then the window, and those go through the program's own code: a process it
forgets, or a copy of its connection to the wm in another program, keeps a
dead window on the screen.  This test taps, and after each time compares
the system with what it was before the program opened:

    processes   every process of ps.  The wm keeps one Wmsrv
                process for each client, so a window that stays counts here
    wmctl       who holds a connection to the wm (/prog/*/fd)
    memory      the main, heap and image pools (/dev/memory), over the
                rounds, and main by the caller of malloc (/dev/memtags)

    python3 scripts/closetest-qemu.py                       # the image's own programs
    python3 scripts/closetest-qemu.py --apps todo,about --rounds 6
    python3 scripts/closetest-qemu.py --img out/soak-image/flash.bin --apps all
    python3 scripts/closetest-qemu.py --nojit

The apps of Virgil's catalog need an image that has them:
APPS="clock tetris ..." ./scripts/mksoakimage.sh.  Each app runs in a QEMU
of its own, --jobs at a time.  See docs/closetest.md.

Files, in --out (default out/closetest): report.md, and for each app
<app>.log (the UART) and <app>.png (the screen when something stayed).
Exit status 0 pass, 1 fail, 2 could not run.
"""

import argparse
import collections
import concurrent.futures
import importlib.util
import os
import re
import shutil
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_spec = importlib.util.spec_from_file_location("soak", os.path.join(ROOT, "scripts/soak-qemu.py"))
soak = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(soak)

# 400x240 logical coordinates, as in soak-qemu.py and smoke-qemu.sh.  The
# start menu's rows are 25 px (wm/toolbar.b); a window opens where it does
# with one shell window on the screen.
KILL = (30, 45)         # the start menu's "kill"


class App:
    def __init__(self, x, menu=0, tap=None, draw=5, body=(60, 80), kill=True, then=None, mod="", serves=()):
        self.x = x              # its own close button
        self.menu = menu        # y of its row in the start menu; 0: typed, "app <name>"
        self.tap = tap          # or a tap that opens it
        self.draw = draw        # seconds until it is ready for a tap
        self.body = body        # where "kill" taps it
        self.kill = kill        # the start menu can be reached with it open
        self.then = then        # a tap once it is open
        self.mod = mod          # ended from a shell instead (see Session.pull)
        self.serves = serves    # services it starts, once, and leaves on purpose


SYSTEM = {
    "shell": App((378, 22), menu=70),
    "todo": App((387, 11), menu=95),
    "acme": App((189, 11), menu=120, draw=7),
    "memory": App((229, 11), menu=145),
    "virgil": App((387, 11), menu=170, draw=7),
    "about": App((270, 11), menu=195),
    # it covers the bar while it is up, and the menu's "kill" with it
    "keyboard": App((370, 226), tap=soak.KBD, kill=False),
    # the tasks end with the keyboard they opened still up ("+", New item)
    "todo-kbd": App(soak.KBDHIDE, menu=95, then=(382, 35), mod="Todo"),
}
CATALOG = {
    "clock": App((125, 10)),
    "connect4": App((387, 11)),
    "minesweeper": App((167, 11)),
    "music": App((385, 22)),
    "reversi": App((387, 11)),
    "snake": App((262, 11)),
    "stopwatch": App((169, 11)),
    # as tall as the screen: it covers the start button
    "tetris": App((174, 11), kill=False),
    "chess": App((387, 11), draw=14),
    "charon": App((387, 11), draw=14, serves=("Cs",)),
}
ALL = dict(SYSTEM, **CATALOG)

# The guest side, Inferno sh in a group of its own: one reading after the
# other on the console.  The Log window keeps the last 256 lines of the
# console, so it is filled before the first one.  It sleeps between two
# readings: printing without a stop leaves the collector no idle moment, and
# what a killed program had stays for half a minute.
READER = """load std expr
c='#c/cons'
seq 1 300 > $c
while {~ 1 1} {
	echo close: begin > $c
	ps > $c
	echo close: fds > $c
	grep -n wmctl /prog/[0-9]*/fd > $c >[2] /dev/null
	echo close: pools > $c
	cat /dev/memory > $c
	echo close: tags > $c
	cat /dev/memtags > $c
	echo close: end > $c
	sleep 2
}"""

MEMSTEADY = 12      # seconds the memory in use has to stand still
MEMMAX = 150        # and how long to wait for that

PS = re.compile(r"^\s*(\d+)\s+(\d+)\s+\S+\s+\S+\s+\S+\s+\d+K\s+(\S+)\s*$")
HOLD = re.compile(r"^/prog/(\d+)/fd:\d+:.*wmctl")


class Reading:
    def __init__(self, lines):
        self.procs, self.holds, self.pools, self.tags = {}, collections.Counter(), {}, {}
        for t in lines:
            m = PS.match(t)
            if m:
                # "Ps[$Sys]" is Ps in a system call, seen with the JIT off
                self.procs[int(m.group(1))] = (int(m.group(2)), m.group(3).split("[")[0])
                continue
            m = HOLD.match(t)
            if m:
                self.holds[int(m.group(1))] += 1
                continue
            m = soak.POOL.match(t)
            if m:
                self.pools[m.group(8)] = int(m.group(1))
                continue
            m = soak.TAG.match(t)
            if m:
                self.tags[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)))
        # the reader itself: the group ps ran in
        mine = {g for g, mod in self.procs.values() if mod == "Ps"}
        self.procs = {p: v for p, v in self.procs.items() if v[0] not in mine}
        self.holds = {p: n for p, n in self.holds.items() if p in self.procs}

    def used(self):
        return sum(self.pools.values())

    def ok(self):
        return len(self.pools) == 3 and len(self.procs) > 0

    def new(self, base):
        return sorted(set(self.procs) - set(base.procs))


def diff(base, now):
    """What is there now and was not, and the other way round, in words."""
    # by pid: the module ps shows is the one running, and changes
    out = []
    for word, pids, r in (("left", now.new(base), now), ("gone", base.new(now), base)):
        if pids:
            out.append("%s: %s" % (word, ", ".join("%s (pid %d, group %d)" % (r.procs[p][1], p, r.procs[p][0]) for p in pids)))
    h = sorted(p for p, n in now.holds.items() if n > base.holds.get(p, 0))
    if h:
        out.append("wmctl held by " + ", ".join("%s (pid %d)" % (now.procs[p][1], p) for p in h))
    return "; ".join(out)


class Session:
    def __init__(self, name, a):
        self.name, self.a = name, a
        self.app = ALL[name]
        self.img = os.path.join(a.out, name + ".bin")
        shutil.copyfile(a.img, self.img)
        self.g = soak.Guest(self.img, a.psram, os.path.join(a.out, name + ".log"))

    def stop(self):
        self.g.stop()
        os.unlink(self.img)

    def tap(self, xy):
        """A tap the wm saw: a busy QEMU can miss a short one."""
        for _ in range(3):
            at = len(self.g.lines)
            self.g.tap(xy)
            if self.g.wait(r"wm: touch down x=%d y=%d" % xy, 3, at) >= 0:
                return

    def menu(self, y):
        self.tap(soak.START)
        time.sleep(2.5)     # slower with several QEMUs at a time
        self.tap((30, y))

    def setup(self):
        g = self.g
        if g.wait(r"toolbar: menu last index", 180) < 0:
            return "the window system did not come up"
        time.sleep(6)
        at = len(g.lines)
        self.menu(soak.SHELL[1])
        if g.wait(r"wm: join client", 60, at) < 0:
            return "the start menu did not open a shell"
        time.sleep(5)
        if self.a.nojit:
            g.type("echo 0 > /dev/jit")
        for line in READER.split("\n"):
            g.type("echo '%s' >> /tmp/closetest" % line.replace("'", "''"))
            time.sleep(0.25)
        g.type("load std; {pctl newpgrp; sh /tmp/closetest} &")
        if self.reading(150) is None:
            return "the reader did not start"
        return None

    def reading(self, timeout=60):
        """One reading that starts from now on."""
        g = self.g
        i = g.wait(r"^close: begin", timeout, len(g.lines))
        if i < 0:
            return None
        j = g.wait(r"^close: end", 60, i)
        if j < 0:
            return None
        r = Reading([t for _, t in g.lines[i:j]])
        return r if r.ok() else self.reading(timeout)

    def pull(self):
        """Have the shell end the program from under the keyboard, later:
        by then what is typed goes to the program."""
        self.g.type("{sleep 25; for i in `{ps | grep ' %s$' | awk '{print $1}'} {echo killgrp > /prog/$i/ctl}} &"
                    % self.app.mod)
        time.sleep(1)

    def open(self):
        g, app = self.g, self.app
        at = len(g.lines)
        if app.tap:
            self.tap(app.tap)
        elif app.menu:
            self.menu(app.menu)
        else:
            g.type("app %s &" % self.name)
        if g.wait(r"wm: join client", 40, at) < 0:
            return False
        time.sleep(app.draw)
        if app.then:
            self.tap(app.then)
            time.sleep(app.draw)
        return True

    def end(self, how):
        if how == "close":
            self.tap(self.app.x)
        else:
            self.menu(KILL[1])
            time.sleep(1)
            self.tap(self.app.body)

    def settle(self, base):
        """The first reading equal to base, once its memory stopped falling,
        or the last one after --settle."""
        limit = time.time() + self.a.settle
        while True:
            r = self.reading()
            if r is None or diff(base, r) and time.time() > limit:
                return r
            if not diff(base, r):
                break
        # The processes go first.  What the program had is freed by the
        # collector, in rounds between other work: wait for the last of them.
        low, since = r.used(), time.time()
        limit = since + MEMMAX
        while time.time() - since < MEMSTEADY and time.time() < limit:
            r = self.reading()
            if r is None or diff(base, r):
                return r
            if r.used() < low - 1024:
                low, since = r.used(), time.time()
        return r

    def pulled(self, base):
        """After pull: the program's window must go, the keyboard stays."""
        limit = time.time() + self.a.settle + 25
        while True:
            r = self.reading()
            if r is None:
                return "no reading any more"
            new = [r.procs[p][1] for p in r.new(base)]
            if self.app.mod not in new and new.count("Wmsrv") == 1:
                return ""
            if time.time() > limit:
                return "a dead window stays while the keyboard is up; " + diff(base, r)


def run(name, a):
    """One app: (rows, problems).  A row is (how, round, Reading)."""
    s = Session(name, a)
    rows, bad, broken = [], [], False
    try:
        e = s.setup()
        if e:
            return rows, [e]
        base = s.reading()
        for how in a.how.split(","):
            if how == "kill" and (not s.app.kill or s.app.mod):
                continue
            for n in range(1, a.rounds + 1):
                what = "%s, round %d" % (how, n)
                at = len(s.g.lines)
                if s.app.mod:
                    s.pull()
                if not s.open():
                    bad.append(what + ": it did not open")
                    broken = True
                    break
                up = s.reading()
                if up is None or not up.new(base):
                    bad.append(what + ": it exited on its own")
                    broken = True
                    break
                if s.app.mod:
                    d = s.pulled(base)
                    if d:
                        bad.append(what + ": " + d)
                        s.g.shot(os.path.join(a.out, name + ".png"))
                        broken = True
                        break
                s.end(how)
                r = s.settle(base)
                if r is None:
                    bad.append(what + ": no reading any more")
                    broken = True
                    break
                for p in r.new(base):
                    if r.procs[p][1] in s.app.serves and r.procs[p][1] not in [v[1] for v in base.procs.values()]:
                        base.procs[p] = r.procs[p]
                        base.holds[p] = 0
                rows.append((how, n, r))
                d = diff(base, r)
                if d:
                    broken = True
                    bad.append(what + ": " + d)
                    s.g.shot(os.path.join(a.out, name + ".png"))
                    break       # the next round would open under a dead window
                for _, t in s.g.lines[at:]:
                    if soak.BAD.search(t):
                        bad.append("%s: %s" % (what, t.strip()[:160]))
            if broken:
                break
    finally:
        s.stop()
    # the same line of the log, once
    bad = sorted(set(bad), key=bad.index)
    for how in a.how.split(","):
        ys = [r.used() for h, _, r in rows if h == how][a.warmup:]
        if len(ys) >= 3:
            up = soak.slope(ys) / 1024.0
            if up > a.max_slope:
                bad.append("%s: memory in use climbs %.1f KB a round (limit %g)" % (how, up, a.max_slope))
    return rows, bad


def report(a, results):
    fails = sum(1 for _, bad in results.values() if bad)
    with open(os.path.join(a.out, "report.md"), "w") as f:
        f.write("### Closing the apps: %s\n\n" % ("%d of %d FAIL" % (fails, len(results)) if fails else "pass"))
        f.write("%d rounds each%s; the memory is what main+heap+image have in use with the app gone, "
                "and its slope leaves out the first %d.\n\n" % (a.rounds, ", JIT off" if a.nojit else "", a.warmup))
        f.write("| app | ended by | rounds | first KB | last KB | KB a round | result |\n|---|---|---|---|---|---|---|\n")
        for name, (rows, bad) in results.items():
            for how in a.how.split(","):
                rs = [r for h, _, r in rows if h == how]
                mine = [b for b in bad if b.startswith(how) or "," not in b and ":" not in b]
                if not rs and not mine:
                    continue
                ys = [r.used() / 1024.0 for r in rs]
                sl = "%+.1f" % soak.slope(ys[a.warmup:]) if len(ys) - a.warmup >= 3 else ""
                f.write("| %s | %s | %d | %s | %s | %s | %s |\n" % (
                    name, how, len(rs), "%.0f" % ys[0] if ys else "", "%.0f" % ys[-1] if ys else "",
                    sl, "<br>".join(mine) or "ok"))
        f.write("\n")
        for name, (rows, bad) in results.items():
            if not any("climbs" in b for b in bad):
                continue
            grown = soak.callers(a, [{"tags": r.tags} for _, _, r in rows[a.warmup:]])
            f.write("%s: what grew in `main`, by the caller of malloc:\n\n| pc | bytes | blocks | function |\n|---|---|---|---|\n" % name)
            f.write("".join("| `%#010x` | %+d | %+d | %s |\n" % tuple(g) for g in grown) + "\n")
    with open(os.path.join(a.out, "report.md")) as f:
        print(f.read())
    return 1 if fails else 0


def idlegc(elf):
    """Does this kernel collect the way the device's does?"""
    try:
        with open(elf, "rb") as f:
            return b"\0idlegcdone\0" in f.read()
    except OSError:
        return False


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--img", default=os.path.join(ROOT, "out/soak-image/flash.bin"),
                    help="built with IDLEGC=1 ./scripts/mksoakimage.sh")
    ap.add_argument("--elf", default="", help="kernel.elf, to name the malloc callers (default: next to the image)")
    ap.add_argument("--out", default=os.path.join(ROOT, "out/closetest"))
    ap.add_argument("--apps", default=",".join(SYSTEM),
                    help="which, separated by commas; `all' adds the catalog's: " + " ".join(CATALOG))
    ap.add_argument("--how", default="close,kill", help="close (its own button), kill (the start menu's), or both")
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--warmup", type=int, default=2, help="rounds left out of the slope")
    ap.add_argument("--max-slope", type=float, default=10, help="KB a round the memory in use may climb")
    ap.add_argument("--settle", type=int, default=20, help="seconds a program has to be gone")
    ap.add_argument("--nojit", action="store_true", help="modules loaded by the test are interpreted")
    ap.add_argument("--anygc", action="store_true",
                    help="take a kernel built without IDLEGC=1, which collects more often than the device")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1), help="QEMUs at a time")
    ap.add_argument("--psram", default="8")
    a = ap.parse_args()

    names = list(ALL) if a.apps == "all" else a.apps.split(",")
    unknown = [n for n in names if n not in ALL]
    if unknown:
        print("closetest: no app %s (there are: %s)" % (" ".join(unknown), " ".join(ALL)), file=sys.stderr)
        return 2
    for path, hint in ((a.img, "IDLEGC=1 ./scripts/mksoakimage.sh"), (soak.QEMU, "./qemu/build.sh")):
        if not os.path.isfile(path):
            print("closetest: no %s (%s)" % (path, hint), file=sys.stderr)
            return 2
    elf = a.elf or os.path.join(os.path.dirname(a.img), "kernel.elf")
    if not a.anygc and not idlegc(elf):
        print("closetest: %s is missing or not built with IDLEGC=1, the option of the device's image "
              "(IDLEGC=1 ./scripts/mksoakimage.sh, or --anygc)" % elf, file=sys.stderr)
        return 2
    os.makedirs(a.out, exist_ok=True)

    results = {}
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        todo = {n: pool.submit(run, n, a) for n in names}
        for n, job in todo.items():
            results[n] = job.result()
            print("closetest: %-12s %s" % (n, "; ".join(results[n][1]) or "ok"), flush=True)
    return report(a, results)


if __name__ == "__main__":
    sys.exit(main())
