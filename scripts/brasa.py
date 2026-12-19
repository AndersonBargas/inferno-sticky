#!/usr/bin/env python3
"""Draw Brasa, the sleep-screen mascot, one variant per theme.

Writes rootimg/icons/brasa-<theme>-<k>.bit: an uncompressed k1 Inferno
image of the whole screen (k=1: 400x240, k=2: 800x480), ink = 0.  It is a
mask: wm/power paints the theme's ink through it on the theme's paper,
so the colours come from the theme and only the drawing differs:

    paradiso    halo above the flame, resting on a cloud
    purgatorio  on the stone steps of the mountain, with mist
    inferno     on its coal among small flames

    ./scripts/brasa.py [--preview DIR]
"""
import math, os, sys
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H, S = 400, 240, 4

def draw(theme, k):
    s = S * k
    im = Image.new('L', (W*s, H*s), 255)
    d = ImageDraw.Draw(im)
    P = lambda *xy: [v*s for v in xy]
    def zzz(x, y, sizes=(16, 22, 30)):
        for i, sz in enumerate(sizes):
            zx = x + i*int(sz*1.1); zy = y - i*sz
            w = (4 if sz > 20 else 3)*s
            d.line(P(zx, zy, zx+sz, zy), fill=0, width=w)
            d.line(P(zx+sz, zy, zx, zy+sz), fill=0, width=w)
            d.line(P(zx, zy+sz, zx+sz, zy+sz), fill=0, width=w)
    def eye(cx, cy, r, w=3):
        d.arc(P(cx-r, cy-r, cx+r, cy+r), 20, 160, fill=0, width=w*s)
    def flame(cx, cy, sc=1.0):
        pts = []
        for t in range(0, 361, 3):
            a = math.radians(t)
            pts.append((cx + 52*sc*math.cos(a)*(0.9+0.1*math.cos(a)),
                        cy + 10*sc + 38*sc*math.sin(a)))
        d.polygon([(x*s, y*s) for x, y in pts], fill=0)
        q = lambda *v: [cx+v[i]*sc if i % 2 == 0 else cy+v[i]*sc for i in range(len(v))]
        d.polygon(P(*q(-30, -10, 10, -70, 5, -30, 40, -60, 30, -5)), fill=0)
    def face(cx, cy):
        d.ellipse(P(cx-38, cy-12, cx+38, cy+40), fill=255)
        eye(cx-16, cy+8, 9); eye(cx+16, cy+8, 9)
        d.arc(P(cx-6, cy+20, cx+6, cy+30), 20, 160, fill=0, width=2*s)
        d.ellipse(P(cx-30, cy+18, cx-22, cy+24), fill=0)
        d.ellipse(P(cx+22, cy+18, cx+30, cy+24), fill=0)
    def coal(cx, cy):
        d.ellipse(P(cx-70, cy+30, cx+70, cy+62), fill=0)
        for i in range(-50, 60, 22):
            d.arc(P(cx+i-10, cy+36, cx+i+10, cy+50), 200, 340, fill=255, width=2*s)

    cx, cy = 175, 140
    if theme == 'paradiso':
        # cloud
        for (x, y, r) in ((-60, 52, 26), (-25, 42, 32), (20, 40, 34), (60, 50, 28), (0, 58, 30)):
            d.ellipse(P(cx+x-r, cy+y-r+6, cx+x+r, cy+y+r+6), fill=255, outline=0, width=3*s)
        for (x, y, r) in ((-60, 52, 23), (-25, 42, 29), (20, 40, 31), (60, 50, 25), (0, 58, 27)):
            d.ellipse(P(cx+x-r, cy+y-r+6, cx+x+r, cy+y+r+6), fill=255)
        flame(cx, cy); face(cx, cy)
        # halo
        d.ellipse(P(cx-34, cy-92, cx+44, cy-74), outline=0, width=4*s)
        zzz(cx+70, cy-40)
    elif theme == 'purgatorio':
        # three stone steps
        for i, (x0, x1) in enumerate(((60, 300), (90, 270), (120, 240))):
            y = cy + 70 - i*18
            d.rectangle(P(cx-180+x0, y, cx-180+x1, y+18), fill=255, outline=0, width=3*s)
            for j in range(x0+30, x1, 40):
                d.line(P(cx-180+j, y+3, cx-180+j, y+15), fill=0, width=2*s)
        flame(cx, cy-14); face(cx, cy-14)
        # mist
        for (y, x0, x1) in ((cy-70, 20, 140), (cy-40, 260, 380), (cy+90, 30, 170), (cy+96, 230, 370)):
            for x in range(x0, x1, 24):
                d.arc(P(x, y-6, x+24, y+6), 180, 360, fill=0, width=2*s)
        zzz(cx+70, cy-52)
    else:
        coal(cx, cy)
        # little flames around
        for (x, y, sc) in ((-110, 40, 0.35), (100, 42, 0.4), (-150, 60, 0.25), (140, 62, 0.28)):
            flame(cx+x, cy+y, sc)
        flame(cx, cy); face(cx, cy)
        zzz(cx+70, cy-40)
    im = im.resize((W*k, H*k), Image.LANCZOS).point(lambda v: 0 if v < 128 else 255)
    return im

def writebit(im, path):
    w, h = im.size
    bpl = (w + 7)//8
    px = im.load()
    out = bytearray(('%11s %11d %11d %11d %11d ' % ('k1', 0, 0, w, h)).encode())
    for y in range(h):
        row = bytearray(bpl)
        for x in range(w):
            if px[x, y] != 0:		# paper -> 1: as a mask, ink is
                row[x >> 3] |= 0x80 >> (x & 7)	# where the bits are 0 (seen in QEMU)
        out += row
    open(path, 'wb').write(out)

prev = None
if len(sys.argv) == 3 and sys.argv[1] == '--preview':
    prev = sys.argv[2]
    os.makedirs(prev, exist_ok=True)
for theme in ('paradiso', 'purgatorio', 'inferno'):
    for k in (1, 2):
        im = draw(theme, k)
        if prev:
            im.convert('1').save('%s/brasa-%s-%d.png' % (prev, theme, k))
        else:
            writebit(im, os.path.join(ROOT, 'rootimg/icons/brasa-%s-%d.bit' % (theme, k)))
