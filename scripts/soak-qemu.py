#!/usr/bin/env python3
"""Soak test: the Sticky image in QEMU for hours, opening and closing things.

The smoke test (scripts/smoke-qemu.sh) boots, taps a few things and stops
after a minute and a half; what brought the device down was memory that
went away a little at a time.  This one keeps the image running, repeats
the same round of use over and over, reads the memory with everything
closed at the end of each round, and fails when the readings climb.

    python3 scripts/soak-qemu.py --minutes 120
    python3 scripts/soak-qemu.py --rounds 8 --img out/reterminal-sticky/flash.bin
    python3 scripts/soak-qemu.py --rounds 8 --steps board      # one step only

One round (scripts/soak-cycle.sh, typed into a shell window and run there):
memory, tasks, about, a second shell and acme, each opened and killed; the
on-screen keyboard shown and hidden; Virgil opened from the tray, every
page visited, the Board left open for a while, the wallpaper changed twice
and removed; then a rest and the reading.

What is read, from the kernel's own lines on the UART:

    beat: ... mem=493KB/1900 ram=9/28K psram=856/7792K procs=14/64 ...
    /dev/memory (main, heap and image pools), ps

The verdict, over the rounds after the warm-up ones (--warmup):

    in use   main+heap+image in use at rest must not climb: the fitted
             slope stays under --max-slope KB a round, and the slope times
             the number of rounds under --max-growth KB
    handed   what the allocator handed out (SRAM+PSRAM) must not climb
             more than --max-handed KB: the main pool fragments for the
             first hour (free space spread over arenas it cannot give
             back) and then holds, so this limit is the wider one
    procs    the number of processes at rest must not end above where it
             started (a program that did not die)
    alive    no panic, no Dis exception, the console loop never stalls,
             and every round ends

Files, in --out (default out/soak): uart.log, samples.csv, report.md,
ps-first.txt / ps-last.txt (the processes at rest, first and last round),
final.png.  Exit status 0 pass, 1 fail, 2 could not run.
"""

import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = os.environ.get("QEMU", os.path.join(ROOT, "qemu/build/bin/qemu-system-xtensa"))

# 400x240 logical coordinates, the same as in smoke-qemu.sh: when the
# start menu or the bar changes, both change
START = (15, 224)       # the start menu button
SHELL = (30, 70)        # its "shell" item (apps, kill, shell: the third row)
KBD = (318, 224)        # the keyboard button on the bar
KBDHIDE = (370, 226)    # the keyboard's hide key
TRAY = (370, 226)       # the tray (opens Virgil)

STAMP = re.compile(r"^\[ *\d+\.\d{6}\] ")
BEAT = re.compile(r"beat: (\d+) .*mem=(\d+)KB/(\d+) ram=(\d+)/(\d+)K psram=(\d+)/(\d+)K "
                  r"procs=(\d+)/(\d+) (?:cpu=(\d+)% )?vm=(\d+)%")
POOL = re.compile(r"^\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(main|heap|image)\s*$")
TAG = re.compile(r"^0x([0-9a-f]{8})\s+(\d+)\s+(\d+)\s*$")
BAD = re.compile(r"panic|deadlock:|link typecheck|[Bb]roken:|exception|[Ff]atal|out of memory|no memory|"
                 r"no executable memory|beat: ALERT the console loop")


