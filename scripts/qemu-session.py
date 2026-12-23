#!/usr/bin/env python3
"""Drive one QEMU session of the Sticky image: UART input, taps and screendumps.

The stock launcher gives the monitor stdin, which leaves no way to type on
the UART, and --clicks spaces every tap by the same TAPGAP.  Here the guest
UART is a unix chardev and the monitor its own socket, so one script can
boot, type on the UART (it reaches the window that has the keyboard focus),
tap the touch panel through the GT911 device at chosen times and take a
screendump.

    # boot, open the start menu and its shell item, shot at 60 s
    python3 scripts/qemu-session.py --img out/reterminal-sticky/flash.bin \
        --clicks "30:15,224;33:40,40" --shotat 60 --shot out/wm-shell.png

    # type a command into the focused shell window at 45 s
    python3 scripts/qemu-session.py --img out/reterminal-sticky/flash.bin \
        --clicks "30:15,224;33:40,40" --sendat 45 'ls /dis' \
        --shotat 70 --shot out/wm-ls.png

--send types one line at --at; --sendat T LINE types LINE at T absolute
seconds, and can be repeated; --tap is one tap at --at; --clicks is a list
of t:x,y taps at absolute seconds (400x240 logical coordinates, the panel is
2x); --shots is a list of t:file.png screendumps taken along the way, and
--shot the last one, at --shotat, after which QEMU quits.  The UART log goes to --log, the monitor transcript to stdout.
"""

import argparse
import os
import re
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
    ap.add_argument("--log", default="/tmp/qemu-session-uart.log")
    ap.add_argument("--monlog", default="/tmp/qemu-session-mon.log")
    ap.add_argument("--at", type=float, default=18.0, help="seconds until the action")
    ap.add_argument("--send", default="", help="line typed on the UART")
    ap.add_argument("--sendat", nargs=2, action="append", default=[],
                    metavar=("T", "LINE"), help="LINE typed on the UART at T absolute seconds (repeatable)")
    ap.add_argument("--tap", default="", help="x,y tap at --at (400x240)")
    ap.add_argument("--clicks", default="", help="t:x,y;t:x,y taps at absolute seconds")
    ap.add_argument("--taphold", type=float, default=0.2)
    ap.add_argument("--shotat", type=float, default=0, help="seconds until the shot")
    ap.add_argument("--shot", default="", help="output PNG")
    ap.add_argument("--shots", default="", help="t:file.png;t:file.png screendumps at absolute seconds")
    ap.add_argument("--secs", type=float, default=0, help="hard stop (0 = shot+2)")
    ap.add_argument("--until", default="",
                    help="without --shotat: stop early, once the UART log has this regular expression")
    ap.add_argument("--psram", default="8")
    ap.add_argument("--drags", default="",
                    help="swipes: t:x1,y1>x2,y2;... (press, slide, release)")
    ap.add_argument("--net", action="store_true",
                    help="plug QEMU's open_eth card into slirp (images built with QEMUETH=1)")
    a = ap.parse_args()

    for p in ("/tmp/qemu-session-uart.sock", "/tmp/qemu-session-mon.sock"):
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
        "-chardev", "socket,id=uart,path=/tmp/qemu-session-uart.sock,server=on,wait=off",
        "-serial", "chardev:uart",
        "-monitor", "unix:/tmp/qemu-session-mon.sock,server=on,wait=off",
    ]
    if a.psram != "0":
        cmd += ["-global", "driver=ssi_psram,property=is_octal,value=true"]
    if a.net:
        cmd += ["-nic", "user,model=open_eth"]

    logf = open(a.log, "wb")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    time.sleep(0.7)

    uart = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    uart.connect("/tmp/qemu-session-uart.sock")
    mon = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    mon.connect("/tmp/qemu-session-mon.sock")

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

    # one timeline: UART lines, taps and screendumps at absolute seconds
    events = []
    for t, line in a.sendat:
        events.append((float(t), "send", line))
    for item in a.clicks.split(";"):
        item = item.strip()
        if item:
            t, xy = item.split(":")
            events.append((float(t), "tap", tuple(int(v) for v in xy.split(","))))
    for item in a.drags.split(";"):
        item = item.strip()
        if item:
            t, xy = item.split(":")
            p0, p1 = xy.split(">")
            events.append((float(t), "drag", (tuple(int(v) for v in p0.split(",")),
                                              tuple(int(v) for v in p1.split(",")))))
    for item in a.shots.split(";"):
        item = item.strip()
        if item:
            t, f = item.split(":", 1)
            events.append((float(t), "shot", f))
    cx, cy = 400, 240
    for t, kind, data in sorted(events, key=lambda e: e[0]):
        time.sleep(max(0.0, t - (time.time() - t0)))
        if kind == "send":
            uart.sendall((data + "\n").encode())
            print("harness: typed %r at %ss" % (data, t), file=sys.stderr)
        elif kind == "tap":
            x, y = data
            px, py = x * 2, y * 2
            monsend("mouse_move %d %d" % (px - cx, py - cy))
            cx, cy = px, py
            time.sleep(0.4)
            monsend("mouse_button 1")
            time.sleep(0.2)
            monsend("mouse_button 0")
            print("harness: tap %d,%d at %.1fs" % (x, y, t), file=sys.stderr)
        elif kind == "drag":
            (x0, y0), (x1, y1) = data
            monsend("mouse_move %d %d" % (x0 * 2 - cx, y0 * 2 - cy))
            cx, cy = x0 * 2, y0 * 2
            time.sleep(0.4)
            monsend("mouse_button 1")
            steps = 6
            for i in range(1, steps + 1):
                time.sleep(0.08)
                nx = (x0 + (x1 - x0) * i // steps) * 2
                ny = (y0 + (y1 - y0) * i // steps) * 2
                monsend("mouse_move %d %d" % (nx - cx, ny - cy))
                cx, cy = nx, ny
            time.sleep(0.2)
            monsend("mouse_button 0")
            print("harness: drag %d,%d>%d,%d at %.1fs" % (x0, y0, x1, y1, t), file=sys.stderr)
        else:
            ppm = "/tmp/qemu-session-shot.ppm"
            monsend("screendump %s" % ppm)
            time.sleep(1.5)
            subprocess.check_call([sys.executable,
                                   os.path.join(ROOT, "scripts/ppm2png.py"), ppm, data])
            print("harness: shot %s at %ss" % (data, t), file=sys.stderr)

    if a.shotat:
        time.sleep(max(0.0, a.shotat - (time.time() - t0)))
        ppm = "/tmp/qemu-session-shot.ppm"
        monsend("screendump %s" % ppm)
        time.sleep(2.0)
        if a.shot:
            subprocess.check_call([sys.executable,
                                   os.path.join(ROOT, "scripts/ppm2png.py"), ppm, a.shot])
            print("harness: shot %s" % a.shot, file=sys.stderr)
        monsend("quit")
        time.sleep(1.0)
    else:
        end = t0 + (a.secs or a.at + 10)
        until = re.compile(a.until.encode()) if a.until else None
        while time.time() < end:
            if until:
                with open(a.log, "rb") as f:
                    if until.search(f.read()):
                        break
            time.sleep(max(0.0, min(1.0 if until else end, end - time.time())))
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
