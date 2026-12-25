#!/usr/bin/env python3
"""The Metalio E-Ink4 Plus around the chip, for esp-emu --cosim-tcp:
the TCA9555 expander with its keys, the TPS65185 supply, the FT6336U touch
controller, the front light, the battery's gauge, the charger and the 4G
modem (nt26.py).

    plus-board.py TOOLS PORT [--no-touch] [--tap SECONDS:X:Y[:MS] ...]
                  [--key SECONDS:NAME[:MS] ...] [--battery MV:MA]
                  [--gauge bq27220|cx2271] [--modem none|new|used]

TOOLS is the tools/ directory of github.com/espressif/esp-emulator, which has
the protocol.  X and Y are panel pixels, held upright: 684x1216.  A tap or a
key (volup, voldown, power) lasts 150 ms, or MS; home, back and next are taps
at 100, 200 and 300:1600.  SECONDS are of the emulated clock, from the start,
or written +SECONDS from when the firmware sets the light to warm only, which
a test does when it is ready for them.  A new modem has yet to be set up; its
SIM is the internal one, and the external slot is empty.  It prints what the light does and when
it is told to turn off, which it does not, as with a cable; and at the end
what the firmware did wrong, or `board: ok'.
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
ap.add_argument("--battery", default="3900:-150")
ap.add_argument("--gauge", choices=("bq27220", "cx2271"), default="bq27220")
ap.add_argument("--modem", choices=("none", "new", "used"), default="none")
args = ap.parse_args()
sys.path.insert(0, args.tools)
from cosim_tcp import wire                          # noqa: E402
from cosim_tcp.device import Device, Session        # noqa: E402
import nt26                                         # noqa: E402

SDA, SCL, XINT, INT, COOL, WARM, XOE = 0, 1, 2, 5, 6, 7, 18
EXPANDER, TPS, TOUCH = 0x20, 0x68, 0x38
BQ27220, CX2271, CHARGER = 0x55, 0x18, 0x6B
VCOM, PWRUP, WAKEUP = 1, 2, 4                       # port 0
TOUCHRST, OFFPULSE = 4, 8                           # port 1
PULSES = 15                                         # turn the board off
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
        mv, ma = map(int, args.battery.split(":"))
        if args.gauge == "bq27220":
            v, c = mv.to_bytes(2, "little"), ma.to_bytes(2, "little", signed=True)
            self.reg[BQ27220] = {8: v[0], 9: v[1], 12: c[0], 13: c[1]}
        else:                                       # asleep until told
            v = (0x8000 | round(mv/0.73242)).to_bytes(2, "big")
            c = round(ma*10/3.662).to_bytes(2, "big", signed=True)
            self.reg[CX2271] = {0: 1, 9: 2, 2: v[0], 3: v[1], 14: c[0], 15: c[1]}
        # what a chip of its kind starts with: 2 A, a 40 s watchdog
        status = 1 << 3 | 1 if ma > 5 else 0
        self.reg[CHARGER] = {2: 0x55, 3: 6, 6: 0xF5, 7: 0x90, 0x16: 0xA1, 0x1E: status}
        self.pulses = 0
        self.ptr = dict.fromkeys(self.reg, 0)
        self.xoe = 0
        self.wrong = []
        self.powered = 0
        self.reset_at = None                        # when touch left reset
        self.unread = set()                         # expander ports changed
        self.light = {COOL: 0.0, WARM: 0.0}
        self.modem = None
        if args.modem != "none":
            self.modem = nt26.Nt26(
                lambda pin, v: self.bus.drive(pin, v),
                lambda pin, v, w: self.bus.send(wire.pulse_drive(self.bus.now, pin, v, w)),
                lambda b: self.bus.send(wire.ld(11, wire.ld(1, b))),
                self.bad, (False, True), args.modem == "new")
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
        drive, watch, uart = 1 << INT | 1 << XINT, 1 << XOE, []
        if self.modem:
            drive |= 1 << nt26.SRDY
            watch |= 1 << nt26.MRDY
            pins = wire.field(1, wire.varint(nt26.TX)) + wire.field(2, wire.varint(nt26.RX))
            uart = [wire.ld(4, pins)]
        gpio = wire.field(1, wire.varint(drive)) + wire.field(2, wire.varint(watch)) + pwm
        return [wire.ld(1, gpio)] + uart + [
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
        if self.modem:
            self.bus.drive(nt26.SRDY, 1)

    def tick(self, now):
        if self.modem:
            self.modem.tick(now)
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

    def uart(self, data):
        if self.modem:
            self.modem.uart(data)

    def gpio(self, pin, level):
        if pin == nt26.MRDY and self.modem:
            self.modem.level(level, self.bus.now)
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
            if t.addr == CX2271 and t.write[0] == 8 and reg[8] == 6:
                if reg.get(0x90) == 0 and reg.get(0x91) == 0x55:
                    reg[9] = 0x10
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
        if self.pins(1) & OFFPULSE and not p1 & OFFPULSE:
            self.pulses += 1
            if self.pulses % PULSES == 1:
                if self.pins(0) & (VCOM | PWRUP | WAKEUP) or self.xoe:
                    self.bad("turned off with the panel's supplies on")
                if any(self.light.values()):
                    self.bad("turned off with the light on")
                if not self.reg[EXPANDER][1] & KEYS["power"]:
                    self.bad("turned off with the power key down")
            if self.pulses == PULSES:
                print("board: off", flush=True)
        if p0 & PWRUP and not self.pins(0) & PWRUP and self.xoe:
            self.bad("supplies off with the panel outputs on")
        if not p0 & PWRUP and self.pins(0) & PWRUP:
            self.powered += 1
        if self.pins(1) & TOUCHRST and not p1 & TOUCHRST:
            self.reset_at = self.bus.now
        elif not self.pins(1) & TOUCHRST:
            self.reset_at = None
        if self.modem:
            self.modem.reset(self.reset_at)

    def closed(self):
        c = self.reg[CHARGER]
        ma = 80*(c[2] >> 6 | (c[3] & 0xF) << 2), 20*(c[6] >> 4 | (c[7] & 0xF) << 4)
        if ma != (960, 960) or c[0x16] != 0xA0 or (c[2] & 0x3F, c[6] & 0xF, c[7] >> 4) != (0x15, 5, 9):
            self.wrong.append(f"the charger was left at {ma} mA, {c}")
        if not self.powered:
            self.wrong.append("the panel never had supplies")
        if self.events or self.later:
            self.wrong.append("the emulator left before the last tap")
        if self.modem:
            print(f"modem: {self.modem.pings} pings, slept {self.modem.slept} times")
        for w in self.wrong:
            print("board:", w)
        print("board: ok" if not self.wrong else "board: FAIL", flush=True)


class Bus(Session):
    def frame(self, topic, payload):
        super().frame(topic, payload)
        msg = wire.decode(payload)
        if 10 in msg:                               # UartTx
            self.each("uart", wire.decode(msg[10]).get(2, b""))
        state = msg.get(12)                         # PwmState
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
