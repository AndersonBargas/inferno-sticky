#!/usr/bin/env python3
"""Letters whose font is not in the image, in QEMU (docs/stability.md).

    python3 scripts/fonttest-qemu.py [out/reterminal-sticky/flash.bin]

Acme, started from a shell window, opens a text with Cyrillic, arrows and
kanji: the font names a file for each, and the image has none of them.  The
error was written to the shell window with the display locked, and every
window stopped for good.  Here the start menu must still open About after
that, and each missing file must be reported once for each font.

About a minute.  Needs the patched QEMU (qemu/build.sh).  The log and a
screendump go to out/smoke/fonttest.{log,png}.
"""

import collections
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SMOKE = os.path.join(ROOT, "out/smoke")
LOG = os.path.join(SMOKE, "fonttest.log")
SHOT = os.path.join(SMOKE, "fonttest.png")

TEXT = "echo 'Привет, мир: проверка → 漢字 end' > /tmp/t; cat /tmp/t /tmp/t /tmp/t > /tmp/text"


def main():
    img = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "out/reterminal-sticky/flash.bin")
    os.makedirs(SMOKE, exist_ok=True)
    for f in (LOG, SHOT):
        if os.path.exists(f):
            os.unlink(f)
    # the start menu, its shell; then the start menu again and its About
    # (the same places as scripts/smoke-qemu.sh)
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts/qemu-session.py"),
                    "--img", img, "--log", LOG,
                    "--monlog", os.path.join(SMOKE, "fonttest-monitor.log"),
                    "--clicks", "28:15,224;31:30,70;58:15,224;61:30,195",
                    "--sendat", "36", TEXT,
                    "--sendat", "42", "acme -c 1 /tmp/text",
                    "--shots", "55:" + SHOT,
                    "--shotat", "66"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=150)
    with open(LOG, encoding="utf-8", errors="replace") as f:
        log = f.read().replace("\r", "")

    bad = 0

    def check(what, ok):
        nonlocal bad
        print("fonttest: %s %s" % ("ok  " if ok else "FAIL", what))
        bad += not ok

    # toolbar (2), shell, Acme, About
    joins = len(re.findall(r"wm: join client", log))
    check("Acme opens", joins >= 4)
    check("the other windows still work: the menu opens About", joins >= 5)

    said = collections.Counter(re.findall(r"font (\S+): no file (\S+)", log))
    acme = [sub for font, sub in said if font.endswith("/euro.8.font")]
    check("Acme's font reports the missing Cyrillic", any("cyrillic" in s for s in acme))
    check("Acme's font reports the missing arrows", any("arrows" in s for s in acme))
    check("each missing file is reported once for each font (%s)" %
          (", ".join("%s %d" % (os.path.basename(s), n) for (_, s), n in said.items()) or "none"),
          said and max(said.values()) == 1)
    err = re.search(r"panic|deadlock:|[Bb]roken:|exception|[Ff]atal", log)
    check("no error lines" + (": " + err.group(0) if err else ""), err is None)
    if bad:
        print("fonttest: %d failed, log in %s" % (bad, LOG), file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
