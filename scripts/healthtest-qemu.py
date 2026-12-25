#!/usr/bin/env python3
"""The watchdog, the deadlocks, the crash record and the safe boot (docs/health.md) in QEMU.

    python3 scripts/healthtest-qemu.py [out/faulttest/flash.bin [case...]]

Needs the kernel with the failpoints (scripts/faulttest-qemu.sh build), whose
/dev/healthtest hangs and crashes it, and the QEMU of qemu/build.sh, where the
timer group's watchdog resets the chip (qemu/patches/0005).  Each case is a
QEMU of its own.  The logs go to out/smoke/health-*.log.
"""

import concurrent.futures
import importlib.util
import os
import re
import shutil
import struct
import sys
import tempfile
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "powerloss", os.path.join(ROOT, "scripts/powerloss-qemu.py"))
pl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pl)
pl.PROMPT = rb"sysinit: (/data/config applied|safe boot)"

OTADATA = 0xD000
BOOTED = rb"health: reset 0x\w+ \([a-z ]+\), \d+ crashes in a row"


class Case:
    def __init__(self, img, log):
        self.bad = []
        if os.path.exists(log):
            os.remove(log)
        self.m = pl.Machine(img, log, wdt=True)
        self.m.boot()

    def expect(self, what, pat, text):
        if not re.search(pat, text):
            self.bad.append(what)

    def test(self, cmd):
        self.m.type("echo %s > /dev/healthtest" % cmd)

    def crash(self, cmd, secs=40):
        """type cmd, which ends the boot; return what the next one says"""
        start = len(self.m.out)
        self.m.type(cmd)
        self.m.wait(BOOTED, secs, start)
        self.m.boot(start)
        return self.m.out[start:]

    def quiet(self, secs):
        """no reset for that long, and the shell answers afterwards"""
        start = len(self.m.out)
        time.sleep(secs)
        self.expect("it still runs", rb"alive\n", self.m.run("echo al''ive"))
        if re.search(BOOTED, self.m.out[start:]):
            self.bad.append("a reset")

    def health(self):
        return self.m.run("cat /dev/health")

    def crashlog(self):
        return self.m.run("cat /dev/crashlog")


def clean(c):
    h = c.health()
    c.expect("a normal boot", rb"boot=normal crashes=0 crash=none reset=0x1 cause='power on'", h)
    c.expect("the watchdog on", rb"watchdog=on tick=4000 stall=60000", h)
    c.expect("an empty /dev/crashlog", rb"/dev/crashlog; echo do''ne\ndone", c.crashlog())
    c.expect("the stacks", rb"(?m)^ +\d+ uart +8192 +\d+$", c.m.run("cat /dev/stackstat"))


def panic(c):
    out = c.crash("echo panic > /dev/sysctl")
    c.expect("the panic on the console", rb"panic: sysctl", out)
    c.expect("the crash said at boot", rb"ended in a crash: panic: sysctl pc 0x4", out)
    h = c.health()
    c.expect("crash=last", rb"boot=normal crashes=1 crash=last reset=0x3", h)
    c.expect("resetok=0 or no /dev/power", rb"resetok=0|does not exist",
             c.m.run("cat /dev/power"))
    log = c.crashlog()
    for pat in (rb"crash: panic\n", rb"when: the last boot", rb"kernel: inferno \w+\n",
                rb"message: sysctl\n", rb"proc: \d+ (?:dis|kdemoproc), stack free \d+", rb"stack: 0x4"):
        c.expect("crashlog " + pat.decode(), pat, log)
    # a restart on purpose is no crash, and keeps the record
    out = c.crash("echo reboot > /dev/sysctl")
    c.expect("reboot is clean", rb"\(software\), 0 crashes in a row\n", out)
    c.expect("crash=old", rb"crashes=0 crash=old", c.health())
    c.expect("the record is kept", rb"message: sysctl\n", c.crashlog())


def trap(c):
    c.crash("echo trap > /dev/healthtest")
    log = c.crashlog()
    for pat in (rb"crash: exception\n", rb"code: 0x0\n", rb"pc: 0x42", rb"regs: a0 0x4",
                rb"a1 0x3[cf]", rb"stack: 0x4"):
        c.expect("crashlog " + pat.decode(), pat, log)


