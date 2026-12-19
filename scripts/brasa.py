#!/usr/bin/env python3
"""Draw Brasa, the sleep-screen mascot, one variant per theme.

Writes rootimg/icons/brasa-<theme>-<k>.bit: an uncompressed k1 Inferno
image of the whole screen (k=1: 400x240, k=2: 800x480), ink = 0.  It is a
mask: wm/power paints the theme's ink through it on the theme's paper,
so the colours come from the theme.  A badge: a ring with the sleeping
flame, a small zzz and "InfernoOS" below; the theme adds one detail:

    paradiso    a halo above the flame
    purgatorio  mist under the flame
    inferno     small flames at its sides

    ./scripts/brasa.py [--preview DIR]
"""
import math, os, sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H, S = 400, 240, 4

FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
FONT_WORD = '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf'
FONT_OS = '/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf'

def draw(theme, k):
    """A centred badge: ring, sleeping flame, small zzz, InfernoOS below."""
    s = S * k
    im = Image.new('L', (W*s, H*s), 255)
    d = ImageDraw.Draw(im)
    P = lambda *xy: [v*s for v in xy]
    cx, cy, R = 200, 98, 74			# ring

    def teardrop(x0, base, height, width, m=1.6, tilt=0, fill=0):
        # tip at the top, round body at the bottom, leaning by tilt
        # degrees around the bottom of the body
        a = math.radians(tilt)
        pts = []
        for i in range(0, 361, 2):
            t = math.radians(i)
            x = width/2 * math.sin(t) * abs(math.sin(t/2))**m
            y = -height/2 - height/2 * math.cos(t)
            pts.append(((x0 + x*math.cos(a) - y*math.sin(a))*s,
                        (base + x*math.sin(a) + y*math.cos(a))*s))
        d.polygon(pts, fill=fill)

    def flame(x0, base, sc=1.0, line=3.0):
        # drawn as an outline: the shapes in ink, then the same shapes
        # shrunk by the line width in paper
        for c, t in ((0, 0), (255, line)):
            teardrop(x0 - 18*sc, base - 4*sc - t, 58*sc - 2*t, 36*sc - 2*t, m=1.2, tilt=-16, fill=c)
            teardrop(x0 + 18*sc, base - 4*sc - t, 58*sc - 2*t, 36*sc - 2*t, m=1.2, tilt=16, fill=c)
            teardrop(x0, base - t, 96*sc - 2*t, 72*sc - 2*t, m=1.4, fill=c)

    def zzz(x, y, sizes=(7, 9, 12)):
        for i, sz in enumerate(sizes):
            zx = x + sum(sizes[:i]) + i; zy = y - sum(sizes[:i])
            d.line(P(zx, zy, zx+sz, zy, zx, zy+sz, zx+sz, zy+sz), fill=0, width=int(1.6*s), joint='curve')

    d.ellipse(P(cx-R, cy-R, cx+R, cy+R), outline=0, width=int(2.5*s))
    base = cy + 44
    flame(cx, base)
    # face, cut out of the flame
    for ex in (-13, 13):
        d.arc(P(cx+ex-8, base-38, cx+ex+8, base-24), 20, 160, fill=0, width=int(2.2*s))
    d.arc(P(cx-6, base-22, cx+6, base-12), 30, 150, fill=0, width=int(1.8*s))
    zzz(cx+18, cy-34, (5, 7, 9))

    if theme == 'paradiso':
        d.ellipse(P(cx-14, cy-62, cx+14, cy-55), outline=0, width=int(2*s))
    elif theme == 'purgatorio':
        for y, half in ((base+9, 32), (base+17, 16)):
            for x in range(cx-half, cx+half, 16):
                d.arc(P(x, y-4, x+16, y+4), 180, 360, fill=0, width=int(1.6*s))
    else:
        for sx in (-1, 1):
            for c, t in ((0, 0), (255, 2)):
                teardrop(cx+46*sx, base+4-t, 26-2*t, 16-2*t, tilt=12*sx, fill=c)

    # wordmark: "Inferno" in book weight, "OS" reversed out of a rounded tab
    f = ImageFont.truetype(FONT_WORD, 26*s)
    fo = ImageFont.truetype(FONT_OS, 20*s)
    l1, t1, r1, b1 = d.textbbox((0, 0), 'Inferno', font=f)
    l2, t2, r2, b2 = d.textbbox((0, 0), 'OS', font=fo)
    gap, padx, pady = 5*s, 6*s, 4*s
    tabw = (r2-l2) + 2*padx
    total = (r1-l1) + gap + tabw
    x = (W*s - total)/2
    ytop = (cy+R+16)*s
    d.text((x - l1, ytop - t1), 'Inferno', font=f, fill=0)
    capb = ytop + (b1-t1)			# baseline of the bold word
    tx = x + (r1-l1) + gap
    d.rounded_rectangle((tx, capb - (b2-t2) - 2*pady, tx + tabw, capb),
                        radius=5*s, fill=0)
    d.text((tx + padx - l2, capb - pady - (b2-t2) - t2), 'OS', font=fo, fill=255)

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
