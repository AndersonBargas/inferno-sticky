#!/usr/bin/env python3
"""Light sleep that fails or is killed at each step, in QEMU.

    python3 scripts/sleeptest-qemu.py [case...]

Needs the Sticky's kernel built with FAULTTEST=1 (never a release) and the
QEMU of qemu/build.sh:

    BOARD=reterminal-sticky OUT=$PWD/out/clocktest \\
        ./scripts/faulttest-qemu.sh build                   # out/clocktest

QEMU never enters light sleep, but everything around it runs: the microphone,
the touch and the panel stop, the clocks are programmed, and all of it is
given back.  /dev/faultctl (os/esp32s3/devfault.c) makes a step raise an
error or wait to be killed, and the chip refuse the sleep or seem to have
slept.

error   each step fails, the start of the microphone at the wake too.
kill    the program that asked for the sleep is killed at each step.
two     two programs ask at once, and one of them is killed.
chip    many sleeps in a row: slept, refused by the chip, and never started.
screen  a sleep on a schedule, with the sleep screen of wm/power.
busy    the glass while it sleeps: the sleep screen, light and dark, also with
        the CPU and the panel busy and with no memory left for images.

After each one the glass shows the start menu when it is tapped, a recording
goes on, /dev/msec agrees with the clock of this machine plus the time slept,
and the next sleep works.

Each case is a QEMU of its own.  The logs go to out/smoke/sleep-*.log.
"""

import concurrent.futures
import importlib.util
import os
import re
import shutil
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "clocktest", os.path.join(ROOT, "scripts/clocktest-qemu.py"))
ct = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ct)
pl = ct.pl

# the steps, Step* of os/esp32s3/fns.h
ASKED, DEVOFF, BOARD, TOUCHOFF, PANELOFF, QUIET, PROC = range(1, 8)
STEPS = {ASKED: "asked", DEVOFF: "microphone on", BOARD: "microphone off",
         TOUCHOFF: "touch off", PANELOFF: "panel held", QUIET: "all quiet"}
SLACK = 1000            # ms between the two clocks; 200 seen


