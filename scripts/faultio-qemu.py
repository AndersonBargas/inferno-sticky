#!/usr/bin/env python3
"""I2C, flash and e-ink panel that fail inside the kernel, in QEMU (/dev/faultctl).

    python3 scripts/faultio-qemu.py [case...]

Needs two kernels built with FAULTTEST=1 (never a release) and the QEMU of
qemu/build.sh:

    ./scripts/faulttest-qemu.sh build                       # out/faulttest
    BOARD=reterminal-sticky EPDPARTIAL=1 OUT=$PWD/out/clocktest \\
        ./scripts/faulttest-qemu.sh build                   # out/clocktest

The commands of /dev/faultctl are in os/esp32s3/devfault.c.

ctl       the device itself: what it refuses, the Nth operation, the seed.
write     files written to /data while one flash command fails, each command
          of a record in turn.  A write that says it worked has the new
          contents, one that says it failed left the old ones, now and after
          a reboot.
dead-*    from one moment on every program or erase fails, while a file is
          written or /data is compacted.  Nothing changes, and after a reboot
          with a flash that works again every file is there.
compact-* one failure in a compaction, at different places.
ota-*     an update with failures in the image or in the commit: it is never
          accepted, the old system boots, and a clean try works.
touch-*   the Sticky in wm: the touch screen does not answer for a while.  It
          comes back by itself, and a tap opens the menu.
epd-*     the Sticky in wm: a waveform that does not start, BUSY that never
          falls and an SPI2 that hangs, in a partial.  A full shows the image
          again, and the panel is not given up.

Each case is a QEMU of its own.  The logs go to out/smoke/faultio-*.log.
"""

import concurrent.futures
import importlib.util
import itertools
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

CTL = "/dev/faultctl"
SRC = ["/dis/ls.dis", "/dis/cat.dis", "/dis/sum.dis"]   # contents to write
GT911 = 0x5D


class Devkitc:
    def __init__(self, img, log):
        self.img, self.log, self.bad = img, log, []
        self.start()
        self.sum = dict(zip(SRC, self.sums(SRC)))
        self.want = {}

    def start(self):
        self.m = pl.Machine(self.img, self.log)
        self.m.boot()
        # the tests this image runs by itself print and take the memory
        self.m.wait(rb"kerntest: (all ok|FAIL)", 60)

    def reboot(self):
        """the power goes; the flash works again"""
        self.m.kill()
        self.start()

    def expect(self, what, ok):
        if not ok:
            self.bad.append(what)

    def run(self, cmd, secs=60):
        """what cmd prints, without the lines of the kernel; a redirection
        that fails ends its line, so the mark that says it is over goes in
        the next one"""
        start = len(self.m.out)
        self.m.type(cmd)
        self.m.type("echo do''ne")
        self.m.wait(rb"(?m)^(?:; )*done\n(?:\[.*\n)*; ", secs, start)
        self.last = self.m.out[start:]          # with the kernel's
        return re.sub(rb"(?m)^\[ *\d+\.\d+\] .*\n", b"", self.last)

    def fault(self, cmd):
        """a command of /dev/faultctl; True if it was taken"""
        out = self.run("echo '%s' > %s" % (cmd, CTL))
        return b"write error" not in out and b"bad" not in out

    def stat(self):
        """what /dev/faultctl says: counters of the reset, then of each failure"""
        out = self.run("cat " + CTL).decode()
        ops = dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", re.search(r"ops (.*)", out).group(1)))
        for name, rest in re.findall(r"(?m)^(?:i2c|flash) (\w+) (.*)$", out):
            ops[name] = dict(re.findall(r"(\w+)=(\S+)", rest))
        return ops

    def sums(self, files):
        out = self.run("sum " + " ".join(files))
        got = dict((f.decode(), s) for s, f in re.findall(rb"(?m)^([0-9a-f]+ +\d+) (\S+)$", out))
        return [got.get(f) for f in files]

    def write(self, src, dst):
        """copy; the file is the new one if no error was seen, or as it was"""
        out = self.run("cat %s > %s" % (src, dst))
        ok = not re.search(rb"error|cannot|can't", out)
        if ok:
            self.want[dst] = self.sum[src]
        return ok

    def check(self, when):
        files = sorted(self.want)
        for f, got in zip(files, self.sums(files)):
            self.expect("%s: %s is not what it should be" % (when, f), got == self.want[f])


