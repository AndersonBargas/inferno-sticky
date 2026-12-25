#!/usr/bin/env python3
"""Services that fail are started again, in QEMU (apps/README.md).

    python3 scripts/svctest-qemu.py [out/esp32s3-devkitc/flash.bin]

Installs services in /data/apps that end in every way (appl/test/svctest.b),
starts them together (one as the boot does) and checks which come back, when, and what `service'
says of them.  It takes as long as the keeper takes to give up on one
(5, 10, 20, 40 and 80 s).  The log goes to out/smoke/svctest.log.
"""

import importlib.util
import os
import re
import shutil
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    "powerloss", os.path.join(ROOT, "scripts/powerloss-qemu.py"))
pl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pl)

WAITS = [5, 10, 20, 40, 80]
# name: how it ends, more of service.json
SERVICES = {
    "fails": ("fail", '"restart": "failure"'),
    "plain": ("fail", '"after": "net"'),
    "once": ("once", '"restart": "failure"'),
    "child": ("child", '"restart": "failure"'),
    "ends": ("end", '"restart": "failure"'),
    "runs": ("run", '"restart": "failure", "start": "auto"'),
    "killed": ("run", '"restart": "failure"'),
    "stopped": ("fail", '"restart": "failure"'),
    "nonet": ("fail", '"restart": "failure", "after": "net"'),
}


class Machine(pl.Machine):
    def run(self, cmd, secs=60):
        """as powerloss-qemu.py's, but the services print before the prompt too"""
        start = len(self.out)
        self.type(cmd + "; echo do''ne")
        self.wait(rb"(?m)^done\n(?:(?:\[|service: |svctest: ).*\n)*; ", secs, start)
        return self.out[start:]


def main(img):
    os.makedirs(pl.SMOKE, exist_ok=True)
    log = os.path.join(pl.SMOKE, "svctest.log")
    if os.path.exists(log):
        os.remove(log)
    tmp = tempfile.mkdtemp()
    flash = os.path.join(tmp, "flash.bin")
    shutil.copy(img, flash)
    m = Machine(flash, log)
    bad = []

    def check(what, ok):
        print("svctest: %-4s %s" % ("ok" if ok else "FAIL", what), flush=True)
        if not ok:
            bad.append(what)

    def states():
        out = m.run("service")
        return {a.decode(): b.decode() for a, b in re.findall(rb"(?m)^(\w+)\t(\w+)\t", out)}

    def starts(name):
        return [int(t) for t in re.findall(rb"svctest: %s starts at (\d+)" % name.encode(), m.out)]

    def pids(name):
        out = m.run("cat /tmp/svc/" + name)
        return [int(p) for p in re.findall(rb"(?m)^(\d+)$", out)[:2]]

    def procs():
        """processes of svctest and of lib/services, the keepers"""
        out = m.run("ps")
        return (len(re.findall(rb"(?m) Svctest$", out)), len(re.findall(rb"(?m) Services$", out)))

    try:
        m.boot()
        m.run("mkdir /data/apps")
        for name, (how, more) in SERVICES.items():
            m.run("mkdir /data/apps/" + name)
            m.run("echo '{\"run\": \"svctest %s %s\", %s}' > /data/apps/%s/service.json"
                  % (name, how, more, name))
        check("nothing runs at first", set(states().values()) == {"stopped"}
              and len(states()) == len(SERVICES) and procs() == (0, 0))
        # while the others go on: they share the console and the CPU
        for name in SERVICES:
            m.run("service boot" if name == "runs" else "service start " + name)
        m.wait(rb"service: child: .*: again in 5 s", 20)
        m.wait(rb"service: stopped: .*: again in 5 s", 20)
        check("a service that waits is said to",
              rb"stopped: waiting" in m.run("service status stopped"))
        m.run("service stop stopped")
        m.run("kill -g %d" % pids("killed")[0])
        m.wait(rb"service: killed: killed, not started again", 10)

        m.wait(rb"service: fails: .*given up", sum(WAITS) + 60)
        time.sleep(3)
        t = starts("fails")
        gaps = [(b - a) / 1000 - 1 for a, b in zip(t, t[1:])]	# it runs for 1 s
        print("svctest: waits of", " ".join("%.1f" % g for g in gaps), "s")
        check("one that fails comes back 5 times, later each time",
              len(gaps) == len(WAITS) and all(w - 0.2 <= g < w + 4 for g, w in zip(gaps, WAITS)))
        check("one that fails is given up, and it says why",
              rb"given up: on purpose" in m.run("service status fails"))
        n = {name: len(starts(name)) for name in SERVICES}
        check("without \"restart\" it stays stopped", n["plain"] == 1)
        check("one that failed once runs", n["once"] == 2)
        check("one whose process broke comes back", n["child"] == len(WAITS) + 1)
        check("one that ended stays so", n["ends"] == 1)
        check("one that runs is left alone", n["runs"] == 1)
        check("one that was killed stays so", n["killed"] == 1)
        check("one that was stopped while it waited stays so", n["stopped"] == 1)
        check("with no network, one that needs it waits", n["nonet"] == 1)
        st = states()
        print("svctest:", st)
        check("the states", st == {
            "fails": "failed", "plain": "stopped", "once": "running",
            "child": "failed", "ends": "stopped", "runs": "running",
            "killed": "stopped", "stopped": "stopped", "nonet": "waiting"})

        # `plain' has no keeper: what it left behind is still there, as ever
        k = procs()
        check("no process left behind", k == (1 + 2, 3))

        # one given up can be started by hand, with its tries anew
        m.run("service start fails")
        m.wait(rb"service: fails: .*\(1 of 5\)", 20, m.out.rindex(b"given up"))
        for name in "fails", "once", "runs", "nonet":
            m.run("service stop " + name)
        check("all stopped", set(states().values()) == {"stopped", "failed"} and procs()[1] == 0)
        n = len(starts("fails"))
        time.sleep(8)
        check("and they stay so", len(starts("fails")) == n)
        if re.search(rb"Broken|panic", m.out.replace(b'[Svctest] Broken: "array', b"")):
            check("nothing else broke", False)
    finally:
        m.kill()
        shutil.rmtree(tmp)
    if bad:
        sys.exit("svctest: %d failed, see %s" % (len(bad), log))
    print("svctest: all ok")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/esp32s3-devkitc/flash.bin"))