class Guest:
    """QEMU with the UART and the monitor on unix sockets."""

    def __init__(self, img, psram, logpath):
        self.dir = tempfile.mkdtemp(prefix="soak-")
        us, ms = os.path.join(self.dir, "uart"), os.path.join(self.dir, "mon")
        cmd = [QEMU, "-nographic", "-machine", "esp32s3", "-m", "%sM" % psram,
               "-drive", "file=%s,if=mtd,format=raw" % img,
               "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true",
               "-chardev", "socket,id=uart,path=%s,server=on,wait=off" % us,
               "-serial", "chardev:uart",
               "-monitor", "unix:%s,server=on,wait=off" % ms,
               "-global", "driver=ssi_psram,property=is_octal,value=true"]
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        for _ in range(50):
            if os.path.exists(us) and os.path.exists(ms):
                break
            time.sleep(0.1)
        self.uart = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.uart.connect(us)
        self.mon = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.mon.connect(ms)
        self.log = open(logpath, "wb")
        self.lines = []             # (host time, text) of every UART line
        self.cond = threading.Condition()
        self.cx, self.cy = 400, 240
        threading.Thread(target=self._pump, daemon=True).start()
        threading.Thread(target=self._drain, daemon=True).start()
        self.monsend("")

    def _pump(self):
        buf = b""
        while True:
            try:
                data = self.uart.recv(4096)
            except OSError:
                break
            if not data:
                break
            self.log.write(data)
            self.log.flush()
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                text = raw.decode("utf-8", "replace").replace("\r", "")
                text = STAMP.sub("", text)
                with self.cond:
                    self.lines.append((time.time(), text))
                    self.cond.notify_all()

    def _drain(self):
        # nobody reads the monitor's answers; do not let them fill the socket
        while True:
            try:
                if not self.mon.recv(4096):
                    break
            except OSError:
                break

    def monsend(self, s):
        self.mon.sendall(s.encode() + b"\n")

    def tap(self, xy):
        px, py = xy[0] * 2, xy[1] * 2
        self.monsend("mouse_move %d %d" % (px - self.cx, py - self.cy))
        self.cx, self.cy = px, py
        time.sleep(0.4)
        self.monsend("mouse_button 1")
        time.sleep(0.2)
        self.monsend("mouse_button 0")

    def type(self, line):
        # the kernel polls a small UART FIFO: a few bytes at a time
        data = (line + "\n").encode()
        for i in range(0, len(data), 32):
            self.uart.sendall(data[i:i + 32])
            time.sleep(0.06)

    def wait(self, pattern, timeout, start=0):
        """Index after the first line from `start' on that matches, or -1."""
        rx = re.compile(pattern)
        end = time.time() + timeout
        i = start
        with self.cond:
            while True:
                while i < len(self.lines):
                    if rx.search(self.lines[i][1]):
                        return i + 1
                    i += 1
                left = end - time.time()
                if left <= 0 or self.proc.poll() is not None:
                    return -1
                self.cond.wait(min(left, 1.0))

    def shot(self, png):
        ppm = os.path.join(self.dir, "shot.ppm")
        self.monsend("screendump %s" % ppm)
        time.sleep(2.0)
        try:
            subprocess.check_call([sys.executable, os.path.join(ROOT, "scripts/ppm2png.py"), ppm, png])
        except (subprocess.CalledProcessError, OSError):
            pass

    def stop(self):
        try:
            self.monsend("quit")
        except OSError:
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.log.close()
        shutil.rmtree(self.dir, ignore_errors=True)


STEPS = ["memory", "todo", "about", "shell", "editor", "keyboard", "virgil", "charon", "chess"]
MORE = ["pages", "board", "wallpaper", "nothing"]   # parts of virgil, and a pause


def guest_script(hold, board, settle, steps, plain):
    """The lines of soak-cycle.sh, without comments, after the settings."""
    out = ["hold=%d" % hold, "board=%d" % board, "settle=%d" % settle,
           "steps=(%s)" % " ".join(steps), "plain=%d" % plain]
    with open(os.path.join(ROOT, "scripts/soak-cycle.sh")) as f:
        for line in f:
            line = line.rstrip()
            if line.strip() and not line.lstrip().startswith("#"):
                out.append(line)
    return out