class Sticky(ct.Sticky):
    def start(self, mic=True):
        self.boot()
        self.shot = os.path.join(os.path.dirname(self.sock), self.name + ".ppm")
        self.n = 0              # commands
        self.slept = 0          # ms the kernel was told it slept
        self.sleeps = 0
        self.late = 0           # ms, the worst difference seen
        self.run("load std")
        self.type("fn ask {secs=$1; {if {echo sleep $secs > /dev/power} {echo TOOK} {echo REFUSED}} > '#c/cons' >[2=1]}")
        self.mic = mic
        if mic:
            start = len(self.m.out)
            self.type("{pctl newpgrp; sleep 10000} < /dev/mic &")
            self.type("micpid=$apid")
            self.expect("no microphone", self.seen(rb"mic: on", 10, start))
        self.base = self.msec() - time.monotonic()*1000
        self.alive("before any sleep")

    def type(self, cmd):
        self.m.type(cmd)
        time.sleep(0.3)

    def run(self, cmd, secs=20):
        """type in the shell window; what it prints goes to the console"""
        self.n += 1
        start = len(self.m.out)
        self.m.type("{%s} > '#c/cons' >[2=1]; echo en''d%d > '#c/cons'" % (cmd, self.n))
        if not self.seen(rb"end%d\n" % self.n, secs, start):
            self.m.kill()
            sys.exit("`%s' did not end in %d s" % (cmd, secs))
        return self.m.out[start:]

    def msec(self):
        # a line of the kernel may come between the number and its newline
        return int(re.search(rb"(?m)^ *(\d+) *(?:\r?$|\[)", self.run("cat /dev/msec; echo")).group(1))

    def fault(self, cmd):
        self.expect("`%s' refused" % cmd, b"write error" not in self.run("echo '%s' > /dev/faultctl" % cmd))

    def power(self, name):
        return int(re.search(rb" %s=(\d+)" % name.encode(), self.run("cat /dev/power")).group(1))

    def micpolls(self):
        return int(re.search(rb" polls (\d+)", self.run("cat /dev/micctl")).group(1))

    def glass(self):
        """what the panel shows, once it has nothing left to do"""
        n = -1
        end = time.time() + 30
        while n != len(re.findall(rb"epd: r#\d+ gen", self.m.out)) and time.time() < end:
            n = len(re.findall(rb"epd: r#\d+ gen", self.m.out))
            time.sleep(3)
        return self.dump()

    def dump(self):
        """what the panel shows now"""
        if os.path.exists(self.shot):
            os.remove(self.shot)
        self.mon("screendump " + self.shot)
        end = time.time() + 10
        while time.time() < end:
            time.sleep(0.2)
            if os.path.exists(self.shot):
                with open(self.shot, "rb") as f:
                    b = f.read()
                if len(b) >= 800*480*3:
                    return b
        self.m.kill()
        sys.exit("no screendump")

    def alive(self, when):
        """the touch, the panel, the microphone and the clock"""
        if self.mic:
            a = self.micpolls()
            time.sleep(0.5)
            self.expect("%s: the microphone stopped" % when, self.micpolls() > a)
        late = self.msec() - time.monotonic()*1000 - self.base - self.slept
        self.late = max(self.late, abs(late))
        self.expect("%s: the clock is off by %d ms" % (when, late), abs(late) < SLACK)
        self.run("sleep 1")
        before = self.glass()
        self.tap(15, 224)
        self.expect("%s: a tap did not open the menu" % when, self.glass() != before)
        self.tap(15, 224)       # not on the shell: a tap there moves its cursor
        self.expect("%s: a tap did not close the menu" % when, self.glass() == before)

    def ask(self, what, secs=2, end=rb"(?m)^(TOOK|REFUSED)\n"):
        """one sleep, up to its end; what the kernel said"""
        start = len(self.m.out)
        self.m.type("ask %d" % secs)
        if not self.seen(end, 40, start):
            self.m.kill()
            sys.exit("%s: the sleep did not end" % what)
        return self.m.out[start:]

    def good(self, what, secs=100):
        """a sleep with nothing wrong"""
        self.fault("sleep woke 1")
        out = self.ask(what, secs)
        self.slept += secs*1000
        self.sleeps += 1
        self.expect("%s: no sleep after it" % what, b"\nTOOK\n" in out and b"sleep: woke by timer" in out)
        self.expect("%s: not counted" % what, self.power("sleeps") == self.sleeps)

    def end(self):
        if self.mic:
            start = len(self.m.out)
            self.type("echo killgrp > /prog/$micpid/ctl")
            self.expect("the microphone did not close", self.seen(rb"mic: off", 10, start))
        self.expect("deadlocks", b"deadlocks=0" in self.run("cat /dev/health"))


def error(c):
    """each step fails"""
    c.start()
    for step, name in STEPS.items():
        c.fault("sleep error 1 1 %d" % step)
        out = c.ask(name)
        c.expect("%s: not refused" % name, b"\nREFUSED\n" in out and b"on purpose at step %d" % step in out)
        c.alive("error, " + name)
        c.good("error, " + name)
    c.alive("after them all")
    # the microphone does not start at the first try
    c.fault("sleep error 1 1 %d" % PROC)
    c.good("microphone")
    c.alive("the microphone failed once")
    c.end()


def kill(c):
    """who asked is killed at each step"""
    c.start()
    for step, name in list(STEPS.items()) + [(PROC, "microphone back")]:
        c.fault("sleep hold 1 1 %d" % step)
        if step == PROC:
            c.fault("sleep woke 1")
        start = len(c.m.out)
        c.type("{pctl newpgrp; ask 100} &")
        c.type("p=$apid")
        c.expect("%s: not held" % name, c.seen(rb"held at step %d" % step, 20, start))
        c.type("echo killgrp > /prog/$p/ctl")
        if step == PROC:
            c.slept += 100*1000
            c.sleeps += 1
        time.sleep(3)
        out = c.m.out[start:]
        c.expect("%s: not killed" % name, b"goes on" not in out and b"\nTOOK\n" not in out)
        c.expect("%s: still there" % name, b"gone" in c.run("if {ftest -e /prog/$p} {echo there} {echo gone}"))
        c.alive("killed, " + name)
        c.good("killed, " + name)
    c.alive("after them all")
    c.end()


