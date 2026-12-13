#!/usr/bin/env python3
"""Extrai TODOS os dumps do fbdump() do kernel de um log do QEMU.

O roteiro sintetico da Mesa (main.c, MESATEST=1) chama fbdump() depois de
cada gesto, precedido de `MESADUMP <nome>`.  O fbdump do screen.c desliga
o consolelogputs e o beat, entao o dump sai limpo:

    MESADUMP ficha02
    fb: 400x240 chan=GREY8 valores=...
    FBSTART 400 240
    9600x77 320x77 ...
    FBEND

Uso:
    <python com Pillow> scripts/fbdumps.py out/mesa2-dump-qemu.log out/mesa2
"""
import argparse
import hashlib
import os
import re
import sys

try:
    from PIL import Image
except ImportError:
    Image = None

MARK = re.compile(r"^MESADUMP\s+(\S+)")
FBSTART = re.compile(r"^FBSTART\s+(\d+)\s+(\d+)")
TOKEN = re.compile(r"(\d+)x([0-9a-fA-F]{2})")
FBEND = re.compile(r"^FBEND")


def dumps(path):
    out = []
    name = None
    cur = None
    for raw in open(path, "r", errors="replace"):
        line = raw.rstrip("\n")
        m = MARK.search(line)
        if m:
            name = m.group(1)
            cur = None
            continue
        m = FBSTART.search(line)
        if m:
            cur = {"name": name or "dump", "w": int(m.group(1)),
                   "h": int(m.group(2)), "data": bytearray()}
            continue
        if cur is not None:
            if FBEND.search(line):
                if len(cur["data"]) == cur["w"] * cur["h"]:
                    out.append(cur)
                cur = None
                continue
            for n, v in TOKEN.findall(line):
                cur["data"].extend(bytes([int(v, 16)]) * int(n))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("prefix", nargs="?", default="out/mesa2")
    a = ap.parse_args()
    ds = dumps(a.log)
    if not ds:
        print("fbdumps: nenhum dump completo em %s" % a.log)
        return 1
    print("%-3s %-12s %-5s %-5s %s" % ("#", "nome", "w", "h", "png"))
    for i, d in enumerate(ds, 1):
        p = "%s-%02d-%s.png" % (a.prefix, i, d["name"])
        os.makedirs(os.path.dirname(p) or ".", exist_ok=True)
        if Image is None:
            p += ".pgm"
            with open(p, "wb") as f:
                f.write(b"P5\n%d %d\n255\n" % (d["w"], d["h"]))
                f.write(d["data"])
        else:
            im = Image.frombytes("L", (d["w"], d["h"]), bytes(d["data"]))
            im.save(p)
            im.resize((d["w"] * 2, d["h"] * 2), Image.NEAREST).save(
                p.replace(".png", "@2x.png"))
        h = hashlib.sha256(bytes(d["data"])).hexdigest()[:16]
        print("%-3d %-12s %-5d %-5d %s  fb=%s" % (i, d["name"], d["w"], d["h"], p, h))
    return 0


if __name__ == "__main__":
    sys.exit(main())
