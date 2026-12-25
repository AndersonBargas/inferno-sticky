#!/usr/bin/env python3
"""scripts/stickyctl.py against the Sticky's image in QEMU (docs/stickyctl.md).

    python3 scripts/stickyctl-qemu.py [out/reterminal-sticky/flash.bin]

Opens a shell from the start menu and types into it with nothing but the
serial line, compares screenshots, sends touches that must be refused, and opens
the monitor, which cannot answer once the machine is stopped.
Needs the patched QEMU (qemu/build.sh).  Log and shots: out/smoke/stickyctl*.
"""

import importlib.util
import os
import shutil
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("stickyctl", os.path.join(ROOT, "scripts/stickyctl.py"))
sc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sc)

QEMU = os.environ.get("QEMU", os.path.join(ROOT, "qemu/build/bin/qemu-system-xtensa"))
OUT = os.environ.get("OUT", os.path.join(ROOT, "out/smoke"))
BAD = rb"panic|deadlock:|link typecheck|[Bb]roken:|exception|[Ff]atal"
bad = 0


def expect(what, ok):
    global bad
    print("stickyctl: %s %s" % ("ok  " if ok else "FAIL", what), flush=True)
    bad += not ok


def dump(s, name):
    """a screenshot, once the drawing is over; its pixels"""
    time.sleep(1.5)
    f = os.path.join(OUT, "stickyctl-%s.pgm" % name)
    s.shot(f)
    with open(f, "rb") as h:
        return h.read()


def drive(s, q):
    s.until("toolbar: menu last index=7", 0, 60)
    # until the first image is on the panel and the touch is up
    s.until(r"epd: r#1 ", 0, 60)
    time.sleep(5)
    before = dump(s, "1-start")
    s.tap(15, 224)
    menu = dump(s, "2-menu")
    expect("a tap opens the menu", menu != before)
    s.tap(30, 70)
    s.until("wm: join client id=2")
    expect("a tap opens the shell, with none open before", True)
    dump(s, "3-shell")
    s.type("echo a''b > /dev/sysname; cat /dev/sysname > '#c/cons'")
    s.until(r"^ab")
    expect("keys reach the shell", True)

    for line in (b"400 10 1", b"10 240 1", b"1 2", b"1 2 3", b"1 2 1 1", b"", b"99999999999 1 1",
                 b"1"*40, b"-1 5 1"):
        n = len(s.out)
        s.port.write(b"\x1f" + line + b"\n")
        try:
            s.until(rb"uart: bad touch", n, 5)
            ok = b"uart: touch" not in s.out[n:]
        except sc.Failed:
            ok = False
        expect("refused: %r" % line.decode(), ok)
    s.type("echo st''ill > '#c/cons'")
    s.until(r"^still")
    expect("keys after them reach the shell", True)

    n = len(s.out)
    s.monitor("p; l; r")
    expect("the monitor", sc.re.search(rb" uart (?s:.*)\npc 0x|the console process itself", s.out[n:]) is not None)
    s.type("echo go''on > '#c/cons'")
    s.until(r"^goon")
    expect("the system goes on after it", True)
    # last of the touches: it moves the text cursor of the shell
    n = len(s.out)
    s.drag(200, 60, 200, 150)
    expect("a drag", s.out[n:].count(b"uart: touch") == 2)

    # as a chip that sleeps: nothing comes back
    q.send_signal(signal.SIGSTOP)
    try:
        s.monitor("p")
        expect("no answer from a stopped machine", False)
    except sc.Failed as e:
        expect("no answer from a stopped machine", "Asleep" in str(e))
    q.send_signal(signal.SIGCONT)


def main():
    img = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/reterminal-sticky/flash.bin")
    os.makedirs(OUT, exist_ok=True)
    copy = os.path.join(OUT, "stickyctl-flash.bin")
    shutil.copyfile(img, copy)
    with socket.socket() as t:
        t.bind(("127.0.0.1", 0))
        port = t.getsockname()[1]
    q = subprocess.Popen([
        QEMU, "-nographic", "-machine", "esp32s3", "-m", "8M",
        "-drive", "file=%s,if=mtd,format=raw" % copy,
        "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true",
        "-global", "driver=ssi_psram,property=is_octal,value=true",
        "-serial", "tcp:127.0.0.1:%d,server=on,wait=on" % port, "-monitor", "none",
    ], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
    s = None
    try:
        for i in range(50):
            try:
                p = sc.Port("127.0.0.1:%d" % port)
                break
            except OSError:
                time.sleep(0.2)
        else:
            sys.exit("stickyctl: no QEMU")
        s = sc.Sticky(p)
        try:
            drive(s, q)
        except sc.Failed as e:
            expect(str(e), False)
        expect("no error in the log", sc.re.search(BAD, s.out) is None)
    finally:
        q.kill()
        q.wait()
        os.remove(copy)
        if s:
            with open(os.path.join(OUT, "stickyctl.log"), "wb") as f:
                f.write(s.out)
    if bad:
        sys.stdout.write(s.out[-3000:].decode(errors="replace"))
        sys.exit(1)


if __name__ == "__main__":
    main()