def two(c):
    """one waits while the other sleeps"""
    c.start()
    for first in 1, 0:
        name = "the %s of two killed" % ("first" if first else "second")
        c.fault("sleep hold 1 1 %d" % PANELOFF)
        c.fault("sleep woke 1")
        start = len(c.m.out)
        c.type("{pctl newpgrp; ask 100} &")
        c.type("p=$apid")
        c.expect("%s: not held" % name, c.seen(rb"held at step", 20, start))
        c.type("{pctl newpgrp; ask 100} &")
        if not first:
            c.type("p=$apid")
        c.type("echo killgrp > /prog/$p/ctl")
        c.expect("%s: the other did not sleep" % name, c.seen(rb"(?m)^TOOK\n", 30, start))
        c.slept += 100*1000
        c.sleeps += 1
        time.sleep(3)
        c.expect("%s: it slept too" % name, c.m.out[start:].count(b"sleep: woke") == 1)
        c.alive(name)
        c.good(name)
    c.end()


def chip(c):
    c.start()
    for i in range(8):
        c.good("woke %d" % i, 10 + i)
        c.fault("sleep reject 1")
        c.expect("reject %d" % i, b"sleep: rejected" in c.ask("reject"))
        c.expect("never started %d" % i, b"the chip did not sleep" in c.ask("nosleep"))
        if i % 4 == 0:
            c.alive("round %d" % i)
    c.expect("rejects", c.power("rejects") == 8)
    c.good("an hour", 3600)
    c.alive("after them all")
    c.end()


def screen(c):
    """the glass is as before the sleep screen"""
    c.start()
    for how in "sleep woke 1", "sleep error 1 1 %d" % QUIET, "sleep reject 1":
        c.fault("reset")
        c.fault(how)
        c.run("echo wakein 600 > /dev/power; echo sleepin 10 > /dev/power")
        before = c.glass()
        start = len(c.m.out)
        c.expect(how + ": no sleep screen", c.seen(rb"epd: the sleep screen is on the glass", 40, start))
        if "woke" in how:
            c.expect("no wake", c.seen(rb"sleep: woke by timer after (\d+)", 30, start))
            c.slept += 1000*int(re.search(rb"woke by timer after (\d+)", c.m.out[start:]).group(1))
            c.sleeps += 1
        else:
            c.expect(how + ": it did not fail", c.seen(rb"on purpose|sleep: rejected", 30, start))
        # the old screen comes back in a full, 3 s after the sleep or more
        woke = [m.end() for m in re.finditer(rb"woke by timer after|on purpose|sleep: rejected",
                                             c.m.out)][-1:] or [start]
        c.expect(how + ": nothing drawn after it", c.seen(rb"epd: r#\d+ gen", 20, woke[0]))
        c.expect(how + ": the sleep screen stayed", c.glass() == before)
        c.run("echo wakein off > /dev/power")
        c.alive(how)
    c.end()


def asleep(c, what, load=None):
    """a sleep on a schedule; the glass at its last step, all of it stopped.
    `load' is typed last: the shell may have no CPU after it"""
    c.fault("reset")
    c.fault("sleep hold 1 1 %d" % QUIET)
    c.fault("sleep woke 1")
    c.run("echo wakein 600 > /dev/power; echo sleepin 10 > /dev/power", 60)
    start = len(c.m.out)
    if load:
        c.type(load)
    c.expect(what + ": no sleep", c.seen(rb"held at step %d" % QUIET, 60, start))
    shot = c.dump()
    c.expect(what + ": the glass was seen too late", b"sleep: woke" not in c.m.out[start:])
    c.expect(what + ": no wake", c.seen(rb"sleep: woke by timer after (\d+)", 30, start))
    c.slept += 1000*int((re.findall(rb"woke by timer after (\d+)", c.m.out[start:]) or [b"0"])[0])
    c.sleeps += 1
    if load:
        c.expect(what + ": the load did not end", c.seen(rb"load ends", 90, start))
        # it may start only after the wake, when the shell had no CPU before
        c.expect(what + ": the wipe did not end", c.seen(rb"epd: wipe done", 40, start))
    c.run("echo wakein off > /dev/power", 60)
    return shot


