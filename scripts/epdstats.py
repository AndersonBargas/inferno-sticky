#!/usr/bin/env python3
"""Summarize the e-ink refreshes ("epd: r#N ..." lines) of Sticky UART logs.

    python3 scripts/epdstats.py uart.log ...            # summary per log
    python3 scripts/epdstats.py --table uart.log        # and one line per refresh
    python3 scripts/epdstats.py --compare old.log new.log
    python3 scripts/epdstats.py --strict uart.log       # exit 1 on a bad record

The kernel (os/reterminal-sticky/epd.c) prints three lines per completed
refresh: A, when and what was drawn (`gen= ... draw=`); B, where the time
went (`hash= ... total=`); C, the hashes of what was sent (`hi= lo=`).  The
fields are read by name, not by position, so a new one does not hide the
record; the logs of the older kernels, in Portuguese or without
`coalesced=', `sync=' and `prep=', are read too.

The phases, and the fields they come from:

    draw      first to last flush of the image            A draw
    coalesce  last flush to the start of the refresh      A wait
    prep      hash, compare and copy of the frame         B prep (hash, if old)
    init      reset and fills of the controller           B init
    build     the rows of the two planes                  B p0.b + p1.b
    spi       the two planes sent (and their hash)        B p0.s + p1.s
    wave      BUSY high: the waveform on the glass        B wave
    off       high voltage off, when it is in the refresh A off
    sync      0x26 brought in line with 0x24 (EPDWIN=1)   B sync
    total     the refresh, prep to sync                   B total
    latency   first flush to the image on the glass       draw+coalesce+total-sync

A refresh that nobody drew for (the clean of a quiet screen, dirty=0) has no
draw, coalesce or latency.  Percentiles are nearest-rank: with fewer than
100 samples P99 is the maximum.

Refreshes are never mixed across a target (panel, qemu, or model: the host
test scripts/test-epd.sh), a screen scale, a CPU clock or a scripts/epdbench.sh
workload.  The target comes from the boot messages; --target sets it for a
log that has none.
"""
import argparse
import math
import re
import sys

PHASES = ("draw", "coalesce", "prep", "init", "build", "spi", "wave", "off",
          "sync", "total", "latency")

STAMP = re.compile(r"\[ *\d+\.\d+\] ")
RECORD = re.compile(r"epd: r#(\d+) (.*)$")
# what is left of a record whose start was overwritten on the UART
TORN = re.compile(r"\bdraw=\d+us wait=|\bwave=\d+us (?:sync|total)=")
FIELD = re.compile(r"(\w+)=(\S+?)(\(([^)]*)\))?(?= |$)")
RECT = re.compile(r"\[(-?\d+) (-?\d+) (-?\d+) (-?\d+)\] ?")

# what a line must have; the rest is optional (older kernels)
NEEDA = ("gen", "dirty", "draw", "wait", "quiet")
NEEDB = ("hash", "init", "p0", "p1", "wave", "total")

BOOT = re.compile(r"ESP-ROM:esp32|\brst:0x|epd: SSD1677 800x480")
CPU = re.compile(r"\bcpu: (?:\d+ -> )?(\d+) MHz")
PROFILE = re.compile(r"\bpower: profile=(\w+) cpu=(\d+)")
SCALE = re.compile(r"screen: scale ([12])\b|epdbench: run .*\bscale=([12])\b")
VERSION = re.compile(r'drom: version="([^"]*)"')
BENCH = re.compile(r"epdbench: (\w+) ?(.*)$")
# the panel's flash is a W25Q256; the QEMU machine has another chip
JEDEC = re.compile(r"JEDEC id ([0-9a-f]{6})")
# scripts/qemu-session.py can miss that line; this one comes later
NOBUTTONS = re.compile(r"buttons: all three gpios at 0 .*QEMU")
MODEL = re.compile(r"^test-epd: ")

SKIPS = (
    ("same frame", re.compile(r"epd: framebuffer (?:same as the last|identico ao ultimo) refresh.*\bskip=(\d+)")),
    ("no pixel changed", re.compile(r"epd: (?:no change|sem mudanca) \(nchg=0\).*\bskip=(\d+)")),
)
CLEANING = re.compile(r"epd: (?:cleaning the glass|limpando o vidro)")
FAILED = re.compile(r"epd: refresh#\d+ failed \(([^)]*)\)|epd: softinit falhou")
STALL = re.compile(r"epd: WATCHDOG|epd: (?:BUSY timeout|timeout no BUSY)")


