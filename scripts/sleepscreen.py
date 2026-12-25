#!/usr/bin/env python3
"""Draw the sleep screen: the InfernoOS emblem and its words.

Writes inferno-os/os/reterminal-sticky/sleeppic.c: the 800x480 of the
panel in black and white, as the lengths of its runs (picrow() in epd.c
reads them).  The kernel sends it to the panel itself, on the way to the
sleep, whatever the scale of the screen, the theme or the memory left.
sleepscreen=dark swaps the two colours.

The emblem: a flame around a serif "I", in two rings with six nodes and
three short arcs either side.  Below, INFERNO OS, DISTRIBUTED OPERATING
SYSTEM and SLEEPING.  No dithering: on e-ink it turns to noise.

The fonts are subsets in scripts/fonts (SIL OFL, see the OFL-*.txt
there): EB Garamond, Inter and JetBrains Mono, only the glyphs drawn.

    ./scripts/sleepscreen.py [--preview DIR]
"""
import math, os, sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(ROOT, 'scripts', 'fonts')
SERIF_I = os.path.join(FONTS, 'EBGaramond-SemiBold-sub.ttf')
SERIF = os.path.join(FONTS, 'EBGaramond-Medium-sub.ttf')
SANS = os.path.join(FONTS, 'Inter-Medium-sub.otf')
MONO = os.path.join(FONTS, 'JetBrainsMono-Medium-sub.ttf')
S = 8				# supersampling

# the flame, in units of the ring's radius, centre (0, 0), y down
def bez(p0, p1, p2, p3, n=40):
    return [((1-t)**3*p0[0] + 3*(1-t)**2*t*p1[0] + 3*(1-t)*t*t*p2[0] + t**3*p3[0],
             (1-t)**3*p0[1] + 3*(1-t)**2*t*p1[1] + 3*(1-t)*t*t*p2[1] + t**3*p3[1])
            for t in [i/n for i in range(n+1)]]

def path(start, segs):
    pts, cur = [start], start
    for a, b, c in segs:
        pts += bez(cur, a, b, c)[1:]
        cur = c
    return pts

OUTER = path((0, 0.62), [
    ((-0.36, 0.62), (-0.58, 0.36), (-0.52, 0.04)),
    ((-0.48, -0.22), (-0.50, -0.42), (-0.40, -0.60)),	# left tongue
    ((-0.36, -0.42), (-0.30, -0.34), (-0.20, -0.30)),
    ((-0.36, -0.70), (-0.08, -0.96), (0.14, -1.30)),	# the tall one
    ((0.06, -1.00), (0.42, -0.80), (0.22, -0.40)),
    ((0.30, -0.46), (0.40, -0.52), (0.42, -0.64)),	# right tongue
    ((0.56, -0.40), (0.60, -0.16), (0.52, 0.08)),
    ((0.56, 0.36), (0.36, 0.62), (0, 0.62))])
INNER = path((-0.20, 0.50), [
    ((-0.40, 0.20), (-0.30, -0.40), (0.04, -0.80)),
    ((0.00, -0.46), (0.42, -0.20), (0.20, 0.50))])

