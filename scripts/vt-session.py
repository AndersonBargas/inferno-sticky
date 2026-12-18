#!/usr/bin/env python3
"""Drive one QEMU session of the VT image: UART input, taps and screendumps.

The stock launcher gives the monitor stdin, which leaves no way to type on
the VT's UART console, and --clicks spaces every tap by the same TAPGAP.
Here the guest UART is a unix chardev and the monitor its own socket, so
one script can boot, type `wm`, tap the touch panel through the GT911
device at chosen times and take a screendump.

    # boot the VT image, type `wm` at 18 s, shot at 55 s
    python3 scripts/vt-session.py --img out/flash-vt2.bin \
        --at 18 --send 'wm' --shotat 55 --shot out/vt2-wm.png

    # open the on-screen keyboard, type w m Enter by touch, then tap the
    # About window's X at 47 s (absolute seconds)
    python3 scripts/vt-session.py --img out/flash-vt2.bin \
        --clicks "13:200,120;15:56,128;17:248,192;19:296,224;47:271,13" \
        --shotat 60 --shot out/vt2-wm-closed.png

--send types one line at --at; --sendat T LINE types LINE at T absolute
seconds, and can be repeated; --tap is one tap at --at; --clicks is a list
of t:x,y taps at absolute seconds (400x240 logical coordinates, the panel is
2x).  The UART log goes to --log, the monitor transcript to stdout.
"""

import argparse
import os
import socket
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = os.environ.get("QEMU", os.path.join(ROOT, "qemu/build/bin/qemu-system-xtensa"))


def read_until(f, pred, timeout):
    t0 = time.time()
    out = b""
    while time.time() - t0 < timeout:
        line = f.readline()
        if not line:
            time.sleep(0.05)
            continue
        out += line
        if pred(line):
            return out
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--img", required=True)
    ap.add_argument("--log", default="/tmp/vt-harness-uart.log")
    ap.add_argument("--monlog", default="/tmp/vt-harness-mon.log")
    ap.add_argument("--at", type=float, default=18.0, help="seconds until the action")
    ap.add_argument("--send", default="", help="line typed on the UART")
    ap.add_argument("--sendat", nargs=2, action="append", default=[],
                    metavar=("T", "LINE"), help="LINE typed on the UART at T absolute seconds (repeatable)")
    ap.add_argument("--tap", default="", help="x,y tap at --at (400x240)")
    ap.add_argument("--clicks", default="", help="t:x,y;t:x,y taps at absolute seconds")
    ap.add_argument("--taphold", type=float, default=0.2)
    ap.add_argument("--shotat", type=float, default=0, help="seconds until the shot")
    ap.add_argument("--shot", default="", help="output PNG")
    ap.add_argument("--secs", type=float, default=0, help="hard stop (0 = shot+2)")
    ap.add_argument("--psram", default="8")
    a = ap.parse_args()

    for p in ("/tmp/vt-uart.sock", "/tmp/vt-mon.sock"):
        try:
            os.unlink(p)
        except FileNotFoundError:
            pass

    cmd = [QEMU, "-nographic", "-machine", "esp32s3"]
    if a.psram != "0":
        cmd += ["-m", "%sM" % a.psram]
    cmd += [
        "-drive", "file=%s,if=mtd,format=raw" % os.path.abspath(a.img),
        "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true",
        "-chardev", "socket,id=uart,path=/tmp/vt-uart.sock,server=on,wait=off",
        "-serial", "chardev:uart",
        "-monitor", "unix:/tmp/vt-mon.sock,server=on,wait=off",
    ]
    if a.psram != "0":
        cmd += ["-global", "driver=ssi_psram,property=is_octal,value=true"]

    logf = open(a.log, "wb")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    time.sleep(0.7)

    uart = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    uart.connect("/tmp/vt-uart.sock")
    mon = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    mon.connect("/tmp/vt-mon.sock")

    def pump():
        while True:
            try:
                data = uart.recv(4096)
            except OSError:
                break
            if not data:
                break
            logf.write(data)
            logf.flush()

    threading.Thread(target=pump, daemon=True).start()

    def monsend(s):
        mon.sendall(s.encode() + b"\n")

    t0 = time.time()
    monsend("")           # the monitor prints its prompt
    time.sleep(max(0.0, a.at - (time.time() - t0)))
    if a.tap:
        x, y = (int(v) for v in a.tap.split(","))
        px, py = x * 2, y * 2
        monsend("mouse_move %d %d" % (px - 400, py - 240))
        time.sleep(0.3)
        monsend("mouse_button 1")
        time.sleep(a.taphold)
        monsend("mouse_button 0")
        print("harness: tap %d,%d -> panel %d,%d" % (x, y, px, py), file=sys.stderr)
    if a.send:
        uart.sendall((a.send + "\n").encode())
        print("harness: typed %r" % a.send, file=sys.stderr)

    for t, line in sorted(a.sendat, key=lambda x: float(x[0])):
        time.sleep(max(0.0, float(t) - (time.time() - t0)))
        uart.sendall((line + "\n").encode())
        print("harness: typed %r at %ss" % (line, t), file=sys.stderr)

    if a.clicks:
        taps = []
        for item in a.clicks.split(";"):
            item = item.strip()
            if not item:
                continue
            t, xy = item.split(":")
            taps.append((float(t), int(xy.split(",")[0]), int(xy.split(",")[1])))
        cx, cy = 400, 240
        for t, x, y in sorted(taps):
            time.sleep(max(0.0, t - (time.time() - t0)))
            px, py = x * 2, y * 2
            monsend("mouse_move %d %d" % (px - cx, py - cy))
            cx, cy = px, py
            time.sleep(0.4)
            monsend("mouse_button 1")
            time.sleep(0.2)
            monsend("mouse_button 0")
            print("harness: tap %d,%d at %.1fs" % (x, y, t), file=sys.stderr)

    if a.shotat:
        time.sleep(max(0.0, a.shotat - (time.time() - t0)))
        ppm = "/tmp/vt-harness-shot.ppm"
        monsend("screendump %s" % ppm)
        time.sleep(2.0)
        if a.shot:
            subprocess.check_call([sys.executable,
                                   os.path.join(ROOT, "scripts/ppm2png.py"), ppm, a.shot])
            print("harness: shot %s" % a.shot, file=sys.stderr)
        monsend("quit")
        time.sleep(1.0)
    else:
        time.sleep(max(0.0, (a.secs or a.at + 10) - (time.time() - t0)))
        monsend("quit")
        time.sleep(0.5)

    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
    logf.close()


if __name__ == "__main__":
    main()