class Malformed(Exception):
    pass


def number(s, unit=""):
    if not s.endswith(unit):
        raise Malformed("%r without %r" % (s, unit))
    s = s[:len(s) - len(unit)] if unit else s
    if not re.fullmatch(r"-?\d+", s):
        raise Malformed("%r is not a number" % s)
    return int(s)


def fields(s):
    """`a=1 b=2us(x=3us y=4us)' -> {a: "1", b: "2us", b.x: "3us", b.y: "4us"}"""
    f = {}
    pos = 0
    s = s.strip()
    while pos < len(s):
        m = FIELD.match(s, pos)
        if m is None:
            raise Malformed("unexpected %r" % s[pos:pos + 24])
        f[m[1]] = m[2]
        for sub in (m[4] or "").split():
            k, eq, v = sub.partition("=")
            if not eq:
                raise Malformed("unexpected %r" % sub)
            f[m[1] + "." + k] = v
        pos = m.end()
        while pos < len(s) and s[pos] == " ":
            pos += 1
    return f


def need(f, names):
    for n in names:
        if n not in f:
            raise Malformed("no %s=" % n)


def parsea(s):
    m = RECT.search(s)
    if m is None:
        raise Malformed("no rectangle")
    f = fields(s[:m.start()] + s[m.end():])
    need(f, NEEDA)
    d = f["dirty"].split("+")
    if len(d) != 2:
        raise Malformed("dirty=%s" % f["dirty"])
    a = {"keys": tuple(f), "rect": tuple(int(v) for v in m.groups()),
         "gen": number(f["gen"]), "dirty": number(d[0]) + number(d[1]),
         "why": f.get("why", "?")}
    for k in ("draw", "wait", "quiet", "off"):
        a[k] = number(f.get(k, "0us"), "us")
    for k in ("part", "nchg", "coalesced", "cap"):
        a[k] = number(f[k]) if k in f else None
    return a


def parseb(s):
    f = fields(s)
    need(f, NEEDB)
    need(f, ("p0.b", "p0.s", "p1.b", "p1.s"))
    b = {"keys": tuple(f)}
    for k in ("hash", "init", "p0.b", "p0.s", "p1.b", "p1.s", "wave", "total",
              "sync", "prep"):
        b[k] = number(f[k], "us") if k in f else None
    return b


def parsec(s):
    if not re.fullmatch(r"hi=[0-9a-f]{1,8} lo=[0-9a-f]{1,8}"
                        r"(?: \((?:no|sem) fills\))?(?: spi=hw)?", s.strip()):
        raise Malformed("not `hi= lo='")
    return {"keys": (), "spi": "hw" if s.rstrip().endswith("spi=hw") else "bit-bang"}


class Refresh:
    """One refresh: its lines, and the conditions it ran in."""

    def __init__(self, n, cond):
        self.n = n
        self.cond = cond
        self.a = self.b = self.c = None

    def kind(self):
        # before EPDPARTIAL every refresh was a grey full
        return "partial" if self.a["part"] else "full"

    def phases(self):
        a, b = self.a, self.b
        p = {"prep": b["hash"] if b["prep"] is None else b["prep"],
             "init": b["init"], "build": b["p0.b"] + b["p1.b"],
             "spi": b["p0.s"] + b["p1.s"], "wave": b["wave"], "off": a["off"],
             "sync": b["sync"] or 0, "total": b["total"]}
        if a["dirty"] > 0:
            p["draw"] = a["draw"]
            p["coalesce"] = a["wait"]
            p["latency"] = a["draw"] + a["wait"] + b["total"] - p["sync"]
        return p


class Boot:
    """What the log says between two resets."""

    def __init__(self):
        self.refreshes = []
        self.seen = set()
        self.last = 0
        self.skips = {}
        self.longest = {}


