#!/usr/bin/env python3
"""9P replies that come late, out of order and twice, in QEMU.

    scripts/netdrop/build.sh                        # out/netdrop/flash.bin
    python3 scripts/netdrop/late.py [flash.bin]

One Sticky mounts itself over plain TCP through a proxy that knows where 9P
messages begin and end.  Each reply is held for up to a second, so that they
overtake each other, one in five comes again later, and so does one request in
ten of those that may be repeated.  Two dozen programs compare files read that
way with the local ones while others are killed.  Every file must be right,
and processes and memory must come back.  The log goes to out/smoke/late.log;
the exit status is 1 if a case failed.
"""
import heapq
import os
import random
import re
import shutil
import socket
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import Guest, ROOT

SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/netdrop/flash.bin")
DIS = os.path.join(os.path.dirname(os.path.abspath(SRC)), "netkill.dis")
LOG = os.environ.get("LOG", os.path.join(ROOT, "out/smoke/late.log"))
SEED = int(os.environ.get("SEED", "149"))
os.makedirs(os.path.dirname(LOG), exist_ok=True)

ROUNDS = int(os.environ.get("ROUNDS", "3"))
NFILE = 24
SLACK = 24576		# bytes; in 12 rounds it went up and down by 17 KB, and did not climb
KSTACK = 8192 + 32	# a kernel stack, with the header of its block
TREAD, TSTAT, RFLUSH = 116, 124, 109
failed = 0