def slope(ys):
    """Least-squares slope of ys against 0, 1, 2..."""
    n = len(ys)
    if n < 2:
        return 0.0
    mx, my = (n - 1) / 2.0, sum(ys) / float(n)
    den = sum((i - mx) ** 2 for i in range(n))
    return sum((i - mx) * (y - my) for i, y in enumerate(ys)) / den


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--img", default=os.path.join(ROOT, "out/reterminal-sticky/flash.bin"))
    ap.add_argument("--out", default=os.path.join(ROOT, "out/soak"))
    ap.add_argument("--minutes", type=float, default=120, help="how long to keep going")
    ap.add_argument("--rounds", type=int, default=0, help="stop after this many rounds (0: by the clock)")
    ap.add_argument("--warmup", type=int, default=2, help="rounds left out of the verdict")
    ap.add_argument("--max-growth", type=int, default=256,
                    help="KB the memory in use at rest may climb over the judged rounds")
    ap.add_argument("--max-handed", type=int, default=1024,
                    help="KB that what the allocator handed out may climb over the judged rounds")
    ap.add_argument("--max-slope", type=float, default=8,
                    help="KB a round the memory in use may climb (judged from 4 rounds on)")
    ap.add_argument("--plain", type=int, default=4,
                    help="every Nth round runs with the JIT off (0: none; default %(default)s)")
    ap.add_argument("--need-apps", action="store_true",
                    help="fail when a step finds its app missing from the image (the image of mksoakimage.sh has them)")
    ap.add_argument("--hold", type=int, default=12, help="seconds each program stays open")
    ap.add_argument("--board", type=int, default=30, help="seconds on Virgil's Board page")
    ap.add_argument("--settle", type=int, default=20, help="seconds of rest before the reading")
    ap.add_argument("--stall", type=int, default=120,
                    help="seconds without a word from the guest script before giving up")
    ap.add_argument("--steps", default=",".join(STEPS),
                    help="the steps of a round, to narrow a leak down (default %%(default)s; also %s)" % ", ".join(MORE))
    ap.add_argument("--elf", default="",
                    help="kernel.elf, to name the malloc callers (default: next to the image)")
    ap.add_argument("--psram", default="8")
    a = ap.parse_args()

    steps = [x for x in a.steps.replace(",", " ").split() if x]
    bad = [x for x in steps if x not in STEPS + MORE]
    if bad or not steps:
        print("soak: unknown step %s (there are: %s)" % (" ".join(bad), " ".join(STEPS + MORE)), file=sys.stderr)
        return 2
    if not os.path.isfile(a.img):
        print("soak: no image %s (scripts/build-all.sh)" % a.img, file=sys.stderr)
        return 2
    if not os.access(QEMU, os.X_OK):
        print("soak: %s missing (./qemu/build.sh)" % QEMU, file=sys.stderr)
        return 2
    os.makedirs(a.out, exist_ok=True)
    # the guest writes to /data (the wallpaper choice): work on a copy
    img = os.path.join(a.out, "flash.bin")
    shutil.copyfile(a.img, img)

    g = Guest(img, a.psram, os.path.join(a.out, "uart.log"))
    t0 = time.time()
    problems = []
    skipped = set()
    rounds = []     # one dict per finished round

    def say(s):
        print("soak: [%5.0fs] %s" % (time.time() - t0, s), flush=True)

    def setup():
        if g.wait(r"toolbar: menu last index", 180) < 0:
            return "the window system did not come up"
        time.sleep(8)
        at = len(g.lines)
        g.tap(START)
        time.sleep(3)
        g.tap(SHELL)
        if g.wait(r"wm: join client", 60, at) < 0:
            return "the start menu did not open a shell"
        time.sleep(6)
        script = guest_script(a.hold, a.board, a.settle, steps, a.plain)
        g.type("rm -f /tmp/soak")
        for line in script:
            g.type("echo '%s' >> /tmp/soak" % line.replace("'", "''"))
            time.sleep(0.25)
        time.sleep(1)
        at = len(g.lines)
        g.type("echo soak: lines `{wc -l < /tmp/soak} > '#c/cons'")
        i = g.wait(r"^soak: lines", 180, at)
        if i < 0:
            return "the shell window did not take the script"
        got = g.lines[i - 1][1].split()[-1]
        if got != str(len(script)):
            return "the script arrived with %s lines, not %d" % (got, len(script))
        # what the script and its programs print goes to the console (and
        # to uart.log), not to this window: its transcript would grow by
        # a few lines every round and count as memory that climbs
        g.type("sh /tmp/soak > '#c/cons' >[2=1] &")
        if g.wait(r"^soak: start", 120, at) < 0:
            return "the script did not start"
        return None

    err = setup()
    if err:
        say("FAIL " + err)
        g.shot(os.path.join(a.out, "final.png"))
        g.stop()
        tail(a.out)
        return 2
    say("script running; %s" % ("%d rounds" % a.rounds if a.rounds else "%.0f minutes" % a.minutes))

    # follow the script's lines
    pos = 0
    last_word = time.time()
    round_start = 0
    settle_at = None
    cur = None
    section = None
    deadline = t0 + a.minutes * 60
    done = False
    while not done:
        with g.cond:
            if pos >= len(g.lines):
                g.cond.wait(1.0)
            new = g.lines[pos:]
            pos = len(g.lines)
        if g.proc.poll() is not None:
            problems.append("QEMU exited")
            break
        if time.time() - last_word > a.stall:
            problems.append("round %d stopped: no line from the script for %d s" % (len(rounds) + 1, a.stall))
            break
        for idx, (when, text) in enumerate(new, pos - len(new)):
            if BAD.search(text):
                problems.append("line %d: %s" % (idx + 1, text.strip()[:160]))
                if len(problems) > 20:
                    done = True
            if text.startswith("soak: "):
                last_word = time.time()
                word = text[6:].strip()
                if word == "round":
                    round_start = idx
                    cur = {"t": when - t0, "pools": {}, "ps": [], "tags": {}, "plain": 0}
                    section = None
                elif word.startswith("gone "):
                    problems.append("round %d: %s exited on its own" % (len(rounds) + 1, word[5:]))
                elif word == "plain":
                    if cur is not None:
                        cur["plain"] = 1
                elif word.startswith("skip "):
                    if a.need_apps and word[5:] not in skipped:
                        problems.append("%s is not in this image" % word[5:])
                    skipped.add(word[5:])
                elif word == "tap tray":
                    threading.Thread(target=g.tap, args=(TRAY,), daemon=True).start()
                elif word == "tap keyboard":
                    def kbd():
                        g.tap(KBD)
                        time.sleep(6)
                        g.tap(KBDHIDE)
                    threading.Thread(target=kbd, daemon=True).start()
                elif word == "settle":
                    settle_at = idx
                elif word == "idle":
                    section = "ps"
                    # the lowest beat of the rest: the collector may be mid-sweep
                    beats = [BEAT.search(t) for _, t in g.lines[settle_at or round_start:idx]]
                    beats = [[int(v or -1) for v in m.groups()] for m in beats if m]
                    if cur is not None and beats:
                        b = min(beats, key=lambda v: (v[5] + v[3], v[1]))
                        cur.update(mem=b[1], live=b[2], sram=b[3], psram=b[5], procs=b[7], cpu=b[9], vmidle=b[10])
                elif word == "pools":
                    section = "pools"
                elif word == "tags":
                    section = "tags"
                elif word == "arenas":
                    # main's arenas (/dev/memarenas): kept in uart.log
                    section = "arenas"
                elif word == "end":
                    section = None
                    if cur is not None and "psram" in cur and len(cur["pools"]) == 3:
                        # the beat counts whatever the script had running;
                        # ps is the same picture every round
                        if cur["ps"]:
                            cur["procs"] = len(cur["ps"])
                        cur["secs"] = when - t0 - cur["t"]
                        rounds.append(cur)
                        r = cur
                        say("round %d%s: in use %d KB (main %d heap %d image %d), handed %d KB, %d procs, %.0f s" % (
                            len(rounds), " (no JIT)" if r["plain"] else "", r["inuse"], r["pools"]["main"], r["pools"]["heap"],
                            r["pools"]["image"], r["sram"] + r["psram"], r["procs"], r["secs"]))
                    else:
                        problems.append("round %d: no reading" % (len(rounds) + 1))
                    cur = None
                    if (a.rounds and len(rounds) >= a.rounds) or (not a.rounds and time.time() >= deadline):
                        done = True
                        break
            elif cur is not None and section == "pools":
                m = POOL.match(text)
                if m:
                    cur["pools"][m.group(8)] = (int(m.group(1)) + 1023) // 1024
                    cur["inuse"] = sum(cur["pools"].values())
            elif cur is not None and section == "tags":
                m = TAG.match(text)
                if m:
                    cur["tags"][int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)))
            elif cur is not None and section == "ps":
                if re.match(r"^\s*\d+\s+\d+\s+\S+", text):
                    cur["ps"].append(text.rstrip())

    g.shot(os.path.join(a.out, "final.png"))
    g.stop()
    return verdict(a, rounds, problems, skipped)


