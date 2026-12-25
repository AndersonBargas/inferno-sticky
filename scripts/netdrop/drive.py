import subprocess, threading, time, sys, re, os
sys.path.insert(0, os.path.dirname(__file__))
from proxy import Proxy
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
Q = os.environ.get("QEMU", os.path.join(ROOT, "qemu/build/bin/qemu-system-xtensa"))
class Guest:
    def __init__(self, img, fwd, log):
        nic = ",".join(["user,model=open_eth"] + ["hostfwd=tcp:127.0.0.1:%d-:%d" % f for f in fwd])
        self.p = subprocess.Popen([Q, "-nographic", "-machine", "esp32s3", "-m", "8M", "-nic", nic,
            "-drive", "file=%s,if=mtd,format=raw" % img,
            # ICOUNT=n: the clock counts instructions, as in runqemu.sh
            *(["-icount", "shift=%s,sleep=off" % os.environ["ICOUNT"]] if os.environ.get("ICOUNT") else []),
            "-global", "driver=ssi_psram,property=is_octal,value=true",
            "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.buf = ""; self.pos = 0; self.log = open(log, "w"); self.t0 = time.time()
        threading.Thread(target=self.rd, daemon=True).start()
    def rd(self):
        while True:
            b = self.p.stdout.read1(4096)
            if not b: break
            s = b.decode("latin1"); self.buf += s; self.log.write(s); self.log.flush()
    def note(self, s):
        m = "\n##### [%6.1fs] %s\n" % (time.time() - self.t0, s); self.log.write(m); self.log.flush(); print(m.strip(), flush=True)
    def send(self, line):
        self.p.stdin.write((line + "\n").encode()); self.p.stdin.flush()
    def wait(self, pat, tmo=60):
        end = time.time() + tmo
        while time.time() < end:
            m = re.search(pat, self.buf[self.pos:])
            if m:
                self.pos += m.end(); return m
            time.sleep(0.2)
        raise TimeoutError(pat)
    def cmd(self, line, pat=None, tmo=60):
        # The quotes tell the output of echo from the echo of the line typed.
        # Nothing is asked of what comes before the mark: the prompt of
        # another command or a line of the kernel's log may stand there.
        n = int(time.time()*1000 % 1e6)
        start = self.pos
        self.send(line + "; echo do''ne%d" % n)
        self.wait("done%d" % n, tmo)
        # kernel lines start with a time stamp, "[    1.234567] beat: ..."
        noise = re.compile(r"^(\[ *[0-9.]+\] )?(beat|perf):")
        return "\n".join(l for l in self.buf[start:self.pos].splitlines() if not noise.match(l) and "; echo do''ne" not in l)
    def kill(self): self.p.kill()
