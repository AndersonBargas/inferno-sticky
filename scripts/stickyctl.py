#!/usr/bin/env python3
"""Drive the Sticky over its USB cable: touches, keys, screenshots, the monitor.

    ./scripts/stickyctl.py -p /dev/cu.usbmodemXXXX tap 15 224 wait 2 shot menu.png
    ./scripts/stickyctl.py -p PORT tap 15 224 wait 2 tap 30 70 until 'join client' type 'date'
    ./scripts/stickyctl.py -p PORT drag 200 180 200 60
    ./scripts/stickyctl.py -p PORT monitor 'h; p; l; r'          # it does not answer: why?
    ./scripts/stickyctl.py -p 127.0.0.1:5555 ...       # QEMU, -serial tcp:...

The steps run in order:

    tap X Y [hold MS]     press, hold (150 ms) and release
    drag X0 Y0 X1 Y1      press, slide and release
    type TEXT             TEXT and Enter, to the window with the focus
    shot FILE.png         what the system has drawn (Ctrl-P); .pgm without Pillow
    wait SECONDS
    until REGEX           wait for a console line, from the start of the last
                          tap, drag or type on (--timeout, 30 s)
    monitor COMMANDS      stop the system, give the kernel's monitor these
                          commands, with ; between them, and let it go on
                          (docs/monitor.md; ? lists them)

X and Y are pixels of the logical screen: 400x240 at scale 2, 800x480 at
scale 1.  No shell needs to be open: the kernel takes the touches itself
(os/esp32s3/uart.c, ptrline).

A touch enters after the driver of the touch chip, and a shot is the
framebuffer, not the glass: neither says anything about the GT911 or the
panel.  Nothing else may have the port open, nor a program /dev/eia0.  What
the console says goes to stdout; exit status 1 if a step fails.
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Failed(Exception):
    pass


SILENT = """no answer from the monitor.  Asleep, off, or no cable: a kernel that
runs answers, and one stuck with interrupts off is reset within seconds.  If the
last line on the console begins with "sleep:", it sleeps: press a button"""


def openserial(name, baud):
    """Open the port without a reset.

    The open(2) raises DTR and RTS, and RTS without DTR is the reset of the
    board.  pyserial lowers DTR first and RTS after it, which passes through
    that state: here both fall in one ioctl.  Without HUPCL the close leaves
    them alone too.
    """
    import fcntl
    import struct
    import termios

    import serial

    class Serial(serial.Serial):
        def _update_dtr_state(self):
            if self._dtr_state or self._rts_state:
                return super()._update_dtr_state()
            fcntl.ioctl(self.fd, termios.TIOCMBIC,
                        struct.pack("I", termios.TIOCM_DTR | termios.TIOCM_RTS))

    ser = Serial(None, baud, timeout=0.1, write_timeout=5)
    ser.dtr = False
    ser.rts = False
    ser.port = name
    ser.open()
    attr = termios.tcgetattr(ser.fd)
    attr[2] &= ~termios.HUPCL
    termios.tcsetattr(ser.fd, termios.TCSANOW, attr)
    return ser


class Port:
    """a serial port, or host:port"""

    def __init__(self, name, baud=115200):
        m = re.fullmatch(r"([\w.-]+):(\d+)", name)
        self.sock = self.ser = None
        if m:
            self.sock = socket.create_connection((m.group(1), int(m.group(2))), 10)
            self.sock.settimeout(0.1)
            return
        self.ser = openserial(name, baud)

    def read(self):
        if self.ser:
            return self.ser.read(max(1, self.ser.in_waiting))
        try:
            b = self.sock.recv(4096)
        except socket.timeout:
            return b""
        if not b:
            raise OSError("connection closed")
        return b

    def write(self, b):
        if self.ser:
            self.ser.write(b)
            self.ser.flush()
        else:
            self.sock.sendall(b)


class Sticky:
    def __init__(self, port, echo=None, timeout=30):
        self.port = port
        self.echo = echo
        self.timeout = timeout
        self.out = b""
        self.mark = 0
        self.error = None
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        while True:
            try:
                b = self.port.read()
            except Exception as e:
                self.error = e
                return
            if b:
                b = b.replace(b"\r", b"")
                self.out += b
                if self.echo:
                    self.echo.write(b)
                    self.echo.flush()

    def until(self, regex, start=None, timeout=None):
        """wait for regex in what came since start (default: the last action)"""
        if isinstance(regex, str):
            regex = regex.encode()
        start = self.mark if start is None else start
        end = time.time() + (timeout or self.timeout)
        while True:
            over = self.error is not None or time.time() > end
            m = re.search(regex, self.out[start:], re.M)
            if m:
                return m
            if over:
                raise Failed("%s: %r" % (self.error or "timeout", regex.decode()))
            time.sleep(0.02)

    def touch(self, x, y, b):
        self.port.write(b"\x1f%d %d %d\n" % (x, y, b))

    def button(self, x, y, b):
        """a press or a release, which the kernel confirms"""
        start = len(self.out)
        self.touch(x, y, b)
        m = self.until(rb"uart: (touch (down|up) (\d+) (\d+)|bad touch.*)\n", start, 5)
        want = b"touch %s %d %d" % (b"down" if b else b"up", x, y)
        if m.group(1) != want:
            raise Failed("touch %d %d: %s" % (x, y, m.group(1).decode()))

    def tap(self, x, y, hold=150):
        self.mark = len(self.out)
        self.button(x, y, 1)
        time.sleep(hold/1000)
        self.button(x, y, 0)

    def drag(self, x0, y0, x1, y1, steps=8):
        self.mark = len(self.out)
        self.button(x0, y0, 1)
        for i in range(1, steps+1):
            time.sleep(0.05)
            self.touch(x0 + (x1-x0)*i//steps, y0 + (y1-y0)*i//steps, 1)
        time.sleep(0.1)
        self.button(x1, y1, 0)

    def type(self, text):
        self.mark = len(self.out)
        data = (text + "\n").encode()
        for i in range(0, len(data), 64):  # the kernel's ring has 1 KB
            self.port.write(data[i:i+64])
            time.sleep(0.02)

    def shot(self, file):
        start = len(self.out)
        self.port.write(b"\x10")
        dump = self.until(rb"^FBSTART [^F]*FBEND\n", start).group(0)
        with tempfile.NamedTemporaryFile(suffix=".log") as f:
            f.write(dump)
            f.flush()
            r = subprocess.run([sys.executable, os.path.join(ROOT, "scripts/fbdump2png.py"),
                                f.name, file], capture_output=True, text=True)
        if r.returncode:
            raise Failed("shot: " + r.stderr.strip())
        return r.stdout.strip()

    def monitor(self, cmds):
        self.mark = start = len(self.out)
        time.sleep(1.2)  # it opens only after a second of silence
        self.port.write(b"\x1fmonitor\r")
        try:
            self.until(rb"^mon> ", start, 6)
        except Failed:
            raise Failed(SILENT)
        for c in cmds.split(";"):
            c = c.strip()
            if c in ("", "c"):
                continue
            start = len(self.out)
            self.port.write(c.encode() + b"\r")
            if c == "reboot":
                self.until(rb"^monitor: restarting\n", start, 5)
                return
            self.until(rb"^mon> ", start, 20)
        start = len(self.out)
        self.port.write(b"c\r")
        self.until(rb"^monitor: the system goes on\n", start, 5)


ARGS = {"tap": 2, "drag": 4, "type": 1, "shot": 1, "wait": 1, "until": 1, "monitor": 1}


def parse(words):
    steps = []
    w = list(words)
    while w:
        name = w.pop(0)
        if name not in ARGS or len(w) < ARGS[name]:
            raise ValueError("bad step: %s" % name)
        a = [w.pop(0) for _ in range(ARGS[name])]
        if name in ("tap", "drag"):
            a = [int(v) for v in a]
        elif name == "wait":
            a = [float(a[0])]
        if name == "tap" and len(w) >= 2 and w[0] == "hold":
            w.pop(0)
            a.append(int(w.pop(0)))
        steps.append((name, a))
    return steps


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", required=True, help="serial port, or host:port")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("--timeout", type=float, default=30, help="for until and shot")
    ap.add_argument("-q", "--quiet", action="store_true", help="do not show the console")
    ap.add_argument("steps", nargs="+", metavar="step")
    a = ap.parse_args()
    try:
        steps = parse(a.steps)
    except ValueError as e:
        ap.error(str(e))
    s = Sticky(Port(a.port, a.baud), None if a.quiet else sys.stdout.buffer, a.timeout)
    for name, args in steps:
        try:
            r = time.sleep(*args) if name == "wait" else getattr(s, name)(*args)
        except Failed as e:
            sys.exit("stickyctl: %s: %s" % (name, e))
        if name == "shot":
            print("stickyctl: " + r, file=sys.stderr)


if __name__ == "__main__":
    main()
