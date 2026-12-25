"""The NT26 4G modem of the Metalio E-Ink4 Plus, for plus-board.py: the
frames on its UART, MRDY and SRDY, the AT commands the kernel uses, and
behind them a network with a DHCP server that answers every ping.

What it does was read in the maker's firmware (uart_eth_modem.cc); no module
was at hand.  It takes a frame only while awake, and complains if one is not
acknowledged or if it is not told that it may sleep.
"""
import struct

MRDY, SRDY, TX, RX = 60, 3, 58, 59
MS = 1000000
MAC = bytes.fromhex("02005e100001")
GATEWAY, HOST = bytes((192, 168, 10, 1)), bytes((192, 168, 10, 2))
HELLO = bytes.fromhex("535049430204")
HELLO_ACK = bytes.fromhex("535049430180")


def checksum(b):
    b += b"\0" * (len(b) % 2)
    s = sum(struct.unpack(f"!{len(b)//2}H", b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


class Nt26:
    def __init__(self, drive, pulse, send, bad, sims, fresh):
        self.drive, self.pulse, self.send, self.bad = drive, pulse, send, bad
        self.sims = sims                    # is there a SIM in (external, internal)
        self.nat = not fresh                # configured before
        self.now = 0
        self.powered = 0                    # when it left the reset
        self.boot()
        self.slot = 0
        self.mrdy = 1
        self.awake = False                  # SRDY is low
        self.buf = b""
        self.queue = []                     # frames for the chip
        self.sent = None                    # when the one in the air left
        self.seq = 0
        self.pings = 0
        self.slept = 0

    def boot(self):
        self.radio = 1
        self.registered = None              # when it will be
        self.netdev = 0
        self.greeted = False

    def reset(self, at):
        """The expander's line went up at `at`, or down (None)."""
        self.powered = at and at + 1500*MS
        if at is None:
            self.boot()

    def srdy(self, low):
        if self.awake != low:
            self.awake = low
            self.drive(SRDY, 0 if low else 1)

    def level(self, level, now):
        """MRDY."""
        self.now = now
        rising = level and not self.mrdy
        self.mrdy = level
        if not level and self.powered and now >= self.powered:
            self.srdy(True)
            self.quiet = now
        if rising and self.sent is not None:
            self.sent = None                # its acknowledgement

    def tick(self, now):
        self.now = now
        if self.powered is None or now < self.powered:
            return
        if self.sent is not None and now - self.sent > 100*MS:
            self.bad("a frame of the modem was not acknowledged")
            self.sent = None
        if self.registered and now >= self.registered:
            self.registered = None
            self.radio = 2
            self.at('\r\n+CEREG: 1,"1A2B","0123ABCD",7\r\n')
        if self.queue:
            if not self.awake:
                self.srdy(True)
            elif not self.mrdy and self.sent is None:
                self.quiet = self.sent = now
                self.send(self.queue.pop(0))
        elif self.awake and self.mrdy and self.sent is None and now - self.quiet > 20*MS:
            self.srdy(False)
            self.slept += 1

    def frame(self, kind, data):
        h = bytes((len(data) & 0xFF, self.seq << 4 | len(data) >> 8, kind << 2))
        self.seq = (self.seq + 1) & 15
        s = sum(h)
        self.queue.append(h + bytes(((s >> 8 ^ s ^ 3) & 0xFF,)) + data)

    def at(self, text):
        self.frame(1, text.encode())

    def uart(self, data):
        """From the chip."""
        if self.powered is None or self.now < self.powered:
            return
        if not self.awake:
            self.bad("a frame for a modem that sleeps")
            return
        self.quiet = self.now
        self.buf += data
        while len(self.buf) >= 4:
            h = self.buf
            s = sum(h[:3])
            if h[3] != (s >> 8 ^ s ^ 3) & 0xFF:
                self.bad(f"a bad header: {h[:4].hex()}")
                self.buf = b""
                return
            n = 4 + (h[0] | (h[1] & 15) << 8)
            if len(h) < n:
                return
            self.buf = h[n:]
            self.pulse(SRDY, 1, [50000])
            if h[2] >> 2 & 3 == 1:
                self.command(h[4:n].decode("ascii", "replace"))
            else:
                self.packet(h[4:n])

    def command(self, text):
        if not text.endswith("\r"):
            self.bad(f"a command without its end: {text!r}")
        c = text.strip()
        out, ok = "", "OK"
        sim = self.sims[self.slot]
        if c == "AT+ECRST":
            self.boot()
            self.radio = 0
            self.powered = self.now + 1000*MS
            self.srdy(False)
            return
        if c == "AT+CFUN=0":
            self.radio, self.netdev, self.registered = 0, 0, None
            print("modem: radio off", flush=True)
        elif c == "AT+CFUN=1":
            print("modem: radio on", flush=True)
            self.radio = self.radio or 1
            if sim and self.radio == 1:
                self.registered = self.now + 2000*MS
        elif c == "AT+ECNETCFG?":
            out = '+ECNETCFG: "nat",%d' % self.nat
        elif c == 'AT+ECNETCFG="nat",1,"192.168.10.2"':
            self.nat = True
        elif c == "AT+CPIN?":
            out, ok = ("+CPIN: READY", "OK") if sim else ("", "+CME ERROR: 10")
        elif c == "AT+CEREG?":
            out = '+CEREG: 2,1,"1A2B","0123ABCD",7' if self.radio == 2 else "+CEREG: 2,2"
        elif c == "AT+ECNETDEVCTL?":
            out = f"+ECNETDEVCTL: 2,1,1,{self.netdev}"
        elif c == "AT+ECNETDEVCTL=2,1,1":
            if self.radio != 2 or not self.nat:
                self.bad("the network was started too early")
        elif c.startswith("AT+ECSIMCFG=SimSlot,"):
            if self.radio:
                self.bad("the SIM was changed with the radio on")
            self.slot = int(c[-1])
        elif c == "AT+ECSIMCFG?":
            out = f'+ECSIMCFG: "SimSlot",{self.slot}'
        elif c == "AT+CGMR":
            out = "+CGMR: \r\nNT26-SIMULATED"
        elif c == "AT+CGSN=1":
            out = '+CGSN: "000000000000000"'
        elif c == "AT+ECICCID":
            out = "+ECICCID: 8900000000000000000%d" % self.slot
        elif c == "AT+CSQ":
            out = "+CSQ: 20,99"
        elif c == "AT+COPS?":
            out = '+COPS: 0,0,"Simulated Net",7' if self.radio == 2 else "+COPS: 0"
        elif c not in ("AT", "AT+CEREG=2", 'AT+ECPCFG="usbCtrl",1', "AT+ECSCLKEX=1,3,30"):
            ok = "ERROR"
        self.at((f"\r\n{out}\r\n" if out else "") + f"\r\n{ok}\r\n")

    def packet(self, p):
        if p.startswith(HELLO):
            if len(p) != 12:
                self.bad("a wrong handshake")
            self.netdev = 1
            self.frame(0, HELLO_ACK)
            return
        if not self.netdev:
            self.bad("a packet before the network")
            return
        src, kind, d = p[6:12], p[12:14], p[14:]
        if kind == b"\x08\x06" and d[6:8] == b"\0\1" and d[24:28] == GATEWAY:
            self.frame(0, src + MAC + kind + d[:6] + b"\0\2" + MAC + GATEWAY + d[8:18])
        elif kind == b"\x08\0":
            hl = (d[0] & 15)*4
            total = int.from_bytes(d[2:4], "big")
            body = d[hl:total]
            if d[9] == 1 and body[:1] == b"\x08":
                self.pings += 1
                body = b"\0\0\0\0" + body[4:]
                body = body[:2] + checksum(body).to_bytes(2, "big") + body[4:]
                self.ip(src, 1, d[16:20], d[12:16], body)
            elif d[9] == 17 and body[2:4] == b"\0\x43":
                self.dhcp(src, body[8:])

    def ip(self, mac, proto, src, dst, body):
        h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(body), 0, 0, 64, proto, 0, src, dst)
        h = h[:10] + checksum(h).to_bytes(2, "big") + h[12:]
        self.frame(0, mac + MAC + b"\x08\0" + h + body)

    def dhcp(self, mac, q):
        i, kind = 240, 0
        while i < len(q) and q[i] != 255:
            if q[i] == 0:
                i += 1
                continue
            if q[i] == 53:
                kind = q[i+2]
            i += 2 + q[i+1]
        if kind not in (1, 3):
            return
        opts = bytes((53, 1, 2 if kind == 1 else 5, 54, 4)) + GATEWAY \
            + bytes((51, 4, 0, 1, 0x51, 0x80, 1, 4, 255, 255, 255, 0, 3, 4)) + GATEWAY \
            + bytes((6, 4)) + GATEWAY + b"\xff"
        r = b"\2\1\6\0" + q[4:8] + bytes(4) + bytes(4) + HOST + GATEWAY + bytes(4) \
            + q[28:44] + bytes(192) + q[236:240] + opts
        udp = struct.pack("!HHHH", 67, 68, 8 + len(r), 0) + r
        self.ip(mac, 17, GATEWAY, b"\xff"*4, udp)
