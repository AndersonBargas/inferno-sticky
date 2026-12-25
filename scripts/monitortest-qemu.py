#!/usr/bin/env python3
"""The emergency monitor of the serial line (docs/monitor.md) in QEMU.

    python3 scripts/monitortest-qemu.py [out/faulttest/flash.bin [case...]]

Opens it in a healthy kernel and in one that /dev/healthtest hung on purpose,
and sends what must not open it.  Same image and QEMU as
scripts/healthtest-qemu.py, which this uses; the logs go to out/smoke/monitor-*.log.
"""

import concurrent.futures
import importlib.util
import os
import random
import re
import shutil
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "healthtest", os.path.join(ROOT, "scripts/healthtest-qemu.py"))
ht = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ht)

KEY = b"\x1fmonitor\r"
OPEN = rb"monitor: the system is stopped"
PC = rb"0x4[0-9a-f]{7}"


def send(c, b):
    c.m.p.stdin.write(b)
    c.m.p.stdin.flush()


def enter(c, key=KEY):
    time.sleep(1.2)
    start = len(c.m.out)
    send(c, key)
    c.m.wait(OPEN + rb".*\nmon> ", 10, start)


def ask(c, cmd):
    start = len(c.m.out)
    send(c, cmd.encode() + b"\r")
    c.m.wait(rb"\nmon> ", 20, start)
    return c.m.out[start:]


def leave(c):
    start = len(c.m.out)
    send(c, b"c\r")
    c.m.wait(rb"monitor: the system goes on\n", 5, start)


def closed(c, what, b):
    """b does not open the monitor"""
    start = len(c.m.out)
    send(c, b)
    time.sleep(1.5)
    if re.search(OPEN, c.m.out[start:]):
        c.bad.append("opened by " + what)
        leave(c)
    return c.m.out[start:]


def uptime(c):
    return int(re.search(rb"uptime=(\d+)ms", c.health()).group(1))


def commands(c):
    """every command, in a system that is well, which then goes on"""
    c.m.wait(rb"kerntest: all ok\n", 60)
    t0, u0 = time.time(), uptime(c)
    enter(c)
    c.expect("help", rb"\nreboot  restart now\n", ask(c, "?"))
    c.expect("health", rb"kernel \S+(?s:.*)\nup \d+ s, tick \d+, CPU at \d+ MHz\nstarted by: power on\n"
             rb"last progress: scheduler \d{1,3} ms ago", ask(c, "h"))
    p = ask(c, "p")
    c.expect("processes", rb"\n[* ] +\d+ uart +\w+ +\d+ +\d+ +\d{3,4}\n", p)
    if b"OVERFLOW" in p:
        c.bad.append("a false overflow")
    c.expect("no locks, or a wait with its holder",
             rb"no process waits for a lock\n|waits \d+ ms at " + PC, ask(c, "l"))
    c.expect("memory", rb"sram +\d+ of \d+ bytes used\npsram \d+ of \d+ (?s:.*)\nmain +\d+ +\d+ +\d+\n"
             rb"heap +\d+ +\d+ +\d+\nimage +\d+ +\d+ +\d+\n", ask(c, "m"))
    c.expect("registers", rb"pc " + PC + rb" ps 0x\w{8} sar(?s:.*) a0 0x|the console process itself",
             ask(c, "r"))
    pid = re.search(rb"(\d+) uart ", p).group(1).decode()
    c.expect("the stack of a process", rb"stack: " + PC + rb" " + PC + rb"|console process itself",
             ask(c, "s " + pid))
    c.expect("s with no such process", rb"s and the pid", ask(c, "s 99999"))
    c.expect("s with something else", rb"s and the pid", ask(c, "s x"))
    c.expect("backspace", rb"no process waits|waits \d+ ms", ask(c, "x\bl"))
    c.expect("a long line", rb"\nreboot  restart now\n", ask(c, "c" * 100))
    time.sleep(6)
    leave(c)
    c.quiet(1)
    # the time in the monitor is not lost
    d = (uptime(c) - u0)/1000 - (time.time() - t0)
    if abs(d) > 1.5:
        c.bad.append("the clock is %.1f s off" % d)


def often(c):
    """it opens every time, whoever takes the bytes out of the UART"""
    for i in range(25):
        enter(c, [KEY, b"\x1fmonitor\n", b"\x1fmonitor\r\n"][i % 3])
        leave(c)
    c.quiet(1)


def chance(c):
    """what must not open it, and must not reach the shell either"""
    c.m.wait(rb"kerntest: all ok\n", 60)
    time.sleep(1.2)
    send(c, b"\n")
    out = closed(c, "the keys with no silence before them", KEY)
    c.expect("it says why", rb"uart: the monitor opens after a second of silence\n", out)
    c.expect("a line with more in it", rb"uart: bad touch", closed(c, "a longer name", b"\x1fmonitors\r"))
    c.expect("a line with less in it", rb"uart: bad touch", closed(c, "a shorter name", b"\x1fmonito\r"))
    closed(c, "the keys with more behind them", KEY + b"echo no''w\n")
    closed(c, "the keys inside a paste", b"echo a\n" + KEY + b"echo b\n")
    closed(c, "the word alone", b"monitor\n")
    r = random.Random(1)
    for _ in range(20):
        # printable, so that the shell only complains
        send(c, bytes(r.choice(b"\x1fmonitor \r") for _ in range(100)))
        time.sleep(0.1)
    closed(c, "noise of the same letters", b"\r\n")
    c.quiet(1)