def stack(c):
    """the guard of port/proc.c: the panic names the process, and is recorded"""
    c.crash("echo stack > /dev/healthtest")
    log = c.crashlog()
    for pat in (rb"crash: panic\n", rb"message: kernel stack overflow: \d+ \w+"):
        c.expect("crashlog " + pat.decode(), pat, log)


def deep(c):
    """recursion without end, and the stack main() and the scheduler use"""
    c.crash("echo deep > /dev/healthtest")
    c.expect("the overflow by recursion", rb"message: kernel stack overflow: \d+ \w+", c.crashlog())
    c.crash("echo bootstack > /dev/healthtest")
    c.expect("the boot stack", rb"message: boot stack overflow", c.crashlog())


def spin(c):
    c.m.run("echo stall 4000 > /dev/healthtest")
    c.crash("echo spin > /dev/healthtest")
    log = c.crashlog()
    for pat in (rb"crash: scheduler stalled\n", rb"proc: \d+ (dis|kdemoproc)", rb"pc: 0x42",
                rb"progress: scheduler 4\d\d\d ms ago"):
        c.expect("crashlog " + pat.decode(), pat, log)


def mask(c):
    out = c.crash("echo mask > /dev/healthtest")
    c.expect("reset by the watchdog", rb"reset 0x7 \(watchdog\), 1 crashes", out)
    log = c.crashlog()
    for pat in (rb"crash: watchdog reset\n", rb"message: watchdog\n", rb"code: 0x7\n",
                rb"proc: \d+ (dis|kdemoproc|scheduler)",
                rb"during: test: masked\n", rb"uptime: [1-9]\d+ ms"):
        c.expect("crashlog " + pat.decode(), pat, log)


def vm(c):
    c.m.run("echo stall 4000 > /dev/healthtest")
    c.crash("echo vm > /dev/healthtest")
    log = c.crashlog()
    for pat in (rb"crash: Dis VM stalled\n", rb"progress: scheduler \d{1,3} ms ago, VM 4\d\d\d ms ago"):
        c.expect("crashlog " + pat.decode(), pat, log)


def busy(c):
    """long work that advances: a held CPU, the VM computing, primes, sleep"""
    c.m.run("echo stall 4000 > /dev/healthtest")
    start = len(c.m.out)
    c.expect("the work ends", rb"busy done", c.m.run("echo busy 10000 > /dev/healthtest"))
    c.expect("the VM computes", rb"\n4.99995e\+09\n",
             c.m.run("awk 'BEGIN{for(i=0; i<100000; i++) x+=i; print x}' </dev/null", 90))
    c.expect("an RSA key", rb"\n +1 +11 +\d+\n", c.m.run("auth/rsagen -b 1024 | wc", 120))
    c.quiet(2)
    if re.search(BOOTED, c.m.out[start:]):
        c.bad.append("a reset")
    c.expect("the slowness is counted", rb"schedmax=\d+", c.health())


def gc(c):
    """the collector advances beside a program always in system calls"""
    start = len(c.m.out)
    c.m.type("load std; while {~ 1 1} {echo collect}")
    time.sleep(25)
    epochs = [int(n) for n in re.findall(rb"beat: .* gc=\d+/\d+/(\d+)", c.m.out[start:])]
    # an epoch takes about 1 s; without the slices by the clock it was 6 s
    if len(epochs) < 3 or epochs[-1] - epochs[0] < 2 * (len(epochs) - 1):
        c.bad.append("the collector advances: epochs %s" % epochs)


def deadlock(c, cmd, pats, waits, n=1):
    """a wait that cannot end: said once, on the console, and nothing resets"""
    start = len(c.m.out)
    c.test(cmd)
    c.m.wait(rb"deadlock: [a\d].*\n(?:.*deadlock: \d+ \w+ waits .*\n){%d}" % waits, 25, start)
    c.quiet(4)
    out = c.m.out[start:]
    for pat in pats:
        c.expect("%s: %s" % (cmd, pat.decode()), pat, out)
    if len(re.findall(rb"deadlock: \d+ \w+ waits ", out)) != waits:
        c.bad.append("%s: not %d waits said" % (cmd, waits))
    c.expect("deadlocks=%d" % n, rb"deadlocks=%d\n" % n, c.health())


PC = rb"0x4[0-9a-f]{7}"
SEEN = rb"at [1-9]\d+ ms: "


