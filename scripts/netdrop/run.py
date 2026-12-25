#!/usr/bin/env python3
"""9P mounts over a TCP link that is cut (docs/9p-resilient.md), in QEMU.

    scripts/netdrop/build.sh                       # out/netdrop/flash.bin
    python3 scripts/netdrop/run.py [flash.bin]

One Sticky is client and server, and the proxy (proxy.py) in between cuts the
link: "black" keeps the sockets and forwards nothing, "down" resets every
connection and refuses new ones.  Each case must give what the same read of
the local file gives.  The log goes to out/smoke/netdrop.log; the exit status
is 1 if a case failed.
"""
import os
import re
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import Guest, ROOT
from proxy import Proxy

SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/netdrop/flash.bin")
LOG = os.environ.get("LOG", os.path.join(ROOT, "out/smoke/netdrop.log"))
os.makedirs(os.path.dirname(LOG), exist_ok=True)

failed = 0


def check(what, ok, got=""):
    global failed
    print("netdrop: %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": " + repr(got)), flush=True)
    if not ok:
        failed += 1


def total(s):
    """the count of the last line of wc -c, None if there is none"""
    n = re.findall(r"(?m)^ *(\d+)(?: +\S+)?$", s)
    return int(n[-1]) if n else None


def procs(g):
    m = re.search(r"procs=(\d+)/", g.cmd("cat /dev/health"))
    return int(m.group(1)) if m else -1


def ended(g, mark, tmo):
    """wait for the read to end.  The shell that would say so may itself have
    been refused memory, and then nobody prints the mark: no wc left, seen
    twice, is an end too.  A wc that never ends is the failure looked for."""
    end = time.time() + tmo
    gone = 0
    while re.search(mark, g.buf) is None:
        if time.time() > end:
            raise TimeoutError(mark)
        gone = 0 if re.search(r"(?m)\bWc$", g.cmd("ps")) else gone + 1
        if gone == 2:
            g.note("the read ended, and its shell did not live to say so")
            return
        time.sleep(3)


def dump(g):
    """who waits for what, for the log of a CI job"""
    pos = len(g.buf)
    for c in ("ps", "cat /dev/healthtest", "cat /net/tcp/*/status", "load std",
              "for i in /prog/[0-9]* {echo $i; cat $i/stack}", "cat /dev/kprocs"):
        try:
            g.cmd(c, tmo=30)
        except TimeoutError:
            print("netdrop: no answer to: " + c)
    quiet = re.compile(r"^\[ *[0-9.]+\] (beat|touch|perf):")
    for title, text, n in ("before", g.buf[:pos], 60), ("now", g.buf[pos:], 400):
        print("netdrop: ---- the log, " + title)
        print("\n".join([l for l in text.splitlines() if l.strip() and not quiet.match(l)][-n:]))


def run(g, big, sec):
    g.wait(r"\n; ", 60)
    time.sleep(8)
    g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
    g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
    g.cmd("mkdir /tmp/r /tmp/s /tmp/keydb /tmp/usr /tmp/usr/inferno /tmp/usr/inferno/keyring")
    g.cmd("bind -c /tmp/keydb /keydb; bind -c /tmp/usr /usr")
    g.cmd("auth/createsignerkey -b 512 sticky", tmo=300)
    g.cmd("auth/mkauthinfo -k 'key=/keydb/signerkey' inferno > /usr/inferno/keyring/default", tmo=300)
    g.send("styxlisten -R -A tcp!*!564 export / &")
    time.sleep(2)
    g.send("styxlisten -R -v -k default tcp!*!565 export / &")
    time.sleep(2)
    lib = total(g.cmd("wc -c /dis/lib/*.dis", tmo=120))
    acme = total(g.cmd("wc -c /dis/acme.dis"))
    lines = total(g.cmd("cat /lib/ndb/local | wc -l"))
    check("the local files", lib and acme and lines, (lib, acme, lines))

    # a big transfer, cut in the middle
    g.cmd("mount -R -A -v tcp!10.0.2.2!5700 /tmp/r", tmo=90)
    g.note("big read start")
    g.send("{wc -c /tmp/r/dis/lib/*.dis > /tmp/out; echo fi''mC} &")
    time.sleep(3)
    g.note("DOWN 12 s mid-transfer")
    big.set("down")
    time.sleep(12)
    check("the shell answers with the link down", "alive" in g.cmd("echo al''ive", tmo=20))
    big.set("up")
    g.note("UP")
    g.wait("fimC", 300)
    got = total(g.cmd("cat /tmp/out"))
    check("a read cut by a reset link", got == lib, got)

    # the kernel short of memory while the link is made again
    g.note("DOWN, and UP with one kernel allocation in 7 refused")
    g.send("{wc -c /tmp/r/dis/lib/*.dis > /tmp/out; echo fi''mM} &")
    time.sleep(2)
    big.set("down")
    time.sleep(5)
    g.send("echo nomem 25 7 12 > /dev/healthtest")	# past what the command needs
    time.sleep(0.5)
    big.set("up")
    g.note("UP")
    g.wait(r"(?m)^aan: client .*link back", 60)	# the session goes on by itself
    time.sleep(10)
    left = g.cmd("cat /dev/healthtest")
    n = re.search(r"(?m)^-?\d+ (\d+) \d+$", left)
    check("allocations were refused", n and int(n.group(1)) == 12, left)
    ended(g, "fimM", 300)
    got = total(g.cmd("cat /tmp/out"))
    g.note("with refusals: %s of %s" % (got, lib))
    g.cmd("unmount /tmp/r", tmo=60)
    g.cmd("mount -R -A -v tcp!10.0.2.2!5700 /tmp/r", tmo=90)
    got = total(g.cmd("wc -c /tmp/r/dis/lib/*.dis", tmo=300))
    check("the same read once there is memory", got == lib, got)
    g.cmd("unmount /tmp/r", tmo=60)

    # authenticated and encrypted, the link quiet
    for alg in "aes_256_gcm", "rc4_256":
        g.cmd("mount -R -v -C %s -k default tcp!10.0.2.2!5701 /tmp/s" % alg, tmo=300)
        g.note("BLACKHOLE 20 s with " + alg)
        sec.set("black")
        g.send("wc -c /tmp/s/dis/acme.dis > /tmp/out; echo fi''mD")
        time.sleep(20)
        sec.set("up")
        g.note("UP")
        g.wait("fimD", 300)
        got = total(g.cmd("cat /tmp/out"))
        check("a read over a quiet link, " + alg, got == acme, got)
        g.cmd("unmount /tmp/s", tmo=60)

    # the server loses the session: styxpersist dials and authenticates again
    g.send("styxlisten -R -v -k default tcp!*!566 export / &")
    time.sleep(2)
    g.cmd("mount -P -R -v -C aes_256_gcm -k default tcp!10.0.2.2!5701 /tmp/s", tmo=300)
    got = total(g.cmd("cat /tmp/s/lib/ndb/local | wc -l", tmo=120))
    check("a mount with -P", got == lines, got)
    g.note("SERVER SWITCH (session lost)")
    sec.set("down")
    sec.dport = 5643
    time.sleep(3)
    sec.set("up")
    got = total(g.cmd("cat /tmp/s/lib/ndb/local | wc -l", tmo=300))
    check("a read after the server lost the session", got == lines, got)
    g.cmd("unmount /tmp/s", tmo=60)
    time.sleep(5)
    # up to 8 idle interpreters come and go; what stays by design (a lost session waits
    # an hour for its client) does not grow with the number of mounts.  The first
    # twelve leave as many idle ones as there will be: the count starts after them.
    def mounts(n):
        for i in range(n):
            g.cmd("mount -R -A tcp!10.0.2.2!5700 /tmp/r", tmo=90)
            g.cmd("cat /tmp/r/lib/ndb/local > /dev/null", tmo=60)
            g.cmd("unmount /tmp/r", tmo=60)
        time.sleep(5)
        return procs(g)
    before = mounts(12)
    after = mounts(12)
    check("twelve mounts more, and no more processes", after <= before + 8, "%d, then %d" % (before, after))


def main():
    big = Proxy(5700, 5641)	# big transfer, -A
    sec = Proxy(5701, 5642)	# authenticated and encrypted
    with tempfile.TemporaryDirectory() as tmp:
        img = os.path.join(tmp, "flash.bin")
        shutil.copyfile(SRC, img)
        g = Guest(img, [(5641, 564), (5642, 565), (5643, 566)], LOG)
        try:
            run(g, big, sec)
        except TimeoutError as e:
            check("no answer: /%s/" % e, False, g.buf[-600:])
            dump(g)
        finally:
            time.sleep(1)
            g.kill()
    # a program may end for want of memory, but not the session under a mount
    bad = [l for l in g.buf.splitlines()
           if re.search(r"panic|deadlock:|exception|lock loop|no procs|error outside waserror|[Bb]roken:", l)
           and "deliberate" not in l	# kerntest's, at boot
           and not re.search(r'\[(Sh|Wc)\] Broken: "out of memory', l)]
    check("a clean log", not bad, bad[:5])
    print("netdrop: %s (%s)" % ("%d FAILED" % failed if failed else "ok", LOG))
    os._exit(1 if failed else 0)	# the threads of the proxy


main()