def raw(c):
    """while a program has the line for its bytes (9P over the cable)"""
    c.m.type("sleep 25 > /tmp/n < /dev/eia0 &")
    c.m.type("cat /dev/eia0 > /tmp/raw &")
    time.sleep(2)
    r = random.Random(2)
    for _ in range(20):
        # but Ctrl-A, which is a key of QEMU's own
        send(c, bytes(r.choice((0, *range(2, 256))) for _ in range(200)) + KEY + b"\x00")
        time.sleep(0.05)
    time.sleep(1)
    if re.search(OPEN, c.m.out):
        c.bad.append("opened by raw bytes")
    enter(c)
    c.expect("processes", rb" uart ", ask(c, "p"))
    leave(c)


def spin(c):
    """a process that never gives the CPU back, longer than the watchdog allows"""
    c.m.run("echo stall 8000 > /dev/healthtest")
    c.test("spin")
    time.sleep(3)
    enter(c)
    c.expect("who has the CPU", rb"\n\* +\d+ (dis|kdemoproc) +Running ", ask(c, "p"))
    c.expect("since when", rb"scheduler [345]\d\d\d ms ago", ask(c, "h"))
    a, b = ask(c, "r"), None
    c.expect("where", rb"proc \d+ \w+\npc 0x42\w{6} (?s:.*)stack: " + PC, a)
    start = len(c.m.out)
    time.sleep(12)
    if re.search(ht.BOOTED, c.m.out[start:]):
        c.bad.append("reset inside the monitor")
    leave(c)
    # the watchdog goes on from where it was
    c.m.wait(ht.BOOTED, 40, start)
    c.m.boot(start)
    log = c.crashlog()
    c.expect("the same pc in the record", rb"crash: scheduler stalled\n", log)
    pc = re.search(rb"\npc (0x\w+)", a).group(1)
    pc2 = re.search(rb"\npc: (0x\w+)", log).group(1)
    if abs(int(pc, 16) - int(pc2, 16)) > 16:
        c.bad.append("pc %s, and %s in the record" % (pc.decode(), pc2.decode()))


def cross(c):
    """processes that wait for each other"""
    c.test("cross")
    time.sleep(2)
    enter(c)
    out = ask(c, "l")
    for pat in (rb"\d+ cross1 +waits \d+ ms at " + PC + rb" for lock 0x3\w+, taken by \d+ at " + PC + rb": DEADLOCK\n",
                rb"\d+ cross2 +waits .*: DEADLOCK\n", rb"\d+ behind +waits .* at " + PC + rb"\n"):
        c.expect(pat.decode(), pat, out)
    leave(c)
    c.quiet(1)


def left(c):
    """a lock whose holder ended"""
    c.test("left")
    time.sleep(2)
    enter(c)
    c.expect("ENDED", rb"want1 +waits .*: ENDED\n", ask(c, "l"))
    leave(c)


def vm(c):
    """no Limbo program runs"""
    c.test("vm")
    time.sleep(6)
    enter(c)
    c.expect("the VM stands still", rb"scheduler \d{1,3} ms ago, Dis VM [5-9]\d\d\d ms ago", ask(c, "h"))
    leave(c)


def mask(c):
    """interrupts off: out of its reach, and the watchdog resets"""
    start = len(c.m.out)
    c.test("mask")
    time.sleep(1.2)
    send(c, KEY)
    c.m.wait(rb"reset 0x7 \(watchdog\), 1 crashes", 30, start)
    if re.search(OPEN, c.m.out[start:]):
        c.bad.append("opened with interrupts off")


def restart(c):
    """reboot, from a kernel that hangs; it is not a crash"""
    c.test("spin")
    time.sleep(1)
    enter(c)
    start = len(c.m.out)
    send(c, b"reboot\r")
    c.m.wait(rb"\(software\), 0 crashes in a row\n", 40, start)
    c.m.boot(start)
    c.quiet(1)


def alone(c):
    """nobody types any more: it closes by itself"""
    enter(c)
    start = len(c.m.out)
    c.m.wait(rb"monitor: nobody types\nmonitor: the system goes on\n", 90, start)
    c.quiet(1)


CASES = [alone, commands, often, chance, raw, spin, cross, left, vm, mask, restart]


def run(case, src, tmp):
    img = os.path.join(tmp, case.__name__)
    shutil.copyfile(src, img)
    c = None
    try:
        c = ht.Case(img, os.path.join(ht.pl.SMOKE, "monitor-%s.log" % case.__name__))
        case(c)
        c.m.kill()
    except SystemExit as e:
        return case.__name__, (c.bad if c else []) + [str(e)]
    os.remove(img)
    return case.__name__, c.bad


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/faulttest/flash.bin")
    cases = [c for c in CASES if len(sys.argv) < 3 or c.__name__ in sys.argv[2:]]
    os.makedirs(ht.pl.SMOKE, exist_ok=True)
    fail = 0
    with tempfile.TemporaryDirectory() as tmp, \
         concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
        for name, bad in ex.map(lambda c: run(c, src, tmp), cases):
            print("monitortest: %s %s%s" % ("FAIL" if bad else "ok  ", name,
                  ": " + "; ".join(bad) if bad else ""), flush=True)
            fail += len(bad)
    sys.exit(1 if fail else 0)


if __name__ == "__main__":
    main()
