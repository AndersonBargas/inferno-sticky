#!/usr/bin/env python3
"""Keys typed on the console while no program reads them (docs/stability.md), in QEMU.

    python3 scripts/keytest-qemu.py [out/faulttest/flash.bin [case...]]

The process that takes the keys from the UART also feeds the watchdog.  It
once waited for room in the keyboard queue, so 25 keys nobody read reset the
chip after 60 s.  Same image, QEMU and logs as scripts/healthtest-qemu.py,
which this uses.
"""

import importlib.util
import os
import re
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "healthtest", os.path.join(ROOT, "scripts/healthtest-qemu.py"))
ht = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ht)

DROPPED = rb"nobody reads the keyboard: keys dropped"


def typed(c, text, secs):
    """type text while `sleep secs' runs; return what is printed until its end"""
    # the tests of the boot print in the middle of the echo
    c.m.wait(rb"kerntest: all ok\n", 60)
    start = len(c.m.out)
    c.m.type("sleep %d; echo aw''ake" % secs)
    time.sleep(1)
    # as a fast typist would, and not a burst larger than the ring of uart.c
    for i in range(0, len(text), 100):
        c.m.p.stdin.write(text[i:i+100].encode())
        c.m.p.stdin.flush()
        time.sleep(0.05)
    c.m.wait(rb"(?m)^.*awake\n", secs + 30, start)
    return c.m.out[start:]


def forget(c):
    """drop the line of x: ^U, once the shell reads again and the queue has room"""
    c.m.wait(rb"awake\n(?:\[.*\n)*; ", 20)
    time.sleep(2)
    c.m.type("\x15")


def drops(c):
    m = re.search(rb" keys=(\d+)/(\d+)\n", c.m.run("cat /dev/eia0status"))
    if m is None:
        c.bad.append("no keys= in /dev/eia0status")
        return -1
    return int(m.group(2))


def ahead(c):
    """200 keys wait for the shell, none is lost, and the watchdog is fed"""
    c.m.run("echo stall 4000 > /dev/healthtest")
    word = "".join("%03d." % i for i in range(47))
    start = len(c.m.out)
    out = typed(c, "echo got''%s\n" % word, 12)
    c.m.wait(rb"(?m)^(?:; )?got" + re.escape(word.encode()) + rb"\n", 10, start)
    c.expect("the echo as it is typed", rb"echo got''" + re.escape(word.encode()), out)
    if re.search(DROPPED, c.m.out[start:]):
        c.bad.append("a key was dropped")
    c.quiet(1)
    c.expect("dropped = 0", rb"^0$", b"%d" % drops(c))


def flood(c):
    """3000 keys: most do not fit, are counted, and the console goes on"""
    c.m.run("echo stall 4000 > /dev/healthtest")
    start = len(c.m.out)
    out = typed(c, "x"*3000, 12)
    if len(re.findall(DROPPED, out)) != 1:
        c.bad.append("the drop was not said once")
    forget(c)
    c.quiet(2)
    n = drops(c)
    if not 1900 <= n <= 2200:
        c.bad.append("%d keys dropped of 3000" % n)
    if re.search(ht.BOOTED, c.m.out[start:]):
        c.bad.append("a reset")


def longline(c):
    """a command of 900 letters: its error message once crashed the kernel"""
    for i in range(9):
        c.m.p.stdin.write(b"y"*100)
        c.m.p.stdin.flush()
        time.sleep(0.05)
    start = len(c.m.out)
    c.m.type("")
    c.m.wait(rb"y{900}: .*\n", 20, start)
    c.quiet(1)


def minute(c):
    """the watchdog as it is in a release: 60 s"""
    typed(c, "x"*200, 75)
    forget(c)
    c.quiet(1)


ht.CASES = [minute, ahead, flood, longline]

if __name__ == "__main__":
    ht.main()