def emblem(d, cx, cy, r, lw):
    """Ink 0 on paper 255, in supersampled pixels."""
    T = lambda pts: [((cx + x*r)*S, (cy + y*r)*S) for x, y in pts]
    w = lambda v: max(1, int(v*S))
    box = lambda rr: (cx*S - rr*r*S, cy*S - rr*r*S, cx*S + rr*r*S, cy*S + rr*r*S)
    d.ellipse(box(1.0), outline=0, width=w(lw))
    d.ellipse(box(0.86), outline=0, width=w(lw*0.8))
    for k in range(3):					# the arcs either side
        rr = 0.62 + 0.07*k
        d.arc(box(rr), 150 + k*6, 205, fill=0, width=w(lw*0.75))
        d.arc(box(rr), -25, 30 - k*6, fill=0, width=w(lw*0.75))
    # the flame: paper inside hides the rings behind it, then its line
    o = T(OUTER)
    d.polygon(o, fill=255)
    d.line(o + [o[1]], fill=0, width=w(lw), joint='curve')
    d.line(T(INNER), fill=0, width=w(lw*0.85), joint='curve')
    # the I, with a little paper around it so the flame's line stops short
    f = ImageFont.truetype(SERIF_I, int(r*1.05*S))
    l, t, rt, b = d.textbbox((0, 0), 'I', font=f)
    top = (cy - 0.02*r)*S
    d.rectangle((cx*S - (rt-l)/2 - w(1.5), top - w(1.5),
                 cx*S + (rt-l)/2 + w(1.5), top + (b-t)), fill=255)
    d.text((cx*S - (rt-l)/2 - l, top - t), 'I', font=f, fill=0)
    for a in (50, 90, 135, -50, -90, -135):		# the nodes
        x = cx + r*math.sin(math.radians(a))
        y = cy - r*math.cos(math.radians(a))
        nr = 0.065*r
        d.ellipse(((x-nr)*S, (y-nr)*S, (x+nr)*S, (y+nr)*S), fill=255, outline=0, width=w(lw*0.85))

def spaced(d, text, font, y, track, cx=None, x=None, right=None):
    """Letter-spaced text with its cap top at y (screen pixels)."""
    size = font.size
    adv = [d.textlength(c, font=font) + track*size for c in text]
    tw = sum(adv) - track*size
    X = cx*S - tw/2 if cx is not None else (right*S - tw if right is not None else x*S)
    top = d.textbbox((0, 0), 'I', font=font)[1]
    for c, a in zip(text, adv):
        d.text((X, y*S - top), c, font=font, fill=0)
        X += a

W, H = 800, 480				# the panel; the design is at 400x240

def draw():
    """The screen, 0 ink and 255 paper."""
    im = Image.new('L', (W//2*S, H//2*S), 255)
    d = ImageDraw.Draw(im)
    cx = W/4
    emblem(d, cx, 84, 40, 1.5)
    spaced(d, 'INFERNO OS', ImageFont.truetype(SERIF, 22*S), 144, 0.14, cx=cx)
    spaced(d, 'DISTRIBUTED OPERATING SYSTEM', ImageFont.truetype(SANS, 9*S), 175, 0.08, cx=cx)
    spaced(d, 'SLEEPING', ImageFont.truetype(MONO, 9*S), 198, 0.3, cx=cx)
    return im.resize((W, H), Image.LANCZOS).point(lambda v: 255 if v >= 128 else 0)

def runs(px):
    """The lengths of the runs, white first; 255 is 255 and it goes on."""
    out, colour, n = bytearray(), 255, 0
    for v in px + bytes([256 - 1 - px[-1]]):	# one more, to end the last run
        if v != colour:
            out += b'\xff'*(n//255) + bytes([n%255])
            colour, n = v, 0
        n += 1
    return out

im = draw()
if len(sys.argv) == 3 and sys.argv[1] == '--preview':
    os.makedirs(sys.argv[2], exist_ok=True)
    im.save(os.path.join(sys.argv[2], 'sleep-light.png'))
    im.point(lambda v: 255 - v).save(os.path.join(sys.argv[2], 'sleep-dark.png'))
else:
    b = runs(im.tobytes())
    with open(os.path.join(ROOT, 'inferno-os/os/reterminal-sticky/sleeppic.c'), 'w') as f:
        f.write('/* made by scripts/sleepscreen.py -- do not edit */\n#include "u.h"\n\n'
                '__attribute__((section(".iromdata"))) uchar sleeppic[%d] = {\n' % len(b))
        for i in range(0, len(b), 20):
            f.write('\t' + ','.join(map(str, b[i:i+20])) + ',\n')
        f.write('};\n')
