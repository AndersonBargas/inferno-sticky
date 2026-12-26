#!/usr/bin/env python3
"""The kernel's clocks at the end of their range, in QEMU.

    python3 scripts/clocktest-qemu.py [case...]

A counter that goes round, or a difference that no longer fits an int, breaks
the system after 36 minutes, 72 minutes, 25 days, 50 days or more.  This gets
there in a minute, with kernels built with FAULTTEST=1 (never a release):

    ./scripts/faulttest-qemu.sh build                       # out/faulttest
    BOARD=reterminal-sticky EPDPARTIAL=1 OUT=$PWD/out/clocktest \\
        ./scripts/faulttest-qemu.sh build                   # out/clocktest
    WIFI=3 WIFIPHY=0 BOARD=reterminal-sticky OUT=$PWD/out/clockwifi \\
        ./scripts/faulttest-qemu.sh build                   # out/clockwifi

Two ways to get there (os/esp32s3/clock.c):

preset  the machine starts with its clocks LEAD seconds before the limit: the
        QEMU command line leaves the values in RTC memory.  `clocktest'
        (appl/test/clocktest.b) and `timesync' run on the devkitc image while
        the counter goes round; on the Sticky's (cases ui-*), taps, typing and
        refreshes before and after; and on one with the Wi-Fi blob but no
        radio (wifi-*), a timer of the blob.
jump    `echo clock N > /dev/healthtest' takes every clock N seconds ahead, as
        a light sleep does: what was stamped before is that much older (cases
        idle-*: a screen left alone).

Each case is a QEMU of its own.  The logs go to out/smoke/clock-*.log.
"""

import concurrent.futures
import importlib.util
import os
import re
import shutil
import socket
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "powerloss", os.path.join(ROOT, "scripts/powerloss-qemu.py"))
pl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pl)

DEVKITC = os.path.join(ROOT, "out/faulttest/flash.bin")
STICKY = os.path.join(ROOT, "out/clocktest/flash.bin")
WIFI = os.path.join(ROOT, "out/clockwifi/flash.bin")
HZ = 100
PRESET, MAGIC = 0x50001FF0, 0x4B434C43      # os/esp32s3/clock.c

