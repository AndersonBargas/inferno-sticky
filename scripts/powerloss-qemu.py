#!/usr/bin/env python3
"""Power loss in the real kernel: stop QEMU while it writes the flash.

    python3 scripts/powerloss-qemu.py data|ota|app [out/esp32s3-devkitc/flash.bin]

data: one session writes files to /data until its log has many sectors.  Then,
each on its own copy of that flash, `echo compact > /data/ctl' is cut
at a different moment, and the next boot has to find every file.

ota: the same system is in both slots; the power goes while the other slot is
written, committed, tried, confirmed or given up, and the next boot has to be
the right slot, with /data as it was.

app: a program installs version after version of an app (appl/test/apptest.b)
until the power goes; after the next boot the app has to be whole.  Before
that, the same program makes and settles every state a cut can leave, on /data
and on a kfs, the file system of the microSD card.

scripts/test-datafs.sh and test-ota.sh cut at every command of the flash, on
the host; this checks the same code with the kernel, its flash driver, the
boot loader and a real reboot.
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
    def __init__(self, img, log, wdt=False, args=()):
        self.out = b""
        self.log = open(log, "ab")
        self.p = subprocess.Popen(
            [QEMU, "-nographic", "-machine", "esp32s3", "-m", "8M",
             "-drive", "file=%s,if=mtd,format=raw" % img,
             "-global", "driver=ssi_psram,property=is_octal,value=true",
             "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=%s"
             % ("false" if wdt else "true"), *args],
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

    def boot(self, start=0):
        self.wait(PROMPT, 60, start)
        time.sleep(2)

    def type(self, cmd):
        self.p.stdin.write(cmd.encode() + b"\n")
        self.p.stdin.flush()

    def run(self, cmd, secs=60):
        """type a command, return what it prints"""
        start = len(self.out)
        self.type(cmd + "; echo do''ne")
        # up to the next prompt, or it lands in the echo of what is typed next
        self.wait(rb"(?m)^done\n(?:\[.*\n)*; ", secs, start)
        return self.out[start:]

    def kill(self):
        """
        Cut the power.  SIGTERM, not SIGKILL: QEMU tells the guest that a
        write to the flash is over before it reaches the image file, and
        SIGKILL loses the ones still on their way, which a chip does not do.
        On SIGTERM it stops the guest where it is and finishes those.
        """
        self.p.terminate()
        try:
            self.p.wait(20)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            sys.exit("powerloss: QEMU did not stop, see %s" % self.log.name)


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
    m.type("echo compact > /data/ctl")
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


OTA1, ROOTFS1 = 0x190000, 0x490000	# os/esp32s3-devkitc/partitions.csv

# Name; what to do first; the command that is cut; the text to wait for and
# the seconds after it; the slot of the next boot, whether it is on trial, and
# whether a commit has to be accepted there (None: the other slot may be in
# pieces, or this one on trial).
# Copying a slot onto itself writes the same image again.
KERN, ROOTF, COMMIT, CONFIRM, ROLLBACK, REBOOT = (
    "cat /dev/otakernel > /dev/otakernel", "cat /dev/otarootfs > /dev/otarootfs",
    "echo commit > /dev/otactl", "echo confirm > /dev/otactl",
    "echo rollback > /dev/otactl", "echo reboot > /dev/otactl")
OTACUTS = [
    ("kernel", [], KERN, rb"", 0.7, 0, False, None),
    ("rootfs", [KERN], ROOTF, rb"", 0.7, 0, False, None),
    ("check", [], COMMIT, rb"", 0.3, 0, False, True),
    ("commit", [], COMMIT, rb"next boot goes to slot 1", 0, 1, True, None),
    ("cancel", [COMMIT], "echo cancel > /dev/otactl", rb"; ", 0.5, 0, False, True),
    ("trial", [COMMIT], REBOOT, rb"running slot 1 .*on trial", 0, 0, False, True),
    ("trial-late", [COMMIT, REBOOT], "ls /dev", rb"otactl", 0, 0, False, True),
    ("confirm", [COMMIT, REBOOT], CONFIRM, rb"slot 1 confirmed", 0, 1, False, True),
    ("rollback", [COMMIT, REBOOT], ROLLBACK, rb"going back to slot 0", 0, 0, False, True),
]


def otatrial(base, case, tmp):
    name, before, cmd, pat, delay, slot, ontrial, commits = case
    img = os.path.join(tmp, name)
    log = os.path.join(SMOKE, "powerloss-ota-%s.log" % name)
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(base, img)
    m = Machine(img, log)
    m.boot()
    m.run("echo keep me > /data/keep")
    for c in before:
        if c == REBOOT:
            start = len(m.out)
            m.type(c)
            m.boot(start)
        else:
            m.run(c, 120)
    start = len(m.out)
    m.type(cmd)
    m.wait(re.escape(cmd.encode()) + rb"\n(?s:.*)" + pat, 60, start)
    time.sleep(delay)
    m.kill()
    # the prompt was back; QEMU's own last words may follow it
    over = pat == b"" and re.search(rb"\n; (?:qemu-system.*\s*)?\Z", m.out) is not None

    m = Machine(img, log)
    m.boot()
    got = m.wait(rb"ota: running slot (\d).*", 5)
    bad = ["the command was over before the cut"] if over else []
    if int(got.group(1)) != slot or (b"on trial" in got.group(0)) != ontrial:
        bad.append("booted: " + got.group(0).decode())
    if b"\nkeep me\n" not in m.run("cat /data/keep"):
        bad.append("/data/keep is gone")
    if commits is not None:
        out = m.run(COMMIT, 120)
        if (b"the next boot goes to slot %d" % (1-slot) in out) != commits:
            bad.append("commit refused")
    m.kill()
    os.remove(img)
    return name, slot, bad


def otamain(img):
    with tempfile.TemporaryDirectory() as tmp:
        base = os.path.join(tmp, "base.bin")
        shutil.copyfile(img, base)
        with open(base, "r+b") as f:
            for off, part in (OTA1, "kernel.bin"), (ROOTFS1, "rootfs.img"):
                f.seek(off)
                with open(os.path.join(os.path.dirname(img), part), "rb") as g:
                    f.write(g.read())
        fail = 0
        with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
            for name, slot, bad in ex.map(lambda c: otatrial(base, c, tmp), OTACUTS):
                print("powerloss: %s cut in %s: %s" % ("FAIL" if bad else "ok  ", name,
                      "; ".join(bad) if bad else "slot %d, /data kept" % slot))
                fail += len(bad)
    sys.exit(1 if fail else 0)


def datamain(img):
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
        m.type("echo compact > /data/ctl")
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


def apptrial(base, delay, tmp):
    img = os.path.join(tmp, "app-%.2f" % delay)
    log = os.path.join(SMOKE, "powerloss-app-%.2f.log" % delay)
    if os.path.exists(log):
        os.remove(log)
    shutil.copyfile(base, img)
    m = Machine(img, log)
    m.boot()
    m.type("apptest install")
    m.wait(rb"apptest: version 2", 60)
    time.sleep(delay)
    m.kill()
    done = int(re.findall(rb"apptest: version (\d+)", m.out)[-1])
    m = Machine(img, log)
    m.boot()
    before = m.run("ls /data/apps")
    out = m.run("apptest check")
    m.kill()
    os.remove(img)
    got = re.search(rb"apptest: whole, version (\d+)", out)
    state = " ".join(sorted(set(re.findall(r"apptest-app(\.\w+)", before.decode())))) or "nothing in the middle"
    # what was reported as installed is there, or the one that was going in
    return got is not None and int(got.group(1)) in (done, done+1), delay, state


def appmain(img):
    fail = 0
    with tempfile.TemporaryDirectory() as tmp:
        base = os.path.join(tmp, "base.bin")
        shutil.copyfile(img, base)
        log = os.path.join(SMOKE, "powerloss-app-states.log")
        if os.path.exists(log):
            os.remove(log)
        m = Machine(base, log)
        m.boot()
        for name, cmd in ("/data", "apptest"), ("kfs", "zeros 1024 900 > /tmp/disk; "
                "mount -c {disk/kfs -r -A /tmp/disk} /n/sd; apptest states /n/sd/apps"):
            ok = b"\napptest: all ok\n" in m.run(cmd, 120)
            print("powerloss: %s every state of an installation, on %s" % ("ok  " if ok else "FAIL", name))
            fail += not ok
        m.kill()
        shutil.copyfile(img, base)
        with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 1)) as ex:
            for ok, delay, state in ex.map(lambda d: apptrial(base, d, tmp),
                                           [0.05, 0.17, 0.31, 0.44, 0.58, 0.73, 0.9, 1.1, 1.3]):
                print("powerloss: %s cut %.2f s into installing over an app: %s"
                      % ("ok  " if ok else "FAIL", delay, state))
                fail += not ok
    sys.exit(1 if fail else 0)


def main():
    modes = {"data": datamain, "ota": otamain, "app": appmain}
    if len(sys.argv) < 2 or sys.argv[1] not in modes:
        sys.exit("usage: powerloss-qemu.py data|ota|app [flash.bin]")
    img = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "out/esp32s3-devkitc/flash.bin")
    os.makedirs(SMOKE, exist_ok=True)
    modes[sys.argv[1]](img)


if __name__ == "__main__":
    main()