def ctl(c):
    c.expect("the mode", b"--rw-------" in c.run("ls -l " + CTL))
    for cmd in ("bogus", "flash nack 1", "i2c writefail 1", "i2c nack", "i2c nack x", "i2c nack 1x",
                "i2c nack -1", "flash readbit 0%", "flash readbit 101%", "flash readbit 1 1 1",
                "i2c nack 1 1 1 1", "seed", "reset now", "flash writefail " + "1"*64):
        c.expect("took `%s'" % cmd, not c.fault(cmd))
    for cmd in ("reset", "seed 7", "i2c nack 5", "i2c timeout 2 3 0x5d", "flash writefail 2",
                "flash readbit 30%", "flash readbit 30% 4", "i2c nack 0"):
        c.expect("refused `%s'" % cmd, c.fault(cmd))
    st = c.stat()
    c.expect("0 did not turn it off", "nack" not in st)
    c.expect("the address", st.get("timeout", {}).get("addr") == "0x5d")

    # the image of the other slot is a flash region that is only read
    def draw(seed, arm):
        c.fault("reset")
        c.fault("seed %d" % seed)
        c.fault(arm)
        c.run("read 6000 < /dev/otakernel > /dev/null")
        return c.stat()["readbit"]
    a, b, d = draw(1, "flash readbit 10%"), draw(1, "flash readbit 10%"), draw(2, "flash readbit 10%")
    c.expect("the same seed, other failures", a == b)
    c.expect("another seed, the same failures", a.get("first") != d.get("first"))
    c.expect("the chance: %s" % a, int(a["seen"]) >= 100 and 0 < int(a["failed"]) < int(a["seen"])/3)
    e = draw(1, "flash readbit 7 3")
    c.expect("the Nth and the count", e.get("failed") == "3" and e.get("first") == "7,8,9")
    c.fault("reset")
    st = c.stat()
    c.expect("reset", not any(st.values()))


def write(c):
    for i, f in enumerate(("/data/keep", "/data/f")):
        c.write(SRC[i], f)
    # how many programs a rewrite takes
    c.fault("reset")
    c.write(SRC[0], "/data/f")
    nprog = c.stat()["write"]
    c.expect("programs in a write: %d" % nprog, nprog > 60)
    n = hits = 0
    for kind in "writefail", "writelost", "writebit":
        # the truncate, the first and the middle of a record, the last ones
        for at in 1, 2, 3, 4, nprog//2, nprog-1, nprog:
            n += 1
            c.fault("reset")
            c.fault("flash %s %d" % (kind, at))
            src = SRC[n % 2]
            ok = c.write(src, "/data/f")
            got = c.stat()[kind]
            # another source is shorter: the last ones may not come
            hits += got["failed"] == "1"
            c.expect("%s %d: one failure stopped the write" % (kind, at), ok)
            c.check("%s %d" % (kind, at))
    c.expect("only %d of %d failures happened" % (hits, n), hits >= n - 6)
    c.expect("the driver did not see them", c.m.out.count(b"datafs: bad write") >= hits)
    # bits that come back wrong in 2 reads of 100
    c.fault("reset")
    c.fault("flash readbit 2%")
    for i in range(4):
        c.write(SRC[i % 2], "/data/r%d" % (i % 3))
        c.write(SRC[(i+1) % 2], "/data/f")
    c.expect("no wrong reads", int(c.stat()["readbit"]["failed"]) > 0)
    c.check("readbit 2%")
    c.reboot()
    c.check("after the reboot")
    c.expect("a write after the reboot", c.write(SRC[2], "/data/f"))
    c.check("written after the reboot")


def fill(c):
    """a log of many sectors, most of them old"""
    for i in range(12):
        c.write(SRC[i % 3], "/data/f%d" % (i % 4))
    c.fault("reset")