def tail(out, n=40):
    try:
        with open(os.path.join(out, "uart.log"), errors="replace") as f:
            print("---- last %d lines of uart.log" % n)
            print("".join(f.readlines()[-n:]))
    except OSError:
        pass


def procname(line):
    # ps: pid pgrp user time state size module
    f = line.split()
    return f[-1] if f else ""


def callers(a, judged):
    """main's blocks by malloc caller (/dev/memtags) that grew over the
    judged rounds: (pc, bytes more, blocks more, function) largest first.
    The file lists the 48 largest callers, so a caller that was not on
    the first list counts from zero."""
    if len(judged) < 2 or not judged[0]["tags"] or not judged[-1]["tags"]:
        return []
    t0, t1 = judged[0]["tags"], judged[-1]["tags"]
    out = []
    for pc, (b1, n1) in t1.items():
        b0, n0 = t0.get(pc, (0, 0))
        if b1 > b0 and n1 > n0:
            out.append([pc, b1 - b0, n1 - n0, ""])
    out.sort(key=lambda r: -r[1])
    out = out[:12]
    elf = a.elf or os.path.join(os.path.dirname(os.path.abspath(a.img)), "kernel.elf")
    tool = shutil.which("xtensa-esp32s3-elf-addr2line") or shutil.which("xtensa-esp-elf-addr2line")
    if out and tool and os.path.isfile(elf):
        try:
            # the tag is the return address: the call is the instruction before
            r = subprocess.run([tool, "-f", "-e", elf] + ["%#x" % (row[0] - 3) for row in out],
                               capture_output=True, text=True, timeout=60).stdout.split("\n")
            for i, row in enumerate(out):
                fn, where = r[2 * i], r[2 * i + 1]
                row[3] = "%s (%s)" % (fn, "/".join(where.split("/")[-2:]))
        except (OSError, subprocess.SubprocessError, IndexError):
            pass
    return out