def kept(c, pats, n=1, waits=1):
    """the reports are in /dev/crashlog, before a restart and after it"""
    said = re.findall(rb"(?m)^\[.*\] deadlock: (\d+ \w+ waits at .*)$", c.m.out)
    for when, state in (rb"this boot", rb"this"), (rb"the last boot", rb"last"), \
                       (rb"an earlier boot", rb"old"):
        if state != b"this":
            out = c.crash("echo reboot > /dev/sysctl")
            c.expect("%s: a clean restart" % when.decode(), rb"\(software\), 0 crashes in a row\n", out)
            if (b"health: deadlocks in the last boot: %d (/dev/crashlog)" % n in out) != (state == b"last"):
                c.bad.append("%s: what the boot says" % when.decode())
        log = c.crashlog()
        for pat in (rb"deadlocks: %d\nwhen: %s\nkernel: inferno \w+\n" % (n, when), *pats):
            c.expect("crashlog, %s: %s" % (when.decode(), pat.decode()), pat, log)
        if b"crash:" in log:
            c.bad.append("%s: a crash that was not" % when.decode())
        # the same lines as on the console
        if re.findall(rb"(?m)^(\d+ \w+ waits at .*)$", log) != said[:12] or len(said) != waits:
            c.bad.append("crashlog, %s: not the waits of the console" % when.decode())
        c.expect("deadlog=" + state.decode(), rb"deadlog=%s deadlocks=%d\n"
                 % (state, n if state == b"this" else 0), c.health())


def cross(c):
    deadlock(c, "cross", [rb"2 processes wait for each other\n",
             rb"\d+ cross1 waits at " + PC + rb" for lock 0x3\w+, taken by \d+ at " + PC,
             rb"\d+ cross2 waits at "], 2)
    s = c.m.run("cat /dev/lockstat")
    c.expect("lockstat: both", rb"(?s)cross1 .* deadlock\n.*cross2 .* deadlock\n", s)
    c.expect("lockstat: the one behind", rb"behind .* waits\n", s)
    c.expect("qlocked=3", rb"qlocked=3 ", c.health())
    # another one, in the same boot, goes to the same record
    deadlock(c, "reader", [rb"\d+ reader waits at "], 2, 2)
    kept(c, [SEEN + rb"2 processes wait for each other\n\d+ cross\d waits (?s:.*)"
             + SEEN + rb"2 processes wait for each other\n\d+ (reader|writer) waits "], 2, 4)
    # and one of a later boot takes the place of the record
    deadlock(c, "self", [rb"\d+ self waits at "], 1)
    log = c.crashlog()
    c.expect("a new record", rb"deadlocks: 1\nwhen: this boot\n", log)
    if b"cross" in log:
        c.bad.append("the old record is mixed with the new one")


def ring(c):
    """more waits than the record has room for"""
    deadlock(c, "ring 14", [rb"14 processes wait for each other\n"], 14)
    kept(c, [SEEN + rb"14 processes wait for each other\n(?:\d+ ring waits .*\n){12}2 more waits not kept\n"],
         1, 14)


def itself(c):
    deadlock(c, "self", [rb"a process waits for itself\n", rb"\d+ self waits at "], 1)
    kept(c, [SEEN + rb"a process waits for itself\n"])


def left(c):
    deadlock(c, "left", [rb"a lock was left by a process that ended\n", rb"\d+ want\d waits at "], 1)
    c.expect("lockstat", rb"want1 .* ended\n", c.m.run("cat /dev/lockstat"))
    kept(c, [SEEN + rb"a lock was left by a process that ended\n"])


def reader(c):
    deadlock(c, "reader", [rb"2 processes wait for each other\n", rb"\d+ reader waits at ",
             rb"\d+ writer waits at "], 2)


def vmlock(c):
    """a circle through the VM: said first, and then the watchdog resets"""
    c.m.run("echo stall 20000 > /dev/healthtest")
    start = len(c.m.out)
    c.crash("echo vmlock > /dev/healthtest")
    c.expect("the circle", rb"2 processes wait for each other\n(?s:.*)wantsvm waits at "
             + PC + rb" for the Dis VM, taken by \d+ at " + PC + rb"(?s:.*)Dis VM stalled",
             c.m.out[start:])
    log = c.crashlog()
    c.expect("the record", rb"crash: Dis VM stalled\n", log)
    c.expect("and the circle", rb"deadlocks: 1\nwhen: the last boot\n(?s:.*)wantsvm waits at "
             + PC + rb" for the Dis VM, taken by \d+ at " + PC, log)