def check(what, ok, got=""):
    global failed
    print("late: %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": " + repr(got)), flush=True)
    if not ok:
        failed += 1


def messages(s):
    """the 9P messages of a connection, one by one"""
    f = s.makefile("rb")
    while len(h := f.read(4)) == 4:
        yield h + f.read(int.from_bytes(h, "little") - 4)


class Late:
    """the proxy; on turns the delays on"""
    def __init__(self, dport):
        self.on = False
        self.dport = dport
        self.rnd = random.Random(SEED)
        self.late = self.again = self.asked = 0
        self.ls = socket.create_server(("127.0.0.1", 0))
        self.port = self.ls.getsockname()[1]
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            c = self.ls.accept()[0]
            d = socket.create_connection(("127.0.0.1", self.dport))
            for s in c, d:
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            threading.Thread(target=self.requests, args=(c, d), daemon=True).start()
            threading.Thread(target=self.replies, args=(d, c), daemon=True).start()

    def requests(self, c, d):
        for m in messages(c):
            d.sendall(m)
            if self.on and m[4] in (TREAD, TSTAT) and self.rnd.random() < 0.1:
                self.asked += 1
                d.sendall(m)
        d.shutdown(socket.SHUT_WR)

    def replies(self, d, c):
        held = []		# (when, n, message)
        cv = threading.Condition()

        def send():
            while True:
                with cv:
                    while not held or held[0][0] > time.time():
                        cv.wait(held[0][0] - time.time() if held else None)
                    m = heapq.heappop(held)[2]
                try:
                    c.sendall(m)
                except OSError:
                    return
        threading.Thread(target=send, daemon=True).start()
        n = 0
        last = 0
        for m in messages(d):
            now = when = time.time()
            if self.on:
                when += self.rnd.random()
                self.late += 1
            if m[4] == RFLUSH:
                when = max(when, last)	# flush(5): never before the reply it cancels
            last = max(last, when)
            with cv:
                n += 1
                heapq.heappush(held, (when, n, m))
                if self.on and self.rnd.random() < 0.2:
                    self.again += 1
                    n += 1
                    heapq.heappush(held, (when + 2 * self.rnd.random(), n, m))
                cv.notify()


def serve(data):
    """a TCP port that sends data to whoever dials, and hangs up"""
    ls = socket.create_server(("127.0.0.1", 0))

    def loop():
        while True:
            c = ls.accept()[0]
            c.sendall(data)
            c.close()
    threading.Thread(target=loop, daemon=True).start()
    return ls.getsockname()[1]


def left(g):
    return len(re.findall(r"(?m)\b(?:Netkill|Md5sum)$|\bexiting\b", g.cmd("ps")))


def usage(g):
    """kernel processes, and the main pool without their stacks"""
    procs = int(re.search(r"procs=(\d+)/", g.cmd("cat /dev/health")).group(1))
    main = int(re.search(r"(?m)^ *(\d+) .*\bmain\s*$", g.cmd("cat /dev/memory")).group(1))
    stacks = int(re.search(r"(?m)^-?\d+ \d+ (\d+)\s*$", g.cmd("cat /dev/healthtest")).group(1))
    return procs, main - KSTACK * stacks


def run(g, link):
    port = serve(open(DIS, "rb").read())
    g.wait(r"\n; ", 60)
    time.sleep(3)
    g.cmd("load std")
    g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
    g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
    g.cmd("mkdir /tmp/r /tmp/o")
    g.cmd("dial -A tcp!10.0.2.2!%d {cat > /tmp/netkill.dis}" % port)
    g.send("styxlisten -A tcp!*!564 export / &")
    time.sleep(3)
    g.cmd("mount -A tcp!10.0.2.2!%d /tmp/r" % link.port, tmo=90)
    files = re.findall(r"(?m)^/dis/lib/(\w+\.dis)", g.cmd("ls /dis/lib/*.dis"))[:NFILE]
    want = dict(re.findall(r"([0-9a-f]{32})\s+/dis/lib/(\S+)", g.cmd("md5sum " + " ".join("/dis/lib/" + f for f in files))))
    want = {f: h for h, f in want.items()}
    check("the local files", len(want) == NFILE, len(want))
    before = None
    for i in range(ROUNDS):
        for kind in "read", "open", "close":
            g.cmd("/tmp/netkill.dis %s 5 /tmp/r/dis/lib/bufio.dis" % kind)
        g.note("LATE, round %d" % (i + 1))
        link.on = True
        for f in files:
            # one by one: the console drops what it has no room for
            g.cmd("md5sum /tmp/r/dis/lib/%s > /tmp/o/%s &" % (f, f))
        time.sleep(2)
        g.cmd("kill Netkill")
        t = time.time()
        while (n := left(g)) and time.time() < t + 90:
            time.sleep(1)
        check("round %d: every program ends (%.0f s)" % (i + 1, time.time() - t), n == 0, n)
        link.on = False
        time.sleep(3)		# the last of the late ones
        got = {f: h for h, f in re.findall(r"([0-9a-f]{32})\s+/tmp/r/dis/lib/(\S+)", g.cmd("cat /tmp/o/*"))}
        bad = [f for f in files if got.get(f) != want.get(f)]
        check("round %d: %d files read right" % (i + 1, NFILE), not bad, bad)
        g.cmd("rm /tmp/o/*")
        time.sleep(3)
        now = usage(g)
        g.note("%d processes, %d bytes" % now)
        if before is None:
            before = now	# the first round leaves what is kept to be used again
    check("processes", now[0] <= before[0] + 8, (before, now))
    check("memory", now[1] <= before[1] + SLACK, (before, now))
    check("%d replies late, %d twice, %d requests twice" % (link.late, link.again, link.asked),
          link.late > 500 and link.again > 50 and link.asked > 10)


def main():
    with socket.create_server(("127.0.0.1", 0)) as s:
        fwd = s.getsockname()[1]
    link = Late(fwd)
    with tempfile.TemporaryDirectory() as tmp:
        img = os.path.join(tmp, "flash.bin")
        shutil.copyfile(SRC, img)
        g = Guest(img, [(fwd, 564)], LOG)
        try:
            run(g, link)
        except Exception as e:
            check("%s /%s/" % (type(e).__name__, e), False, g.buf[-600:])
        finally:
            time.sleep(1)
            g.kill()
    bad = [l for l in g.buf.splitlines()
           if re.search(r"panic|deadlock:|exception|lock loop|no procs|mismatch|netkill: (?:read|open|close):|error outside waserror|[Bb]roken:", l)
           and "deliberate" not in l]	# kerntest's, at boot
    check("a clean log", not bad, bad[:5])
    print("late: %s (%s)" % ("%d FAILED" % failed if failed else "ok", LOG))
    os._exit(1 if failed else 0)	# the threads of the proxy


main()