class Log:
    def __init__(self, path, target=None):
        self.path = path
        self.boots = [Boot()]
        self.target = target
        self.cpu = self.profile = None
        self.scale = None
        self.workload = "-"
        self.malformed = []         # (line number, why, text)
        self.duplicates = 0
        self.cleanings = self.stalls = 0
        self.failures = {}
        self.versions = []
        self.bench = []             # the epdbench lines: flags, runs
        self.benchruns = self.benchends = 0
        self.modeltarget = False
        with open(path, errors="replace") as f:
            for i, line in enumerate(f, 1):
                self.line(i, line.rstrip("\r\n"))
        self.finish()

    def boot(self):
        return self.boots[-1]

    def newboot(self):
        if self.boot().refreshes or self.boot().seen:
            self.boots.append(Boot())
        self.scale = None
        self.cpu = self.profile = None
        self.workload = "-"

    def line(self, i, l):
        if BOOT.search(l) and "epd: SSD1677" not in l:
            self.newboot()
        m = RECORD.search(l)
        if m:
            self.record(i, int(m[1]), m[2], l)
            return
        body = STAMP.sub("", l)
        if TORN.search(body) and "epdbench:" not in body:
            self.malformed.append((i, "the start of the record is missing", l))
            return
        for name, r in SKIPS:
            m = r.search(l)
            if m:
                s = self.boot().skips
                s[name] = max(s.get(name, 0), int(m[1]))
                return
        if CLEANING.search(l):
            self.cleanings += 1
        elif FAILED.search(l):
            why = FAILED.search(l)[1] or "softinit"
            self.failures[why] = self.failures.get(why, 0) + 1
        elif STALL.search(l):
            self.stalls += 1
        elif PROFILE.search(l):
            m = PROFILE.search(l)
            self.profile, self.cpu = m[1], int(m[2])
        elif CPU.search(l):
            cpu = int(CPU.search(l)[1])
            if cpu != self.cpu:
                self.profile = None
            self.cpu = cpu
        elif VERSION.search(l):
            v = VERSION.search(l)[1]
            if v not in self.versions:
                self.versions.append(v)
        elif JEDEC.search(l) and self.target is None:
            self.target = "panel" if JEDEC.search(l)[1] == "ef4019" else "qemu"
        elif NOBUTTONS.search(l) and self.target is None:
            self.target = "qemu"
        elif MODEL.search(l):
            self.modeltarget = True
        if SCALE.search(l):
            m = SCALE.search(l)
            self.scale = int(m[1] or m[2])
        m = BENCH.search(l)
        if m:
            self.benchline(m[1], m[2])

    def benchline(self, what, rest):
        if what == "conf":
            if rest not in self.bench:
                self.bench.append(rest)
        elif what == "run":
            v = re.search(r"\bv=(\d+)", rest)
            self.workload = "epdbench v%s" % (v[1] if v else "?")
            self.benchruns += 1
        elif what == "end":
            self.workload = "-"
            self.benchends += 1

    def record(self, i, n, s, l):
        key = (n, s)
        if key in self.boot().seen:
            self.duplicates += 1    # the console log shown again
            return
        if re.match(r"(?:start|inicio) ", s):
            if n < self.boot().last:
                self.newboot()
            return
        try:
            if s.startswith("gen="):
                part, v = "a", parsea(s)
            elif s.startswith("hash="):
                part, v = "b", parseb(s)
            elif s.startswith("hi="):
                part, v = "c", parsec(s)
            else:
                raise Malformed("unknown record")
            # one kernel prints one format: fewer fields is a cut line
            longest = self.boot().longest.get(part, ())
            if n >= self.boot().last and len(v["keys"]) < len(longest) and \
                    longest[:len(v["keys"])] == v["keys"]:
                raise Malformed("cut after %s=" % v["keys"][-1])
        except Malformed as e:
            self.malformed.append((i, str(e), l))
            return
        if n < self.boot().last:
            self.newboot()
        b = self.boot()
        b.last = n
        b.seen.add(key)
        if len(v["keys"]) > len(b.longest.get(part, ())):
            b.longest[part] = v["keys"]
        r = b.refreshes[-1] if b.refreshes else None
        if r is None or r.n != n or getattr(r, part) is not None:
            r = Refresh(n, None)
            b.refreshes.append(r)
        setattr(r, part, v)
        r.cond = (self.scale, self.cpu, self.workload)
        r.profile = self.profile

    def finish(self):
        self.refreshes = [r for b in self.boots for r in b.refreshes if r.a and r.b]
        self.incomplete = sum(len(b.refreshes) for b in self.boots) - len(self.refreshes)
        self.boots = [b for b in self.boots if b.refreshes or b.skips]
        if self.target is None:
            self.target = "model" if self.modeltarget else "unknown"
        # the log says the scale only when it is not the default; a
        # drawing outside 400x240 also gives it away
        for b in self.boots:
            big = any(r.a and (r.a["rect"][2] > 400 or r.a["rect"][3] > 240)
                      for r in b.refreshes)
            for r in b.refreshes:
                scale, cpu, work = r.cond
                r.cond = (scale or (1 if big else 2), cpu, work)

    def groups(self):
        g = {}
        for r in self.refreshes:
            g.setdefault(r.cond, []).append(r)
        return g

    def ok(self):
        return bool(self.refreshes) and not self.malformed and not self.incomplete


