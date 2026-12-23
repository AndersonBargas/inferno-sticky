#!/usr/bin/env python3
"""Tests of scripts/epdstats.py, on logs of the Sticky and of QEMU.

    python3 scripts/test-epdstats.py

scripts/testdata has the display's lines of three UART logs: the panel in
December 2026 (epd-panel.log), an older kernel in Portuguese, with shell
output glued to the records (epd-panel-old.log), and scripts/epdbench.sh in
QEMU (epd-qemu.log).
"""
import contextlib
import importlib.util
import io
import os
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "testdata")
spec = importlib.util.spec_from_file_location("epdstats", os.path.join(HERE, "epdstats.py"))
epdstats = importlib.util.module_from_spec(spec)
spec.loader.exec_module(epdstats)

A = ("epd: r#%d gen=9 dirty=2+1 coalesced=2 [0 0 400 240] draw=1000us wait=2000us "
     "quiet=1500us it=3 gap=0us gmax=5us g150=0 g400=0 blast=0us qt=150 part=1 "
     "nchg=77 off=0us grey=0 why=mono win=0 rows=480 cap=0")
B = ("epd: r#%d hash=10us init=20us(rst=1us sw=2us f1=3us f2=4us) "
     "p0=30us(b=5us s=6us) p1=40us(b=7us s=8us) upd=1us rise=0 wave=300us "
     "sync=50us prep=60us total=900us lev=0/0/0/0")
C = "epd: r#%d hi=0123abcd lo=0123abcd (no fills) spi=hw"
# round 63: no coalesced, qt, part, why, sync or prep (docs/port-plan.md 61)
OLDA = ("epd: r#%d gen=9 dirty=2+1 [0 0 400 240] draw=1000us wait=2000us "
        "quiet=1500us it=3 gap=0us")
OLDB = ("epd: r#%d hash=10us init=20us(rst=1us sw=2us f1=3us f2=4us) "
        "p0=30us(b=5us s=6us) p1=40us(b=7us s=8us) upd=1us rise=0 wave=300us "
        "total=900us lev=0/0/0/0")


def refresh(n, *lines):
    return [l % n for l in lines or (A, B, C)]


class Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.nfile = 0

    def file(self, lines):
        self.nfile += 1
        p = os.path.join(self.dir.name, "%d.log" % self.nfile)
        with open(p, "w") as f:
            f.write("\n".join(lines) + "\n")
        return p

    def log(self, lines):
        return epdstats.Log(self.file(lines))

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch("sys.argv", ["epdstats.py", *argv]), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = epdstats.main()
        return status, out.getvalue(), err.getvalue()


class Fixtures(Case):
    def read(self, name):
        l = epdstats.Log(os.path.join(DATA, name))
        self.assertEqual([], l.malformed)
        self.assertEqual(0, l.incomplete)
        return l

    def test_panel(self):
        l = self.read("epd-panel.log")
        self.assertEqual("panel", l.target)
        self.assertEqual(28, len(l.refreshes))
        self.assertEqual({(2, 160, "-")}, set(l.groups()))
        self.assertEqual({"same frame": 3}, l.boots[0].skips)
        r = l.refreshes[0]
        self.assertEqual(("full", "boot"), (r.kind(), r.a["why"]))
        p = r.phases()
        self.assertEqual((39456, 150288), (p["draw"], p["coalesce"]))
        self.assertEqual(29034 + 7651, p["build"])
        # the clean of a quiet screen: nobody drew, so nobody waited
        idle = [r for r in l.refreshes if r.a["dirty"] == 0]
        self.assertEqual(["clean"], [r.a["why"] for r in idle])
        self.assertNotIn("latency", idle[0].phases())

    def test_portuguese_with_shell_noise(self):
        l = self.read("epd-panel-old.log")
        self.assertEqual("panel", l.target)
        self.assertEqual(7, len(l.refreshes))
        self.assertEqual({"same frame": 1}, l.boots[0].skips)
        self.assertEqual(1, l.cleanings)
        self.assertEqual(160, l.refreshes[0].cond[1])

    def test_qemu_workload(self):
        l = self.read("epd-qemu.log")
        self.assertEqual("qemu", l.target)
        # the image of the boot is not part of the workload
        self.assertEqual(["-", "epdbench v1"], sorted({r.cond[2] for r in l.refreshes}))
        self.assertEqual(1, len(l.groups()[(2, 160, "-")]))
        self.assertIn("flags=EPDPARTIAL=1", l.bench[0])


