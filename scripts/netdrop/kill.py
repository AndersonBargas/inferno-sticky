#!/usr/bin/env python3
"""Programs killed while they wait for a network that went quiet, in QEMU.

    scripts/netdrop/build.sh                        # out/netdrop/flash.bin
    python3 scripts/netdrop/kill.py [flash.bin]

One Sticky mounts itself through proxy.py, which stops forwarding with the
sockets open.  Dozens of programs (netkill.b) that read, open, close or just
have open a file of the mount are killed then.  The shell and the local
programs must go on answering while the network is quiet; when it is back,
every program killed must be gone, the mount must work, and processes and
memory must be where they were.  Three machines run side by side: with
the resilient link (mount -R), over plain TCP, and over TCP authenticated and
encrypted.  The logs go to out/smoke/kill.log, kill-plain.log and
kill-auth.log; the exit status is 1 if a case failed.
"""
import os
import re
import shutil
import socket
import sys
import tempfile
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import Guest, ROOT
from proxy import Proxy

SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/netdrop/flash.bin")
DIS = os.path.join(os.path.dirname(os.path.abspath(SRC)), "netkill.dis")
LOG = os.environ.get("LOG", os.path.join(ROOT, "out/smoke/kill.log"))
os.makedirs(os.path.dirname(LOG), exist_ok=True)

QUIET = 15		# s; the resilient link gives up on its connection at 10
ANSWER = 10		# s for a command that needs nothing from the network
ROUNDS = 3
KINDS = ("read", 15), ("open", 10), ("close", 10), ("hold", 10)
NPROG = sum(n for _, n in KINDS)
CROWD = 60		# with the rest, over 3/4 of the 128 kernel processes
KSTACK = 8192 + 32	# a kernel stack, with the header of its block
FILE = "dis/lib/bufio.dis"
failed = 0


