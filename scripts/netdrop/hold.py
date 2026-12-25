#!/usr/bin/env python3
"""Connections that nobody reads, and the network beside them, in QEMU.

    scripts/netdrop/build.sh                        # out/netdrop/flash.bin
    python3 scripts/netdrop/hold.py [flash.bin]

Programs on the Sticky open connections that this script fills, and do not
read them.  Each case then downloads a file next to them: what waits to be
read must not take the memory every received frame needs (iallocb), or
nothing arrives any more.  At the end the programs read, and must get every
byte.  The log goes to out/smoke/hold.log; the exit status is 1 if a case
failed.
"""
import hashlib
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

SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/netdrop/flash.bin")
LOG = os.environ.get("LOG", os.path.join(ROOT, "out/smoke/hold.log"))
os.makedirs(os.path.dirname(LOG), exist_ok=True)

FILE = 1000000		# the download
HELD = 300000		# what each held connection gets, more than one window
NTCP = 10
NUDP = 24
failed = 0


def check(what, ok, got=""):
    global failed
    print("hold: %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": " + repr(got)), flush=True)
    if not ok:
        failed += 1


def pattern(n):
    return (hashlib.sha256(b"hold").digest() * (n // 32 + 1))[:n]


def serve(n):
    """a TCP port that sends n bytes to whoever dials, and hangs up"""
    ls = socket.create_server(("127.0.0.1", 0), backlog=64)

    def one(c):
        try:
            c.sendall(pattern(n))
            c.shutdown(socket.SHUT_WR)
            c.recv(1)
        except OSError:
            pass
        c.close()

    def loop():
        while True:
            threading.Thread(target=one, args=(ls.accept()[0],), daemon=True).start()
    threading.Thread(target=loop, daemon=True).start()
    return ls.getsockname()[1]


def flood():
    """a UDP port that answers one datagram with 100"""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))

    def loop():
        while True:
            a = s.recvfrom(2048)[1]
            for i in range(100):
                s.sendto(b"x" * 1400, a)
                time.sleep(0.002)
    threading.Thread(target=loop, daemon=True).start()
    return s.getsockname()[1]


def download(g, port, what, tmo=60):
    t = time.time()
    try:
        out = g.cmd("dial -A tcp!10.0.2.2!%d {md5sum >[1=2]}" % port, tmo=tmo)
    except TimeoutError:
        out = "no end after %d s" % tmo
    ok = hashlib.md5(pattern(FILE)).hexdigest() in out
    check(what, ok, out[-200:])
    if ok:
        g.note("%s: %.0f KB/s" % (what, FILE / 1024 / (time.time() - t)))
    return ok


def run(g):
    big, held, udp = serve(FILE), serve(HELD), flood()
    g.wait(r"\n; ", 60)
    time.sleep(3)
    g.cmd("load std")
    g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
    g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
    download(g, big, "a download alone")

    g.cmd("mkdir /tmp/h")
    for i in range(NTCP):
        g.cmd("dial -A tcp!10.0.2.2!%d {load std; while {! ftest -e /tmp/h/go} {sleep 1}; md5sum > /tmp/h/%d} &" % (held, i))
    time.sleep(5)
    if not download(g, big, "a download beside %d TCP connections nobody reads" % NTCP):
        return

    for i in range(NUDP):
        g.cmd("dial -A udp!10.0.2.2!%d {echo go; sleep 3600} &" % udp)
    time.sleep(5)
    if not download(g, big, "and beside %d UDP ones" % NUDP):
        return

    g.note("the TCP connections are read")
    g.cmd("echo > /tmp/h/go")
    want = hashlib.md5(pattern(HELD)).hexdigest()
    end = time.time() + 120
    n = 0
    while n < NTCP and time.time() < end:
        time.sleep(2)
        n = g.cmd("cat /tmp/h/[0-9]*", tmo=30).count(want)
    check("every byte of them arrives", n == NTCP, "%d of %d" % (n, NTCP))
    download(g, big, "a download after that")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        img = os.path.join(tmp, "flash.bin")
        shutil.copyfile(SRC, img)
        g = Guest(img, [], LOG)
        try:
            run(g)
        except TimeoutError as e:
            check("no answer: /%s/" % e, False, g.buf[-600:])
        finally:
            time.sleep(1)
            g.kill()
    bad = [l for l in g.buf.splitlines()
           if re.search(r"panic|exception|lock loop|no procs|error outside waserror|[Bb]roken:", l)
           and "deliberate" not in l]	# kerntest's, at boot
    check("a clean log", not bad, bad[:5])
    print("hold: %s (%s)" % ("%d FAILED" % failed if failed else "ok", LOG))
    os._exit(1 if failed else 0)	# the threads of the servers


main()