# eight programs that take the CPU, and a panel that has 7 s of work when the
# sleep screen is drawn
LOAD = ("{for i in 1 2 3 4 5 6 7 8 {{while {! ftest -e /tmp/stop} {}}&}; sleep 6; "
        "echo wipe 2 > /dev/epdctl; sleep 25; echo > /tmp/stop; echo load ends > '#c/cons'}&")


def pixels(shot):
    """the 800x480 of a screendump, one byte each"""
    return shot[-800*480*3::3]


def picture():
    """the sleep screen, from the runs of sleeppic.c"""
    with open(os.path.join(ROOT, "inferno-os/os/reterminal-sticky/sleeppic.c")) as f:
        runs = [int(n) for n in f.read().split("{")[1].split("}")[0].split(",") if n.strip()]
    out, white = bytearray(), True
    for n in runs:
        out += (b"\1" if white else b"\0")*n
        if n != 255:
            white = not white
    return bytes(out)


def busy(c):
    """the sleep screen is on the glass in the sleep, whatever goes on"""
    c.start(mic=False)
    light = picture()
    dark = bytes(1 - v for v in light)
    c.expect("sleeppic.c is not 800x480", len(light) == 800*480)

    def sleep(what, want, load=None):
        shot = asleep(c, what, load)
        c.expect(what + ": not the sleep screen", bytes(v >> 7 for v in pixels(shot)) == want)
        c.alive(what)

    sleep("idle", light)
    sleep("busy", light, LOAD)
    for kb in 40, 0:
        start = len(c.m.out)
        c.type("{pctl newpgrp; imgfill %d > '#c/cons'} &" % kb)
        c.type("p=$apid")
        c.expect("%d KB: the memory was not taken" % kb, c.seen(rb"imgfill: \d+ KB taken", 30, start))
        shot = asleep(c, "%d KB" % kb)
        c.expect("%d KB for images: not the sleep screen" % kb,
                 bytes(v >> 7 for v in pixels(shot)) == light)
        c.type("echo killgrp > /prog/$p/ctl")
        c.alive("%d KB for images" % kb)
    c.run("echo 'sleepscreen=dark' >> /data/config")
    sleep("dark", dark)
    log = re.findall(rb"(?m)^(sleep|woke) ", c.run("cat /data/sleeplog"))
    c.expect("/data/sleeplog has %s" % log, log == [b"sleep", b"woke"]*5)
    c.end()


CASES = {"error": error, "kill": kill, "two": two, "chip": chip, "screen": screen, "busy": busy}


def run(name, tmp):
    img = os.path.join(tmp, name)
    log = os.path.join(pl.SMOKE, "sleep-%s.log" % name)
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(ct.STICKY, img)
    t0 = time.time()
    c = Sticky(name, img, log)
    try:
        CASES[name](c)
        c.m.kill()
    except SystemExit as e:
        c.bad.append(str(e))
    if re.search(rb"panic|deadlock:|[Bb]roken:", c.m.out):
        c.bad.append("panic, deadlock or Broken in the log")
    return name, c.bad, "%.0f s, the clock at most %d ms off" % (time.time() - t0, c.late)


def main():
    names = sys.argv[1:] or list(CASES)
    for n in names:
        if n not in CASES:
            sys.exit("sleeptest: no case %s; there are: %s" % (n, " ".join(CASES)))
    if not os.path.exists(ct.STICKY):
        sys.exit("sleeptest: no image %s (see the top of this file)" % ct.STICKY)
    os.makedirs(pl.SMOKE, exist_ok=True)
    fail = 0
    with tempfile.TemporaryDirectory() as tmp, \
         concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
        for name, bad, secs in ex.map(lambda n: run(n, tmp), names):
            print("sleeptest: %s %s (%s)%s" % ("FAIL" if bad else "ok  ", name, secs,
                  ": " + "; ".join(bad) if bad else ""), flush=True)
            fail += len(bad)
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