def percentile(v, p):
    """Nearest rank: always one of the samples."""
    v = sorted(v)
    return v[max(0, math.ceil(p * len(v) / 100.0) - 1)]


def samples(refs):
    """phase -> its samples in us, only the phases that happen"""
    s = {}
    for r in refs:
        for k, v in r.phases().items():
            s.setdefault(k, []).append(v)
    return {k: s[k] for k in PHASES
            if k in s and (k not in ("off", "sync") or any(s[k]))}


def ms(us):
    return "%.1f" % (us / 1000.0)


def counts(d):
    return ", ".join("%s %s" % (k, d[k]) for k in sorted(d, key=lambda k: (-d[k], k)))


def count(items):
    d = {}
    for k in items:
        d[k] = d.get(k, 0) + 1
    return d


def condname(target, cond):
    scale, cpu, work = cond
    s = "%s, scale %d, %s" % (target, scale, "%d MHz" % cpu if cpu else "CPU clock unknown")
    return s + (", workload " + work if work != "-" else "")


def table(refs):
    print("  %5s %-7s %-7s %6s " % ("r#", "kind", "why", "nchg") +
          " ".join("%8s" % k for k in PHASES))
    for r in refs:
        p = r.phases()
        nchg = r.a["nchg"]
        print("  %5d %-7s %-7s %6s " % (r.n, r.kind(), r.a["why"],
                                        "-" if nchg is None else nchg) +
              " ".join("%8s" % (ms(p[k]) if k in p else "-") for k in PHASES))


def summary(log, showtable=False):
    print("== %s" % log.path)
    if log.versions:
        print("kernel: %s" % ", ".join(log.versions))
    for b in log.bench:
        print("workload: %s" % b)
    print("target %s; %d boot(s), %d refreshes" %
          (log.target, len(log.boots), len(log.refreshes)))
    if log.target == "unknown":
        print("  no boot messages: --target panel|qemu says where it ran")
    if log.target in ("qemu", "model"):
        print("  the waveform and the CPU time are simulated: not a measure of the panel")
    if log.benchruns != log.benchends:
        print("  WARNING: %d workload(s) started, %d finished" %
              (log.benchruns, log.benchends))
    skips = {}
    for b in log.boots:
        for k, v in b.skips.items():
            skips[k] = skips.get(k, 0) + v
    # the kernel prints the first three and then one in 100
    print("skipped: %s" % (", ".join("%s >= %d" % kv for kv in sorted(skips.items()))
                           if skips else "none logged"))
    if log.failures or log.stalls:
        print("failed: %s; timeouts and watchdog: %d" %
              (counts(log.failures) or "none", log.stalls))
    print("bad records: %d malformed, %d incomplete; %d repeated lines ignored" %
          (len(log.malformed), log.incomplete, log.duplicates))
    for i, why, l in log.malformed[:5]:
        print("  line %d: %s: %.100s" % (i, why, l.strip()))
    if len(log.malformed) > 5:
        print("  ... and %d more" % (len(log.malformed) - 5))

    for cond, refs in log.groups().items():
        print("\n-- %s" % condname(log.target, cond))
        prof = count(r.profile for r in refs if r.profile)
        if prof:
            print("profile: %s" % counts(prof))
        kinds = count(r.kind() for r in refs)
        print("refreshes: %d (%s)" % (len(refs), counts(kinds)))
        print("reasons: %s" % counts(count(r.a["why"] for r in refs)))
        why = count(r.a["why"] for r in refs)
        print("glass care: %d clean, %d reinforce; idle or forced (dirty=0): %d" %
              (why.get("clean", 0), why.get("reinf", 0),
               sum(r.a["dirty"] == 0 for r in refs)))
        co = [r.a["coalesced"] for r in refs if r.a["coalesced"] is not None]
        if co:
            print("flushes merged into another's image: %d" % sum(co))
        cap = sum(r.a["cap"] or 0 for r in refs)
        if cap:
            print("sent by maxwait, not by silence: %d" % cap)
        print("SPI: %s" % counts(count(r.c["spi"] if r.c else "?" for r in refs)))
        for kind in ("partial", "full"):
            sel = [r for r in refs if r.kind() == kind]
            if not sel:
                continue
            print("\n  %s refreshes (ms)" % kind)
            print("  %-9s %6s %9s %9s %9s %9s" % ("phase", "n", "P50", "P95", "P99", "max"))
            for k, v in samples(sel).items():
                print("  %-9s %6d %9s %9s %9s %9s" %
                      ((k, len(v)) + tuple(ms(percentile(v, p)) for p in (50, 95, 99, 100))))
            px = [r.a["nchg"] for r in sel if r.a["nchg"] is not None]
            # a full after boot or a failure does not count them
            px = [v for v in px if v > 0]
            if px:
                print("  %-9s %6d %9d %9d %9d %9d" %
                      (("pixels", len(px)) + tuple(percentile(px, p) for p in (50, 95, 99, 100))))
        if showtable:
            print()
            table(refs)
    print()


