#!/usr/bin/env python3
"""Converte o dump RLE do framebuffer do Inferno/ESP32-S3 em PNG (ou PGM).

O kernel imprime no console, entre FBSTART e FBEND, o framebuffer 400x240
GREY8 comprimido em runs de bytes iguais:

    fb: 400x240 chan=GREY8 valores=12 aa=0/96000
    FBSTART 400 240
    9600x77 320x77 ...
    FBEND

Uso:
    ./scripts/runqemu.sh /tmp/flash.bin 40 > /tmp/boot.log
    python3 scripts/fbdump2png.py /tmp/boot.log /tmp/wm.png

Sem Pillow (ou com --pgm) grava um PGM P5, que qualquer visualizador abre.
O `fb:` antes do FBSTART e' opcional e serve de resumo textual.

Com --planes, calcula os dois planos 1bpp que o driver e-ink manda para o
SSD1677 (800x480, 4 tons, ampliacao 2x, nivel = v>>6) e imprime o
histograma e o FNV-1a de cada um.  E' a mesma conta do `epd: refresh#N`
do kernel: se os numeros baterem, o painel recebeu exatamente a imagem
do dump.
"""
import re
import sys

FBSTART = re.compile(r"^FBSTART\s+(\d+)\s+(\d+)\s*$")
TOKEN = re.compile(r"(\d+)x([0-9a-fA-F]{2})")


def extract(lines):
    """Devolve (w, h, bytes) do ultimo dump completo do log."""
    out = None
    i = 0
    while i < len(lines):
        m = FBSTART.match(lines[i].strip())
        if not m:
            i += 1
            continue
        w, h = int(m.group(1)), int(m.group(2))
        data = bytearray()
        i += 1
        closed = False
        while i < len(lines):
            s = lines[i].strip()
            if s == "FBEND":
                closed = True
                i += 1
                break
            if FBSTART.match(s) or s.startswith("!"):
                break
            for n, v in TOKEN.findall(s):
                data.extend(bytes([int(v, 16)]) * int(n))
            i += 1
        if closed and len(data) == w * h:
            out = (w, h, bytes(data))
    return out


def planes(w, h, data):
    """(hi, lo, [n0, n1, n2, n3]) dos planos 0x24/0x26 do SSD1677.

    Mesma conversao do epd.c: cada pixel 400x240 vira 2x2, nivel = v>>6;
    plano 0x24 tem 1 nos niveis 0/1, 0x26 nos niveis 0/2.
    """
    hi = bytearray()
    lo = bytearray()
    nlev = [0, 0, 0, 0]
    for y in range(480):
        row = data[(y * h // 480) * w:]
        ph = bytearray(100)
        pl = bytearray(100)
        sx = acc = 0
        for x in range(800):
            lvl = row[sx] >> 6
            b = 7 - (x & 7)
            if lvl < 2:
                ph[x >> 3] |= 1 << b
            if (lvl & 1) == 0:
                pl[x >> 3] |= 1 << b
            nlev[lvl] += 1
            acc += w
            while acc >= 800:
                acc -= 800
                sx += 1
        hi += ph
        lo += pl
    return bytes(hi), bytes(lo), nlev


def fnv1a(data):
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def write_pgm(path, w, h, data):
    with open(path, "wb") as f:
        f.write(b"P5\n%d %d\n255\n" % (w, h))
        f.write(data)


def write_png(path, w, h, data):
    try:
        from PIL import Image
    except ImportError:
        return False
    im = Image.frombytes("L", (w, h), data)
    im.save(path)
    return True


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    argv = [a for a in sys.argv[1:] if a != "--planes"]
    showplanes = "--planes" in sys.argv[1:]
    src = argv[0]
    dst = argv[1] if len(argv) > 1 else "fbdump.png"
    lines = open(src, "r", errors="replace").read().splitlines()
    fb = extract(lines)
    if fb is None:
        raise SystemExit("fbdump2png: nenhum dump completo (FBSTART..FBEND) em %s" % src)
    w, h, data = fb
    if dst.lower().endswith(".pgm") or not write_png(dst, w, h, data):
        if dst.lower().endswith(".png"):
            dst = dst[:-4] + ".pgm"
        write_pgm(dst, w, h, data)
    hist = {}
    for b in data:
        hist[b] = hist.get(b, 0) + 1
    top = sorted(hist.items(), key=lambda kv: -kv[1])[:6]
    print("fbdump2png: %dx%d -> %s (%d valores; %s)"
          % (w, h, dst, len(hist),
             " ".join("%02x:%d" % kv for kv in top)))
    if showplanes:
        hi, lo, nlev = planes(w, h, data)
        print("epd: 800x480 niveis=%d/%d/%d/%d hi=%08x lo=%08x"
              % (nlev[0], nlev[1], nlev[2], nlev[3],
                 fnv1a(hi), fnv1a(lo)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