def dead(kind, at, compact, how=None):
    def f(c):
        fill(c)
        c.fault("flash %s %d 0" % (kind, at))
        if compact:
            c.run("echo compact > /data/ctl", 100)
            c.expect("the compaction did not stop as expected", how in c.last)
        else:
            c.expect("the write worked", not c.write(SRC[0], "/data/f0"))
            c.expect("a second write worked", not c.write(SRC[0], "/data/f1"))
        c.expect("no failure", int(c.stat()[kind]["failed"]) > 0)
        c.check("with the flash dead")
        c.reboot()
        c.check("after the reboot")
        c.expect("a write after the reboot", c.write(SRC[1], "/data/f0"))
        c.run("echo compact > /data/ctl", 100)
        c.expect("no compaction after the reboot", re.search(rb"compact: (ok|nothing)", c.last))
        c.check("compacted")
        c.reboot()
        c.check("after the second reboot")
    f.__doc__ = "every %s from %d on" % (kind, at)
    return f


def compact(c, faults):
    done = 0
    for kind, at in faults:
        fill(c)
        c.fault("flash %s %d" % (kind, at))
        c.run("echo compact > /data/ctl", 100)
        out = c.last
        what = "%s %d" % (kind, at)
        c.expect(what + ": it did not happen", c.stat()[kind]["failed"] == "1")
        done += b"compact: ok" in out
        c.check(what)
        if b"the next boot goes on" in out:
            c.reboot()
            c.check(what + ", rebooted")
    c.expect("no compaction got over a failure", done > 0)
    c.reboot()
    c.check("after the reboot")


def commit(c, what, accepted):
    c.run(pl.COMMIT, 120)
    c.expect("%s: commit %s" % (what, "refused" if accepted else "accepted"),
             (b"the next boot goes to slot 1" in c.last) == accepted)


def slot1(img):
    """the same system in the other slot"""
    with open(img, "r+b") as f:
        for off, part in (pl.OTA1, "kernel.bin"), (pl.ROOTFS1, "rootfs.img"):
            f.seek(off)
            with open(os.path.join(os.path.dirname(ct.DEVKITC), part), "rb") as g:
                f.write(g.read())


def otaimage(c, faults):
    """the image is written with a failure in it (over itself, as in
    powerloss-qemu.py, which leaves a hole)"""
    c.write(SRC[0], "/data/keep")
    for kind, at, seen in faults:
        c.m.kill()
        slot1(c.img)
        c.start()
        c.fault("flash %s %d" % (kind, at))
        out = c.run(pl.KERN, 120)
        what = "%s in the image" % kind
        c.expect(what + ": it did not happen", c.stat()[kind]["failed"] == "1")
        c.expect(what + (": no error" if seen else ": an error"), (b"error" in out) == seen)
        c.fault("reset")
        commit(c, what, False)
    c.reboot()
    c.expect("not in slot 0", b"ota: running slot 0" in c.m.out)
    c.check("after the reboot")


def otacommit(c):
    """the image is right; what fails is the record of the next slot"""
    c.write(SRC[0], "/data/keep")
    c.m.kill()
    slot1(c.img)
    c.start()
    c.fault("reset")
    c.run("echo check > /dev/otactl", 120)
    reads = c.stat()["read"]            # those of the check, which commit does first
    for kind, at in ("writefail", 1), ("writelost", 1), ("writebit", 1), ("erasefail", 1), ("readfail", reads + 1):
        c.fault("reset")
        c.fault("flash %s %d 0" % (kind, at))
        commit(c, kind, False)
        c.expect(kind + ": it did not happen", int(c.stat()[kind]["failed"]) > 0)
    c.reboot()
    c.expect("not in slot 0", b"ota: running slot 0" in c.m.out)
    c.check("after the reboot")
    commit(c, "a clean try", True)
    c.reboot()
    c.expect("not in slot 1", b"ota: running slot 1" in c.m.out)
    c.check("in slot 1")