def compare(old, new):
    """The two logs side by side, only where the conditions are the same."""
    print("== before: %s\n== after:  %s" % (old.path, new.path))
    for name, log in (("before", old), ("after", new)):
        for b in log.bench:
            print("%s: %s" % (name, b))
        if log.malformed or log.incomplete:
            print("%s: %d malformed and %d incomplete records left out" %
                  (name, len(log.malformed), log.incomplete))
        if log.benchruns != log.benchends:
            print("WARNING: %s: %d workload(s) started, %d finished" %
                  (name, log.benchruns, log.benchends))
    if old.target != new.target:
        print("epdstats: not comparable: before ran on %s, after on %s" %
              (old.target, new.target), file=sys.stderr)
        return False
    go, gn = old.groups(), new.groups()
    common = [c for c in go if c in gn]
    for name, a, b in (("before", go, gn), ("after", gn, go)):
        for c in a:
            if c not in b:
                print("only in %s: %s (%d refreshes)" %
                      (name, condname(old.target, c), len(a[c])))
    if not common:
        print("epdstats: not comparable: no refresh in the same conditions",
              file=sys.stderr)
        return False
    for c in common:
        print("\n-- %s" % condname(old.target, c))
        if c[2] == "-":
            print("not the same workload: the drawing may explain a difference")
        for name, g in (("before", go), ("after", gn)):
            print("%-6s %d refreshes: %s; %s" %
                  (name, len(g[c]), counts(count(r.kind() for r in g[c])),
                   counts(count(r.a["why"] for r in g[c]))))
        for kind in ("partial", "full"):
            so, sn = (samples([r for r in g[c] if r.kind() == kind]) for g in (go, gn))
            if not so or not sn:
                continue
            print("\n  %-9s %11s   %s" % (kind, "n", "   ".join(
                "%-24s" % ("P%d before/after (ms)" % p) for p in (50, 95, 99))))
            for k in PHASES:
                if k not in so or k not in sn:
                    continue
                cols = []
                for p in (50, 95, 99):
                    x, y = percentile(so[k], p), percentile(sn[k], p)
                    d = "%+.0f%%" % (100.0 * (y - x) / x) if x else "-"
                    cols.append("%8s %8s %6s" % (ms(x), ms(y), d))
                print("  %-9s %5d/%-5d   %s" % (k, len(so[k]), len(sn[k]), "   ".join(cols)))
    print()
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+", metavar="LOG")
    ap.add_argument("--table", action="store_true", help="one line per refresh too")
    ap.add_argument("--compare", action="store_true", help="two logs: before and after")
    ap.add_argument("--strict", action="store_true",
                    help="exit 1 on a malformed or incomplete record")
    ap.add_argument("--target", choices=("panel", "qemu", "model"),
                    help="where the logs ran, when they do not say it")
    a = ap.parse_args()
    if a.compare and len(a.logs) != 2:
        ap.error("--compare takes two logs")
    logs = [Log(p, a.target) for p in a.logs]
    status = 0
    if a.compare:
        if not compare(*logs):
            status = 1
    else:
        for l in logs:
            summary(l, a.table)
    for l in logs:
        if not l.refreshes:
            print("epdstats: %s: no complete refresh record" % l.path, file=sys.stderr)
            status = 1
        elif a.strict and not l.ok():
            print("epdstats: %s: %d malformed and %d incomplete records" %
                  (l.path, len(l.malformed), l.incomplete), file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except BrokenPipeError:
        sys.exit(1)