def slow(c):
    """locks held for longer than the detector waits, but not for ever"""
    start = len(c.m.out)
    c.test("slow 25000")
    c.m.wait(rb"slow done", 60, start)
    c.quiet(12)
    if b"deadlock:" in c.m.out[start:]:
        c.bad.append("a false alarm")
    c.expect("deadlocks=0", rb"qlocked=0 .* deadlocks=0\n", c.health())


def halt(c):
    start = len(c.m.out)
    c.m.type("echo halt > /dev/sysctl")
    c.m.wait(rb"halted\n", 10, start)
    time.sleep(12)
    if re.search(BOOTED, c.m.out[start:]):
        c.bad.append("halt did not stay halted")


def loop(c):
    for n in 1, 2:
        c.expect("crash %d: normal" % n, rb"%d crashes in a row\n" % n,
                 c.crash("echo panic > /dev/sysctl"))
    c.expect("crash 3: safe", rb"3 crashes in a row: safe boot\n(?s:.*)sysinit: safe boot",
             c.crash("echo panic > /dev/sysctl"))
    c.expect("boot=safe", rb"boot=safe crashes=3", c.health())
    c.expect("no JIT", rb"\n0", c.m.run("cat /dev/jit; echo"))
    for n in 4, 5:
        c.crash("echo panic > /dev/sysctl")
    start = len(c.m.out)
    c.m.type("echo panic > /dev/sysctl")
    c.m.wait(rb"6 crashes in a row: safe boot(?s:.*)waiting 600 s", 40, start)


def recover(c):
    for n in 1, 2, 3:
        c.crash("echo panic > /dev/sysctl")
    c.expect("boot=safe", rb"boot=safe", c.health())
    c.crash("echo reboot > /dev/sysctl")
    c.expect("normal again", rb"boot=normal crashes=0 crash=old", c.health())


def ota(c):
    """a crash of an update on trial goes back at once, with the record"""
    c.expect("slot 1 on trial", rb"running slot 1 .*on trial", c.m.out)
    out = c.crash("echo panic > /dev/sysctl")
    c.expect("back to slot 0", rb"running slot 0 ", out)
    c.expect("the record", rb"message: sysctl\n", c.crashlog())


CASES = [clean, panic, trap, stack, deep, spin, mask, vm, busy, gc, cross, ring, itself, left, reader,
         vmlock, slow, halt, loop, recover, ota]

LOCKED = [cross, ring, itself, left, reader, vmlock]


def slot1(img, src):
    """the same system in slot 1, committed: otadata entry 0, seq 2, NEW"""
    with open(img, "r+b") as f:
        for off, part in (pl.OTA1, "kernel.bin"), (pl.ROOTFS1, "rootfs.img"):
            f.seek(off)
            with open(os.path.join(os.path.dirname(src), part), "rb") as g:
                f.write(g.read())
        for i, (seq, state) in enumerate(((2, 0), (1, 2))):	# NEW, VALID
            s = struct.pack("<I", seq)
            f.seek(OTADATA + i*0x1000)
            f.write(s + b"\xff"*20 + struct.pack("<II", state, zlib.crc32(s, 0xFFFFFFFF)))


def run(case, src, tmp):
    img = os.path.join(tmp, case.__name__)
    shutil.copyfile(src, img)
    if case is ota:
        slot1(img, src)
    c = None
    try:
        c = Case(img, os.path.join(pl.SMOKE, "health-%s.log" % case.__name__))
        case(c)
        if case not in LOCKED and b"deadlock:" in c.m.out:
            c.bad.append("a false alarm of deadlock")
    except SystemExit as e:
        return case.__name__, (c.bad if c else []) + [str(e)]
    c.m.kill()
    os.remove(img)
    return case.__name__, c.bad


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/faulttest/flash.bin")
    cases = [c for c in CASES if len(sys.argv) < 3 or c.__name__ in sys.argv[2:]]
    os.makedirs(pl.SMOKE, exist_ok=True)
    fail = 0
    with tempfile.TemporaryDirectory() as tmp, \
         concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
        for name, bad in ex.map(lambda c: run(c, src, tmp), cases):
            print("healthtest: %s %s%s" % ("FAIL" if bad else "ok  ", name,
                  ": " + "; ".join(bad) if bad else ""), flush=True)
            fail += len(bad)
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