class Sticky(ct.Sticky):
    def fault(self, cmd):
        """typed in the shell window; the answer goes to the console"""
        self.m.type("echo '%s' > %s" % (cmd, CTL))
        time.sleep(1)

    def glass(self):
        """the pixels on the panel"""
        ppm = self.sock + ".ppm"
        if os.path.exists(ppm):
            os.remove(ppm)
        self.mon("screendump " + ppm)
        time.sleep(2)
        with open(ppm, "rb") as f:
            return f.read()

    def stat(self, kind):
        start = len(self.m.out)
        self.m.type("cat %s > '#c/cons'" % CTL)
        self.expect("no answer of " + CTL, self.seen(rb"ops i2c=.*\n(?:(?:i2c|epd) .*\n)+", 10, start))
        m = re.search(rb"(?:i2c|epd) %s .* failed=(\d+)" % kind.encode(), self.m.out[start:])
        return int(m.group(1)) if m else 0


def noise(c):
    """a few failures: the touch goes on without a reset of the chip"""
    c.boot()
    for cmd in "i2c nack 1 10", "i2c timeout 1 2", "i2c nack 10%% 0 0x%x" % GT911:
        kind = cmd.split()[1]
        start = len(c.m.out)
        c.fault(cmd)
        time.sleep(3)
        c.expect("no failure with `%s'" % cmd, c.stat(kind) > 0)
        c.menu()
        c.expect("the touch was turned off by `%s'" % cmd, b"touchok=0" not in c.m.out[start:])
        c.fault("reset")
    c.menu()


def off(cmd, why, secs):
    """the touch is given up, and comes back without being asked"""
    def f(c):
        c.boot()
        c.menu()
        start = len(c.m.out)
        c.fault(cmd)
        c.expect("the touch was not turned off", c.seen(why, 20, start))
        if secs:
            c.expect("it came back with the chip gone",
                     c.seen(rb"touch: rearm failed", secs, start) and
                     b"touch: rearme ok" not in c.m.out[start:])
        c.fault("reset")
        c.expect("the touch did not come back", c.seen(rb"touch: rearme ok", 60, start))
        c.menu()
    f.__doc__ = why
    return f


# a while later, a clean of a screen nobody drew on: the same frame, whole
CLEAN = "{sleep 45; echo fadetest 0 > /dev/epdctl}&"


def panel(*cmds):
    """each failure once, in what the shell draws after the command; from the
    second on the driver is in bit-bang, which takes seconds an image.  The
    glass after the recovery is the one after a clean, pixel by pixel"""
    def f(c):
        c.boot()
        c.expect("no partials in this image (EPDPARTIAL=1)", b"part=1" in c.m.out)
        for cmd in cmds:
            c.m.type(CLEAN)
            time.sleep(6)
            start = len(c.m.out)
            c.fault(cmd)
            c.expect("`%s': no failure" % cmd, c.seen(rb"epd: refresh#\d+ failed", 40, start))
            c.expect("`%s': no full after it" % cmd,
                     c.seen(rb"epd: r#\d+ gen=.* part=0 .* why=recover", 60, start))
            time.sleep(4)
            mid, glass = len(c.m.out), c.glass()
            c.expect("`%s': no clean to compare with" % cmd,
                     c.seen(rb"epd: r#\d+ gen=.* part=0 nchg=0 .* why=clean", 90, mid))
            c.expect("`%s': drawn on before the clean" % cmd, b" part=1 " not in c.m.out[mid:])
            c.expect("`%s': the recovery left the screen wrong" % cmd, glass == c.glass())
            c.expect("`%s': not counted" % cmd, c.stat(cmd.split()[1]) > 0)
            c.fault("reset")
            time.sleep(8)
        c.draws("typing", lambda: c.m.type("echo clock"), 30)
        c.expect("the panel was given up", b"epd: panel off" not in c.m.out)
    return f


STAYS = b"compact: flash write failed; the log stays as it was"
GOESON = b"compact: flash failed; the next boot goes on"

