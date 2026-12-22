#!/usr/bin/env python3
"""Power loss in the real kernel: kill QEMU while /data is being compacted.

    python3 scripts/powerloss-qemu.py [out/esp32s3-devkitc/flash.bin]

One session writes files to /data until its log has many sectors.  Then,
each on its own copy of that flash, `echo compact > /data/ctl' is cut by a
SIGKILL at a different moment, and the next boot has to find every file.
scripts/test-datafs.sh cuts at every command of the flash, on the host; this
checks the same code with the kernel, its flash driver and a real reboot.
The logs go to out/smoke/powerloss-*.log.
"""

import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = os.environ.get("QEMU", os.path.join(ROOT, "qemu/build/bin/qemu-system-xtensa"))
SMOKE = os.path.join(ROOT, "out/smoke")
PROMPT = rb"sysinit: /data/config applied"
CUTS = [0.02, 0.15, 0.3, 0.45, 0.55, 0.65, 0.75, 0.85, 0.95]	# of the time it takes


class Machine:
    def __init__(self, img, log):
        self.out = b""
        self.log = open(log, "ab")
        self.p = subprocess.Popen(
            [QEMU, "-nographic", "-machine", "esp32s3", "-m", "8M",
             "-drive", "file=%s,if=mtd,format=raw" % img,
             "-global", "driver=ssi_psram,property=is_octal,value=true",
             "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        while True:
            b = os.read(self.p.stdout.fileno(), 4096)
            if not b:
                return
            self.log.write(b)
            self.log.flush()
            self.out += b.replace(b"\r", b"")

    def wait(self, pat, secs, start=0):
        end = time.time() + secs
        while time.time() < end:
            m = re.search(pat, self.out[start:])
            if m:
                return m
            time.sleep(0.005)
        self.kill()
        sys.exit("powerloss: no /%s/ in %d s, see %s" % (pat.decode(), secs, self.log.name))

    def boot(self):
        self.wait(PROMPT, 60)
        time.sleep(2)

    def run(self, cmd, secs=60):
        """type a command, return what it prints"""
        start = len(self.out)
        self.p.stdin.write(cmd.encode() + b"; echo do''ne\n")
        self.p.stdin.flush()
        self.wait(rb"(?m)^done$", secs, start)
        return self.out[start:]

    def kill(self):
        self.p.kill()
        self.p.wait()


def sums(m):
    """the files of /data and their contents, as sum prints them"""
    out = m.run("sum /data/f0 /data/f1 /data/f2 /data/last")
    return sorted(re.findall(rb"(?m)^[0-9a-f]+ +\d+ /data/.*$", out))


def trial(base, want, delay, tmp):
    name = "powerloss-%.2f" % delay
    img = os.path.join(tmp, name)
    log = os.path.join(SMOKE, name + ".log")
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(base, img)
    m = Machine(img, log)
    m.boot()
    m.p.stdin.write(b"echo compact > /data/ctl\n")
    m.p.stdin.flush()
    m.wait(rb"datafs: compact: \d+ sectors to", 20)
    time.sleep(delay)
    m.kill()
    cut = b"datafs: compact: ok" not in m.out
    m = Machine(img, log)
    m.boot()
    got = sums(m)
    how = re.search(rb"compact: interrupted, (\w+)", m.out)
    m.run("echo after > /data/after")
    m.kill()
    os.remove(img)
    how = how.group(1).decode() if how else "nothing to resume" if cut else "too late, it was over"
    return got == want, delay, how


def main():
    img = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/esp32s3-devkitc/flash.bin")
    os.makedirs(SMOKE, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        base = os.path.join(tmp, "base.bin")
        shutil.copyfile(img, base)
        log = os.path.join(SMOKE, "powerloss-base.log")
        if os.path.exists(log):
            os.remove(log)
        m = Machine(base, log)
        m.boot()
        for i in range(12):
            m.run("cat /dis/sh.dis > /data/f%d" % (i % 3))
        m.run("cat /dis/ls.dis > /data/f1; echo the last write > /data/last")
        want = sums(m)
        time.sleep(1)
        m.kill()
        if len(want) != 4:
            sys.exit("powerloss: cannot sum the files, see " + log)
        # how long it takes when nothing cuts it
        img = os.path.join(tmp, "whole.bin")
        shutil.copyfile(base, img)
        m = Machine(img, log)
        m.boot()
        m.p.stdin.write(b"echo compact > /data/ctl\n")
        m.p.stdin.flush()
        m.wait(rb"datafs: compact: \d+ sectors to", 20)
        t0 = time.time()
        m.wait(rb"datafs: compact: ok", 60)
        took = time.time() - t0
        m.kill()
        print("powerloss: the compaction takes %.1f s" % took)
        bad = 0
        delays = [took*c for c in CUTS]
        with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
            for ok, delay, how in ex.map(lambda d: trial(base, want, d, tmp), delays):
                print("powerloss: %s cut %.2f s into the compaction: %s"
                      % ("ok  " if ok else "FAIL", delay, how))
                bad += not ok
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
