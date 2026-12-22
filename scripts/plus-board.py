#!/usr/bin/env python3
"""The Metalio E-Ink4 Plus around the chip, for esp-emu --cosim-tcp:
the TCA9555 expander with its keys, the TPS65185 supply, the FT6336U touch
controller and the front light.

    plus-board.py TOOLS PORT [--no-touch] [--tap SECONDS:X:Y[:MS] ...]
                  [--key SECONDS:NAME[:MS] ...]

TOOLS is the tools/ directory of github.com/espressif/esp-emulator, which has
the protocol.  X and Y are panel pixels, held upright: 684x1216.  A tap or a
key (volup, voldown, power) lasts 150 ms, or MS; home, back and next are taps
at 100, 200 and 300:1600.  SECONDS are of the emulated clock, from the start,
or written +SECONDS from when the firmware sets the light to warm only, which
a test does when it is ready for them.  It prints what the light does, and at the end what
the firmware did wrong, or `board: ok'.
"""
import argparse
import sys
import time

ap = argparse.ArgumentParser()
ap.add_argument("tools")
ap.add_argument("port", type=int)
ap.add_argument("--no-touch", action="store_true")
ap.add_argument("--tap", action="append", default=[])
ap.add_argument("--key", action="append", default=[])
args = ap.parse_args()
sys.path.insert(0, args.tools)
from cosim_tcp import wire                          # noqa: E402
from cosim_tcp.device import Device, Session        # noqa: E402

SDA, SCL, XINT, INT, COOL, WARM, XOE = 0, 1, 2, 5, 6, 7, 18
EXPANDER, TPS, TOUCH = 0x20, 0x68, 0x38
VCOM, PWRUP, WAKEUP = 1, 2, 4                       # port 0
TOUCHRST = 4                                        # port 1
KEYS = {"volup": 1, "voldown": 2, "power": 0x80}
MAXDUTY = 0.10                                      # of each LED, by the maker
MS = 1000000


class Board(Device):
    name = "plus"

    def __init__(self):
        super().__init__(args)
        self.reg = {
            EXPANDER: {1: 0xFF, 2: 0xFF, 3: 0xFF, 6: 0xFF, 7: 0xFF},
            TPS: {0x10: 0x65},
            TOUCH: {0xA3: 0x64, 0x9F: 0x26, 0xA4: 1},
        }
        self.ptr = dict.fromkeys(self.reg, 0)
        self.xoe = 0
        self.wrong = []
        self.powered = 0
        self.reset_at = None                        # when touch left reset
        self.unread = set()                         # expander ports changed
        self.light = {COOL: 0.0, WARM: 0.0}
        self.events = []                            # (ns, what, value)
        self.later = []                             # the same, for +SECONDS
        for t in args.tap:
            at, x, y, *ms = t.split(":")
            self.press(at, ms, self.touch, (int(x), int(y)), None)
        for t in args.key:
            at, name, *ms = t.split(":")
            self.press(at, ms, self.key, (KEYS[name], True), (KEYS[name], False))
        self.events.sort(key=lambda e: e[0])
        self.later.sort(key=lambda e: e[0])

    def press(self, at, ms, what, on, off):
        events = self.later if at[0] == "+" else self.events
        at = int(float(at)*1000)*MS
        events += [(at, what, on), (at + int(*ms or [150])*MS, what, off)]

    def claims(self):
        pwm = wire.field(3, wire.varint(1 << COOL | 1 << WARM))
        gpio = wire.field(1, wire.varint(1 << INT | 1 << XINT)) \
            + wire.field(2, wire.varint(1 << XOE)) + pwm
        return [wire.ld(1, gpio)] + [
            wire.i2c_claim(a, SCL, SDA) for a in self.reg
            if a != TOUCH or not args.no_touch]

    def bad(self, what):
        self.wrong.append(f"{self.bus.now/1e9:.3f} s: {what}")

    def pins(self, port):
        x = self.reg[EXPANDER]
        return x[2 + port] & ~x[6 + port] & 0xFF

    def start(self, now):
        self.bus.drive(INT, 1)
        self.bus.drive(XINT, 1)

    def tick(self, now):
        while self.events and self.events[0][0] <= now:
            _, what, value = self.events.pop(0)
            what(value)

    def touch(self, point):
        r = self.reg[TOUCH]
        if point:
            x, y = point
            r.update({2: 1, 3: 2 << 6 | x >> 8, 4: x & 0xFF, 5: y >> 8, 6: y & 0xFF})
        else:
            r.update({2: 0, 3: 1 << 6 | r[3] & 0xF})
        if r[0xA4] != 0:
            self.bad("a touch, and INT was not set up")
        self.bus.drive(INT, 0 if point else 1)

    def key(self, value):
        bit, down = value
        r = self.reg[EXPANDER]
        self.inputs(1, r[1] & ~bit if down else r[1] | bit)

    def inputs(self, port, v):
        """The expander's inputs: INT is low until the changed port is read."""
        r = self.reg[EXPANDER]
        if r.get(port, 0) != v:
            r[port] = v
            self.unread.add(port)
            self.bus.drive(XINT, 0)

    def pwm(self, pin, period, high):
        duty = high/period if period else 0.0
        if duty == self.light[pin]:
            return
        self.light[pin] = duty
        if duty > MAXDUTY:
            self.bad(f"front light at {duty:.0%}")
        print(f"light: cool {self.light[COOL]:.1%} warm {self.light[WARM]:.1%}", flush=True)
        if self.light[COOL] == 0 and self.light[WARM] > 0:
            self.events += [(self.bus.now + at, *e) for at, *e in self.later]
            self.later = []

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
            self.inputs(0, 0x80 if self.pins(0) & PWRUP else 0)
        reg_pg = self.reg[TPS]
        reg_pg[0x0F] = 0xFA if self.rails() else 0
        got = range(self.ptr[t.addr], self.ptr[t.addr] + t.read_len)
        out = bytes(reg.get(i, 0) for i in got)
        if t.addr == EXPANDER and self.unread:
            self.unread -= set(got)
            if not self.unread:
                self.bus.drive(XINT, 1)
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
        if self.events or self.later:
            self.wrong.append("the emulator left before the last tap")
        for w in self.wrong:
            print("board:", w)
        print("board: ok" if not self.wrong else "board: FAIL", flush=True)


class Bus(Session):
    def frame(self, topic, payload):
        super().frame(topic, payload)
        state = wire.decode(payload).get(12)        # PwmState
        if state is not None:
            state = wire.decode(state)
            self.each("pwm", state[1], state.get(2, 0), state.get(3, 0))


for i in range(100):
    try:
        session = Bus(args.port, [Board()])
        break
    except OSError:
        time.sleep(0.05)
else:
    sys.exit("plus-board: no emulator")
sys.exit("\n".join(session.run()) or None)