def check(what, ok, got=""):
    global failed
    print("kill: %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": " + repr(got)), flush=True)
    if not ok:
        failed += 1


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
    """the programs of the test that still exist: one killed in a system call
    is "exiting" until it comes back, and has no name"""
    return len(re.findall(r"(?m)\bNetkill$|\bexiting\b", g.cmd("ps")))


def usage(g):
    """kernel processes, and the main pool without their stacks"""
    procs = int(re.search(r"procs=(\d+)/", g.cmd("cat /dev/health")).group(1))
    main = int(re.search(r"(?m)^ *(\d+) .*\bmain\s*$", g.cmd("cat /dev/memory")).group(1))
    stacks = int(re.search(r"(?m)^-?\d+ \d+ (\d+)\s*$", g.cmd("cat /dev/healthtest")).group(1))
    return procs, main - KSTACK * stacks


def timed(g, what, line, want=""):
    """a command that must answer although the network does not"""
    t = time.time()
    try:
        out = g.cmd(line, tmo=ANSWER)
    except TimeoutError:
        out = None
    if out is None:
        check(what, False, "no answer in %d s" % ANSWER)
        return False
    check("%s (%.1f s)" % (what, time.time() - t), re.search(want, out), out[-300:])
    return True


def quiet(g, link, name):
    """one round: the programs start, the network goes quiet, they are killed"""
    for kind, n in KINDS:
        g.cmd("/tmp/netkill.dis %s %d /tmp/r/%s" % (kind, n, FILE), tmo=60)
    n = left(g)
    check("%s: the programs run" % name, n == NPROG, n)
    g.note("QUIET, " + name)
    link.set("black")
    t0 = time.time()
    time.sleep(3)		# every one of them is waiting by now
    try:
        if timed(g, name + ": kill returns", "kill Netkill"):
            g.note("%d of %d still there" % (left(g), NPROG))
            timed(g, name + ": a new program", "ls /dis/sh", "std.dis")
            timed(g, name + ": a local 9P server", "echo local > /tmp/m/f; cat /tmp/m/f", "(?m)^local")
        time.sleep(max(0, t0 + QUIET - time.time()))
        timed(g, name + ": the shell, at the end", "echo al''ive", "alive")
    finally:
        link.set("up")
        g.note("UP")
    t = time.time()
    g.cmd("echo", tmo=120)	# whatever was still waiting
    while (n := left(g)) and time.time() < t + 60:
        time.sleep(1)
    check("%s: every program killed is gone (%.0f s)" % (name, time.time() - t), n == 0, n)


def run(g, link, name, opt, auth):
    port = serve(open(DIS, "rb").read())
    g.wait(r"\n; ", 60)
    time.sleep(3)
    g.cmd("load std")
    g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
    g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
    g.cmd("mkdir /tmp/r /tmp/m")
    g.cmd("dial -A tcp!10.0.2.2!%d {cat > /tmp/netkill.dis}" % port)
    g.cmd("memfs /tmp/m")

    # with nothing to wait for, whoever is killed is gone when kill returns
    g.cmd("/tmp/netkill.dis hold 10 /%s" % FILE)
    n = left(g)
    g.cmd("kill Netkill")
    check("%s: kill beside a local file" % name, (n, left(g)) == (10, 0), n)

    # a request cancelled before the server starts it takes no other with it
    try:
        out = g.cmd("/tmp/netkill.dis flush 100 /", tmo=30)
    except TimeoutError:
        g.cmd("kill Netkill", tmo=30)
        out = "no answer"
    check("%s: a server cancels the last request in its queue" % name, "netkill: 100 flush" in out, out[-200:])

    lauth = mauth = "-A"
    if auth:
        g.cmd("mkdir /tmp/keydb /tmp/usr /tmp/usr/inferno /tmp/usr/inferno/keyring")
        g.cmd("bind -c /tmp/keydb /keydb; bind -c /tmp/usr /usr")
        g.cmd("auth/createsignerkey -b 512 sticky", tmo=200)
        g.cmd("auth/mkauthinfo -k 'key=/keydb/signerkey' inferno > /usr/inferno/keyring/default", tmo=200)
        lauth, mauth = "-k default", "-C aes_256_gcm -k default"
    g.send("styxlisten %s %s tcp!*!564 export / &" % (opt, lauth))
    time.sleep(3)
    g.cmd("mount %s %s tcp!10.0.2.2!%d /tmp/r" % (opt, mauth, link.port), tmo=200)

    # more programs at once than the server may have processes for
    try:
        out = g.cmd("/tmp/netkill.dis read %d /tmp/r/%s" % (CROWD, FILE), tmo=60)
    except TimeoutError:
        out = "no answer"
    check("%s: %d programs at once" % (name, CROWD), "netkill: %d read" % CROWD in out, out[-200:])
    g.cmd("kill Netkill", tmo=60)

    before = None
    for i in range(ROUNDS):
        quiet(g, link, "%s, round %d" % (name, i + 1))
        sums = g.cmd("md5sum /tmp/r/%s /%s" % (FILE, FILE), tmo=60)
        sums = re.findall(r"\b[0-9a-f]{32}\b", sums)
        check("%s: the mount after it" % name, len(sums) == 2 and sums[0] == sums[1], sums)
        time.sleep(5)
        now = usage(g)
        g.note("%s: %d processes, %d bytes" % ((name,) + now))
        if before is None:
            before = now	# the first round leaves what is kept to be used again
    check("%s: processes" % name, now[0] <= before[0] + 8, (before, now))
    check("%s: memory" % name, now[1] <= before[1] + 16384, (before, now))


def freeport():
    with socket.create_server(("127.0.0.1", 0)) as s:
        return s.getsockname()[1]


def machine(name, opt, auth, src, log):
    """one Sticky, from boot to the end of its rounds"""
    lport, fwd = freeport(), freeport()
    link = Proxy(lport, fwd)
    link.port = lport
    with tempfile.TemporaryDirectory() as tmp:
        img = os.path.join(tmp, "flash.bin")
        shutil.copyfile(src, img)
        g = Guest(img, [(fwd, 564)], log)
        try:
            run(g, link, name, opt, auth)
        except Exception as e:
            check("%s: %s /%s/" % (name, type(e).__name__, e), False, g.buf[-600:])
        finally:
            time.sleep(1)
            g.kill()
    bad = [l for l in g.buf.splitlines()
           if re.search(r"panic|deadlock:|exception|lock loop|no procs|netkill: (?:read|open|close):|error outside waserror|[Bb]roken:|unexpected reply", l)
           and "deliberate" not in l]	# kerntest's, at boot
    check("%s: a clean log" % name, not bad, bad[:5])


def main():
    plain = LOG.replace(".log", "-plain.log")
    sec = LOG.replace(".log", "-auth.log")
    ts = [threading.Thread(target=machine, args=a) for a in (
        ("mount -R", "-R", False, SRC, LOG),
        ("plain mount", "", False, SRC, plain),
        ("authenticated", "", True, SRC, sec))]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    print("kill: %s (%s, %s, %s)" % ("%d FAILED" % failed if failed else "ok", LOG, plain, sec))
    os._exit(1 if failed else 0)	# the threads of the proxies


main()