# name: (class, image, what)
CASES = {
    "ctl": (Devkitc, ct.DEVKITC, ctl),
    "write": (Devkitc, ct.DEVKITC, write),
    "dead-write": (Devkitc, ct.DEVKITC, dead("writelost", 1, False)),
    "dead-group": (Devkitc, ct.DEVKITC, dead("writebit", 30, False)),
    "dead-copy": (Devkitc, ct.DEVKITC, dead("writelost", 40, True, STAYS)),
    "dead-move": (Devkitc, ct.DEVKITC, dead("writelost", 170, True, GOESON)),
    "dead-erase": (Devkitc, ct.DEVKITC, dead("eraselost", 1, True, GOESON)),
    "dead-erase-late": (Devkitc, ct.DEVKITC, dead("erasefail", 4, True, GOESON)),
    "compact-write": (Devkitc, ct.DEVKITC, lambda c: compact(c, (
        ("writefail", 1), ("writelost", 5), ("writebit", 40), ("writelost", 170)))),
    "compact-erase": (Devkitc, ct.DEVKITC, lambda c: compact(c, (
        ("erasefail", 1), ("eraselost", 1), ("eraselost", 6)))),
    "compact-read": (Devkitc, ct.DEVKITC, lambda c: compact(c, (
        ("readfail", 50), ("readbit", 50)))),
    "ota-error": (Devkitc, ct.DEVKITC, lambda c: otaimage(c, (
        ("writefail", 1000, True), ("erasefail", 4, True)))),
    "ota-silent": (Devkitc, ct.DEVKITC, lambda c: otaimage(c, (
        ("writelost", 1000, False), ("writebit", 1000, False)))),
    "ota-commit": (Devkitc, ct.DEVKITC, otacommit),
    "epd-norise": (Sticky, ct.STICKY, panel("epd norise 1", "epd norise 3")),
    "epd-timeout": (Sticky, ct.STICKY, panel("epd timeout 4", "epd timeout 1 2")),
    "epd-spi": (Sticky, ct.STICKY, panel("epd spifail 900")),
    "touch-noise": (Sticky, ct.STICKY, noise),
    "touch-nack": (Sticky, ct.STICKY, off("i2c nack 1 0 0x%x" % GT911, rb"stopped answering; touchok=0", 40)),
    "touch-timeout": (Sticky, ct.STICKY, off("i2c timeout 1 3", rb"3 timeouts in a row; touchok=0", 0)),
}


def run(name, tmp):
    cls, src, what = CASES[name]
    img = os.path.join(tmp, name)
    log = os.path.join(pl.SMOKE, "faultio-%s.log" % name)
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(src, img)
    t0 = time.time()
    c = cls(name, img, log) if cls is Sticky else cls(img, log)
    try:
        what(c)
        c.m.kill()
    except SystemExit as e:
        c.bad.append(str(e))
    with open(log, "rb") as f:
        if re.search(rb"panic|[Bb]roken:", f.read()):
            c.bad.append("panic or Broken in the log")
    os.remove(img)
    return name, c.bad, time.time() - t0


def main():
    names = sys.argv[1:] or list(CASES)
    for n in names:
        if n not in CASES:
            sys.exit("faultio: no case %s; there are: %s" % (n, " ".join(CASES)))
        if not os.path.exists(CASES[n][1]):
            sys.exit("faultio: no image %s (see the top of this file)" % CASES[n][1])
    os.makedirs(pl.SMOKE, exist_ok=True)
    fail = 0
    with tempfile.TemporaryDirectory() as tmp, \
         concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
        # The panel's cases go one at a time, after the others: a bit-banged
        # image is 2 s of emulation alone, and with other machines beside it
        # it can pass the 6 s after which the driver's watchdog gives it up.
        alone = [n for n in names if n.startswith("epd-")]
        beside = [n for n in names if n not in alone]
        for name, bad, secs in itertools.chain(ex.map(lambda n: run(n, tmp), beside),
                                               map(lambda n: run(n, tmp), alone)):
            print("faultio: %s %s (%.0f s)%s" % ("FAIL" if bad else "ok  ", name, secs,
                  ": " + "; ".join(bad) if bad else ""), flush=True)
            fail += len(bad)
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