class Records(Case):
    def test_phases(self):
        l = self.log(refresh(1))
        self.assertTrue(l.ok())
        self.assertEqual({"draw": 1000, "coalesce": 2000, "prep": 60, "init": 20,
                          "build": 12, "spi": 14, "wave": 300, "off": 0, "sync": 50,
                          "total": 900, "latency": 3850}, l.refreshes[0].phases())

    def test_first_format(self):
        l = self.log(refresh(1, OLDA, OLDB, C))
        self.assertTrue(l.ok())
        p = l.refreshes[0].phases()
        self.assertEqual((10, 0, 3900), (p["prep"], p["sync"], p["latency"]))
        self.assertEqual("full", l.refreshes[0].kind())

    def test_new_field(self):
        l = self.log(refresh(1, A + " tiles=4", B.replace(" lev=", " dma=7us lev="), C))
        self.assertTrue(l.ok())

    def test_malformed_is_reported(self):
        for bad in (B[:B.index("prep=")],               # cut
                    A[:A.index(" nchg=")],              # cut between fields
                    B.replace("wave=300us", "wave=3[  1.0] x"),
                    A.replace("draw=1000us", "draw=1000"),
                    A.replace("[0 0 400 240]", "[0 0 400"),
                    "epd: r#%d something else"):
            with self.subTest(bad):
                good = refresh(1)
                l = self.log(good + refresh(2, bad))
                self.assertEqual(1, len(l.malformed))
                self.assertEqual(5 - 1, l.malformed[0][0])
                self.assertEqual(1, len(l.refreshes))
                self.assertFalse(l.ok())

    def test_torn_start(self):
        l = self.log(refresh(1) + [(B % 2)[6:]])
        self.assertEqual(1, len(l.malformed))

    def test_other_epd_lines_are_not_records(self):
        l = self.log(refresh(1) + [
            "epd: init clock=1us tab=2us pwr=3us probe=4us spi=5us total=6us delayus=7us",
            "epd: refresh#2 failed (transfer)",
            "epd: BUSY timeout (partial, 5000000 us)"])
        self.assertTrue(l.ok())
        self.assertEqual({"transfer": 1}, l.failures)
        self.assertEqual(1, l.stalls)

    def test_incomplete(self):
        l = self.log(refresh(1) + refresh(2, A))
        self.assertEqual((1, 1), (len(l.refreshes), l.incomplete))

    def test_boots_do_not_mix(self):
        l = self.log(refresh(1) + refresh(2) + refresh(1, A.replace("gen=9", "gen=8"), B, C))
        self.assertEqual((2, 3, 0), (len(l.boots), len(l.refreshes), l.duplicates))

    def test_repeated_lines(self):
        l = self.log(refresh(1) + refresh(1))
        self.assertEqual((1, 3), (len(l.refreshes), l.duplicates))

    def test_skips_of_each_boot(self):
        s = "epd: framebuffer same as the last refresh; nothing to send (skip=%d gen=1 dirty=1)"
        l = self.log(["rst:0x1", *refresh(1), s % 1, s % 2, "rst:0x3", *refresh(1), s % 1])
        self.assertEqual([2, 1], [b.skips["same frame"] for b in l.boots])

    def test_target(self):
        for line, target in (
                ("flashwr: JEDEC id ef4019 status 0x00", "panel"),
                ("flashwr: JEDEC id 9d6018 status 0x02", "qemu"),
                ("buttons: all three gpios at 0 -- no buttons (QEMU does not emulate the pull-up)", "qemu"),
                ("test-epd: ok (474 waveforms, 5578 s of panel time)", "model"),
                ("beat: 1", "unknown")):
            self.assertEqual(target, self.log([line] + refresh(1)).target)

    def test_groups(self):
        l = self.log(["flashwr: JEDEC id ef4019 status 0x00", "cpu: 80 -> 160 MHz (period=1)",
                      *refresh(1), "cpu: 160 -> 240 MHz (period=2)", *refresh(2)])
        self.assertEqual([(2, 160, "-"), (2, 240, "-")], list(l.groups()))
        l = self.log(["screen: scale 1 (800x480)", *refresh(1)])
        self.assertEqual([(1, None, "-")], list(l.groups()))


class Percentiles(unittest.TestCase):
    def test_nearest_rank(self):
        v = list(range(1, 101))
        self.assertEqual([50, 95, 99, 100], [epdstats.percentile(v, p) for p in (50, 95, 99, 100)])
        self.assertEqual([2, 3, 3], [epdstats.percentile([3, 1, 2], p) for p in (50, 95, 99)])
        self.assertEqual(7, epdstats.percentile([7], 50))


class Command(Case):
    PANEL = ["flashwr: JEDEC id ef4019 status 0x00", "cpu: 160 MHz (flash 80)"]
    QEMU = ["flashwr: JEDEC id 9d6018 status 0x02", "cpu: 160 MHz (flash 80)"]

    def test_status(self):
        good = self.file(refresh(1))
        bad = self.file(refresh(1) + refresh(2, A))
        self.assertEqual(0, self.run_main("--strict", good)[0])
        self.assertEqual(0, self.run_main(bad)[0])
        self.assertEqual(1, self.run_main("--strict", bad)[0])
        # nothing measured is never a success
        self.assertEqual(1, self.run_main(self.file(["beat: 1"]))[0])

    def test_compare(self):
        old = self.file(self.PANEL + refresh(1))
        new = self.file(self.PANEL + refresh(1, A, B.replace("total=900us", "total=450us"), C))
        status, out, _ = self.run_main("--compare", old, new)
        self.assertEqual(0, status)
        self.assertRegex(out, r"total +1/1 +0\.9 +0\.5 +-50%")

    def test_compare_refuses(self):
        old = self.file(self.PANEL + refresh(1))
        self.assertIn("ran on panel, after on qemu", self.run_main(
            "--compare", old, self.file(self.QEMU + refresh(1)))[2])
        status, _, err = self.run_main("--compare", old, self.file(
            ["screen: scale 1 (800x480)"] + self.PANEL + refresh(1)))
        self.assertEqual(1, status)
        self.assertIn("no refresh in the same conditions", err)


if __name__ == "__main__":
    unittest.main()