def verdict(a, rounds, problems, skipped=()):
    out = a.out
    with open(os.path.join(out, "samples.csv"), "w") as f:
        f.write("round,start_s,secs,inuse_kb,main_kb,heap_kb,image_kb,handed_kb,sram_kb,psram_kb,"
                "pools_kb,live_blocks,procs,vm_idle_pct,cpu_pct,jit\n")
        for i, r in enumerate(rounds, 1):
            f.write("%d,%.0f,%.0f,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%s,%d\n" % (
                i, r["t"], r["secs"], r["inuse"], r["pools"]["main"], r["pools"]["heap"],
                r["pools"]["image"], r["sram"] + r["psram"], r["sram"], r["psram"],
                r["mem"], r["live"], r["procs"], r["vmidle"],
                "" if r["cpu"] < 0 else r["cpu"], 0 if r.get("plain") else 1))
    if rounds:
        for name, r in (("ps-first.txt", rounds[0]), ("ps-last.txt", rounds[-1])):
            with open(os.path.join(out, name), "w") as f:
                f.write("\n".join(r["ps"]) + "\n")

    judged = rounds[a.warmup:]
    fails = list(problems)
    rows = []
    if len(judged) < 3:
        fails.append("only %d rounds after the warm-up: not enough to judge (needs 3)" % len(judged))
    if len(judged) >= 2:
        n = len(judged)
        for label, key in (("in use (main+heap+image)", lambda r: r["inuse"]),
                           ("main", lambda r: r["pools"]["main"]),
                           ("heap", lambda r: r["pools"]["heap"]),
                           ("image", lambda r: r["pools"]["image"]),
                           ("handed out (SRAM+PSRAM)", lambda r: r["sram"] + r["psram"]),
                           ("live blocks", lambda r: r["live"]),
                           ("processes", lambda r: r["procs"])):
            ys = [key(r) for r in judged]
            s = slope(ys)
            rows.append((label, ys[0], ys[-1], min(ys), max(ys), s, s * (n - 1)))
        for label, first, last, lo, hi, s, climb in rows:
            limit = {"in use (main+heap+image)": a.max_growth,
                     "handed out (SRAM+PSRAM)": a.max_handed}.get(label)
            if limit is not None and climb > limit:
                fails.append("%s climbs: %+.1f KB a round, %+.0f KB over %d rounds (limit %d KB)" % (
                    label, s, climb, n, limit))
            elif label == "in use (main+heap+image)" and n >= 4 and s > a.max_slope:
                fails.append("%s climbs %+.1f KB a round (limit %g): %+.0f KB over %d rounds" % (
                    label, s, a.max_slope, climb, n))
        p0, p1 = judged[0]["procs"], judged[-1]["procs"]
        if p1 > p0:
            first = [procname(l) for l in judged[0]["ps"]]
            extra = []
            for l in judged[-1]["ps"]:
                nm = procname(l)
                if nm in first:
                    first.remove(nm)
                else:
                    extra.append(nm)
            fails.append("processes at rest went from %d to %d (new: %s)" % (
                p0, p1, ", ".join(extra) or "see ps-last.txt"))

    total = sum(r["secs"] for r in rounds)
    with open(os.path.join(out, "report.md"), "w") as f:
        f.write("### Soak test: %s\n\n" % ("FAIL" if fails else "pass"))
        f.write("%d rounds in %.0f minutes of guest use; the first %d are warm-up. Steps: %s.\n\n" % (
            len(rounds), total / 60.0, a.warmup, a.steps.replace(",", " ")))
        nplain = sum(1 for r in rounds if r.get("plain"))
        if nplain:
            f.write("%d of the rounds ran with the JIT off (--plain %d).\n\n" % (nplain, a.plain))
        if skipped:
            f.write("Not in this image, so not run: %s (scripts/mksoakimage.sh builds one that has them).\n\n"
                    % ", ".join(sorted(skipped)))
        if fails:
            f.write("".join("- %s\n" % x for x in fails) + "\n")
        if rows:
            f.write("| at rest | first | last | min | max | per round | over the run |\n")
            f.write("|---|---|---|---|---|---|---|\n")
            for label, first, last, lo, hi, s, climb in rows:
                unit = "" if label in ("live blocks", "processes") else " KB"
                f.write("| %s | %d%s | %d%s | %d | %d | %+.2f | %+.0f |\n" % (
                    label, first, unit, last, unit, lo, hi, s, climb))
            f.write("\n")
        grown = callers(a, judged)
        if grown:
            f.write("What grew in `main`, by the caller of malloc (`/dev/memtags`, first judged round to last):\n\n")
            f.write("| pc | bytes | blocks | a round | function |\n|---|---|---|---|---|\n")
            for pc, db, dn, fn in grown:
                f.write("| `%#010x` | %+d | %+d | %+.0f | %s |\n" % (pc, db, dn, db / float(len(judged) - 1), fn))
            f.write("\n")
        if rounds:
            f.write("<details><summary>every round</summary>\n\n")
            f.write("| round | in use KB | main | heap | image | handed KB | blocks | procs |\n")
            f.write("|---|---|---|---|---|---|---|---|\n")
            for i, r in enumerate(rounds, 1):
                f.write("| %d%s | %d | %d | %d | %d | %d | %d | %d |\n" % (
                    i, " (warm-up)" if i <= a.warmup else "", r["inuse"], r["pools"]["main"],
                    r["pools"]["heap"], r["pools"]["image"], r["sram"] + r["psram"], r["live"], r["procs"]))
            f.write("\n</details>\n")
    with open(os.path.join(out, "report.md")) as f:
        print(f.read())
    if fails:
        tail(out)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