# the limits, in microseconds since boot
LIMITS = {
    "us31": 1 << 31,                        # 35.8 min: us in an int
    "us32": 1 << 32,                        # 71.6 min: us in a ulong
    "ms31": (1 << 31) * 1000,               # 24.8 days: ms in an int
    "ms32": (1 << 32) * 1000,               # 49.7 days: ms in a ulong
    "tick31": (1 << 31) * (1000000 // HZ),  # 248 days: m->ticks in an int
    "tick32": (1 << 32) * (1000000 // HZ),  # 497 days: m->ticks
}


def preset(limit, lead):
    if limit is None:
        return []
    us = LIMITS[limit] - lead * 1000000
    ticks = us // (1000000 // HZ)
    args = []
    for off, v in (0, MAGIC), (4, ticks), (8, us & 0xFFFFFFFF), (12, us >> 32):
        args += ["-device", "loader,addr=0x%x,data=0x%x,data-len=4" % (PRESET + off, v)]
    return args


class Case:
    def __init__(self, name, img, log, limit=None, lead=0, args=()):
        self.name, self.limit, self.lead, self.bad = name, limit, lead, []
        self.t0 = time.time()
        self.m = pl.Machine(img, log, args=preset(limit, lead) + list(args))

    def expect(self, what, ok):
        if not ok:
            self.bad.append(what)

    def seen(self, pat, secs, start):
        """like Machine.wait, but a miss is a failure of the case, not its end"""
        end = time.time() + secs
        while time.time() < end:
            if re.search(pat, self.m.out[start:]):
                return True
            time.sleep(0.05)
        return False

    def msec(self):
        # a line of the kernel may come between the number and its newline
        return int(re.search(rb"(?m)^ *(\d+) *(?:\r?$|\[)", self.m.run("cat /dev/msec; echo")).group(1))

    def crossed(self, before, after):
        """the limit is between these two readings of /dev/msec"""
        at = LIMITS[self.limit] // 1000
        self.expect("the limit was not crossed (msec %d to %d)" % (before, after),
                    (at - before) % (1 << 32) <= (after - before) % (1 << 32))


def dis(c):
    """processes asleep, /dev/time and the timesync service across the limit"""
    c.m.boot()
    c.expect("preset", not c.limit or b"clock: preset ticks=" in c.m.out)
    before = c.msec()
    c.m.run("timesync -e 5m 127.0.0.1 &")
    start = len(c.m.out)
    c.m.type("clocktest 60")
    # up to the prompt: typed before it, the next command has it in its output
    if not c.seen(rb"clocktest: (all ok|\d+ FAILED)\n(?:.*\n)*; ", 150, start):
        c.bad.append("clocktest never ended: the clock stopped waking processes")
        return
    c.bad += [x.decode() for x in re.findall(rb"clocktest: FAIL (.*)\n", c.m.out[start:])]
    if c.limit:
        c.crossed(before, c.msec())
    # no network here: every sync fails, and the next try has a time
    st = c.m.run("cat /chan/timesync")
    c.expect("timesync gave up: no next sync", re.search(rb"(?m)^(next \d+|busy 1)$", st))


class Sticky(Case):
    """the Sticky in wm, with a shell window open"""

    def __init__(self, name, img, log, limit=None, lead=0):
        self.sock = img + ".mon"
        super().__init__(name, img, log, limit, lead,
                         ["-monitor", "unix:%s,server=on,wait=off" % self.sock])
        self.x, self.y = 400, 240

    def mon(self, s):
        self.s.sendall(s.encode() + b"\n")

    def tap(self, x, y):
        """The driver drops the points it reads during its wake pulse, 5 s
        after the last report, and a whole tap fits in there.  Its kernel
        says so, and only then the tap is made again, once: the next pulse
        is 5 s away.  A tap lost in any other way stays lost."""
        start = len(self.m.out)
        self.press(x, y)
        if self.seen(rb"touch: released in the wake, no press", 1, start):
            print("clocktest: %s: a tap fell in the wake pulse; again" % self.name, flush=True)
            self.press(x, y)

    def press(self, x, y):
        self.mon("mouse_move %d %d" % (2*x - self.x, 2*y - self.y))
        self.x, self.y = 2*x, 2*y
        time.sleep(0.4)
        self.mon("mouse_button 1")
        time.sleep(0.2)
        self.mon("mouse_button 0")

    def boot(self):
        self.m.wait(rb"toolbar: menu last index", 90)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(self.sock)
        time.sleep(4)
        start = len(self.m.out)
        self.tap(15, 224)
        time.sleep(3)
        self.tap(30, 70)
        self.m.wait(rb"wm: join client", 30, start)
        time.sleep(4)

    def draws(self, what, act, secs=12):
        """act() changes the screen: the panel must refresh"""
        start = len(self.m.out)
        act()
        self.expect("%s: no refresh in %d s" % (what, secs),
                    self.seen(rb"epd: (r#\d+ |framebuffer same)", secs, start))
        time.sleep(3)

    def menu(self):
        """the start menu opens and closes"""
        self.draws("touch", lambda: self.tap(15, 224))
        self.draws("touch", lambda: self.tap(300, 100))


def ui(c):
    """touch, typing and refreshes on both sides of the limit"""
    c.boot()
    c.expect("preset", b"clock: preset ticks=" in c.m.out)
    c.expect("the limit passed during the boot", time.time() - c.t0 < c.lead - 5)
    while time.time() - c.t0 < c.lead + 25:
        c.draws("typing", lambda: c.m.type("echo clock"))
        c.menu()
        time.sleep(2)
    c.expect("a reset", c.m.out.count(b"clock: preset") == 1)


def wifi(c):
    """a timer of the Wi-Fi blob (wifi/osi.c wifi_timertest)"""
    c.expect("no result", c.seen(rb"wifi: timertest .*\)\n", 150, 0))
    c.expect("the limit passed during the boot",
             not c.limit or re.search(rb"armed for \d{4,6} ms", c.m.out)
             and b"armed for 2000 ms" not in c.m.out)
    c.bad += [x.decode() for x in re.findall(rb"wifi: timertest (FAILED.*)\n", c.m.out)]


def idle(secs):
    def f(c):
        c.boot()
        # not while the panel shows the command itself: the jump is for a
        # screen at rest, and in a waveform it is a waveform that never ends
        start = len(c.m.out)
        c.m.type("sleep 8; echo clock %d > /dev/healthtest" % secs)
        # nor while a drawing waits for its refresh: it would seem to have
        # waited for the whole jump.  Any line of the log tells the new time.
        end = time.time() + 40
        while time.time() < end and not any(
                int(t) >= secs for t in re.findall(rb"\n\[ *(\d+)\.", c.m.out[start:])):
            time.sleep(0.2)
        c.expect("no jump of the clock", time.time() < end)
        time.sleep(1)
        c.draws("typing", lambda: c.m.type("echo clock"))
        c.menu()
        c.expect("the jump hit a refresh", b"WATCHDOG" not in c.m.out)
        c.expect("a false alarm of the panel", b"without a refresh" not in c.m.out)
    f.__doc__ = "a screen left alone for %d s" % secs
    return f


# name: (class, image, what, limit, seconds from the start to the limit)
CASES = {"dis-now": (Case, DEVKITC, dis, None, 0)}
for l in LIMITS:
    CASES["dis-" + l] = (Case, DEVKITC, dis, l, 45)
for l in LIMITS:
    CASES["ui-" + l] = (Sticky, STICKY, ui, l, 60)
CASES["wifi-now"] = (Case, WIFI, wifi, None, 0)
CASES["wifi-us32"] = (Case, WIFI, wifi, "us32", 20)
for n in 300, 2200, 4200:       # 5, 37 and 70 min
    CASES["idle-%d" % n] = (Sticky, STICKY, idle(n), None, 0)


def run(name, tmp):
    cls, src, what, limit, lead = CASES[name]
    img = os.path.join(tmp, name)
    log = os.path.join(pl.SMOKE, "clock-%s.log" % name)
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(src, img)
    c = cls(name, img, log, limit, lead)
    try:
        what(c)
    except SystemExit as e:
        return name, c.bad + [str(e)]
    if re.search(rb"panic|deadlock:|[Bb]roken:", c.m.out):
        c.bad.append("panic, deadlock or Broken in the log")
    c.m.kill()
    os.remove(img)
    return name, c.bad


def main():
    names = sys.argv[1:] or list(CASES)
    for n in names:
        if n not in CASES:
            sys.exit("clocktest: no case %s; there are: %s" % (n, " ".join(CASES)))
        if not os.path.exists(CASES[n][1]):
            sys.exit("clocktest: no image %s (see the top of this file)" % CASES[n][1])
    os.makedirs(pl.SMOKE, exist_ok=True)
    fail = 0
    with tempfile.TemporaryDirectory() as tmp, \
         concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
        for name, bad in ex.map(lambda n: run(n, tmp), names):
            print("clocktest: %s %s%s" % ("FAIL" if bad else "ok  ", name,
                  ": " + "; ".join(bad) if bad else ""), flush=True)
            fail += len(bad)
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
