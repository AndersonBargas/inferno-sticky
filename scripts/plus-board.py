#!/usr/bin/env python3
"""The Metalio E-Ink4 Plus around the chip, for esp-emu --cosim-tcp:
the TCA9555 expander, the TPS65185 supply and the FT6336U touch controller.

    plus-board.py TOOLS PORT [--no-touch] [--tap SECONDS:X:Y ...]

TOOLS is the tools/ directory of github.com/espressif/esp-emulator, which has
the protocol.  X and Y are panel pixels, held upright: 684x1216.  A tap lasts
150 ms.  At the end it prints what the firmware did wrong, or `board: ok'.
"""
import argparse
import sys
import time

ap = argparse.ArgumentParser()
ap.add_argument("tools")
ap.add_argument("port", type=int)
ap.add_argument("--no-touch", action="store_true")
ap.add_argument("--tap", action="append", default=[])
args = ap.parse_args()
sys.path.insert(0, args.tools)
from cosim_tcp import wire                          # noqa: E402
from cosim_tcp.device import Device, Session        # noqa: E402

SDA, SCL, INT, XOE = 0, 1, 5, 18
EXPANDER, TPS, TOUCH = 0x20, 0x68, 0x38
VCOM, PWRUP, WAKEUP = 1, 2, 4                       # port 0
TOUCHRST = 4                                        # port 1
MS = 1000000


class Board(Device):
    name = "plus"

    def __init__(self):
        super().__init__(args)
        self.reg = {
            EXPANDER: {2: 0xFF, 3: 0xFF, 6: 0xFF, 7: 0xFF},
            TPS: {0x10: 0x65},
            TOUCH: {0xA3: 0x64, 0x9F: 0x26, 0xA4: 1},
        }
        self.ptr = dict.fromkeys(self.reg, 0)
        self.xoe = 0
        self.wrong = []
        self.powered = 0
        self.reset_at = None                        # when touch left reset
        self.events = []                            # (ns, point or None)
        for t in args.tap:
            at, x, y = t.split(":")
            at = int(float(at)*1000)*MS
            self.events += [(at, (int(x), int(y))), (at + 150*MS, None)]
        self.events.sort(key=lambda e: e[0])

    def claims(self):
        return [wire.gpio_claim(1 << INT, 1 << XOE)] + [
            wire.i2c_claim(a, SCL, SDA) for a in self.reg
            if a != TOUCH or not args.no_touch]

    def bad(self, what):
        self.wrong.append(f"{self.bus.now/1e9:.3f} s: {what}")

    def pins(self, port):
        x = self.reg[EXPANDER]
        return x[2 + port] & ~x[6 + port] & 0xFF

    def start(self, now):
        self.bus.drive(INT, 1)

    def tick(self, now):
        while self.events and self.events[0][0] <= now:
            _, point = self.events.pop(0)
            r = self.reg[TOUCH]
            if point:
                x, y = point
                r.update({2: 1, 3: 2 << 6 | x >> 8, 4: x & 0xFF, 5: y >> 8, 6: y & 0xFF})
            else:
                r.update({2: 0, 3: 1 << 6 | r[3] & 0xF})
            if r[0xA4] != 0:
                self.bad("a touch, and INT was not set up")
            self.bus.drive(INT, 0 if point else 1)

    def gpio(self, pin, level):
        if pin == XOE and level != self.xoe:
            self.xoe = level
            if level and not self.rails():
                self.bad("panel outputs on without supplies")

    def rails(self):
        up = VCOM | PWRUP | WAKEUP
        return self.pins(0) & up == up and self.reg[TPS].get(1) == 0x3F

    def i2c(self, t):
        if t.addr == TPS and not self.pins(0) & WAKEUP:
            return False, b""
        if t.addr == TOUCH:
            if self.reset_at is None or self.bus.now - self.reset_at < 290*MS:
                self.bad("touch used less than 300 ms after its reset")
        reg = self.reg[t.addr]
        if t.write:
            before = self.pins(0), self.pins(1)
            self.ptr[t.addr] = t.write[0]
            for b in t.write[1:]:
                reg[self.ptr[t.addr]] = b
                self.ptr[t.addr] += 1
            if t.addr == EXPANDER:
                self.expander(*before)
        if t.addr == EXPANDER:
            reg[0] = 0x80 if self.pins(0) & PWRUP else 0
        reg_pg = self.reg[TPS]
        reg_pg[0x0F] = 0xFA if self.rails() else 0
        out = bytes(reg.get(self.ptr[t.addr] + i, 0) for i in range(t.read_len))
        return True, out

    def expander(self, p0, p1):
        if p0 & PWRUP and not self.pins(0) & PWRUP and self.xoe:
            self.bad("supplies off with the panel outputs on")
        if not p0 & PWRUP and self.pins(0) & PWRUP:
            self.powered += 1
        if self.pins(1) & TOUCHRST and not p1 & TOUCHRST:
            self.reset_at = self.bus.now
        elif not self.pins(1) & TOUCHRST:
            self.reset_at = None

    def closed(self):
        if not self.powered:
            self.wrong.append("the panel never had supplies")
        if self.events:
            self.wrong.append("the emulator left before the last tap")
        for w in self.wrong:
            print("board:", w)
        print("board: ok" if not self.wrong else "board: FAIL", flush=True)


for i in range(100):
    try:
        session = Session(args.port, [Board()])
        break
    except OSError:
        time.sleep(0.05)
else:
    sys.exit("plus-board: no emulator")
sys.exit("\n".join(session.run()) or None)
