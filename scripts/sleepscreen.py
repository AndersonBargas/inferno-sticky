#!/usr/bin/env python3
"""Draw the sleep screen: the InfernoOS emblem and its words.

Writes rootimg/icons/sleep-<k>.bit: an uncompressed k2 Inferno image of
the whole screen (k=1: 400x240, k=2: 800x480).  It is a mask with the
edges smoothed in the panel's 4 tones, paper at 3 and ink at 0: wm/power
fills the window with the theme's ink and paints its paper through the
mask (the light screen, the default), or the other way round (the dark
one, sleepscreen=dark), so one file serves both and the colours come
from the theme.  The sleep screen
is drawn with a grey full refresh (epdctl "clean grey"), the mode that shows
the 4 tones.

The emblem: a flame around a serif "I", in two rings with six nodes and
three short arcs either side.  Below, INFERNO OS, DISTRIBUTED OPERATING
SYSTEM and DIS VM . STYX PROTOCOL . SLEEPING; at 1x two footers in the
corners.  No dithering: on e-ink it turns to noise.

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

def draw(k):
    """The screen at scale k (1: 400x240, 2: 800x480), grey 0 ink .. 255 paper."""
    W, H = 400*k, 240*k
    u = k/2					# the design is at 800x480
    im = Image.new('L', (W*S, H*S), 255)
    d = ImageDraw.Draw(im)
    cx = W/2
    if k == 2:
        emblem(d, cx, 164, 74, 2.4)
        spaced(d, 'INFERNO OS', ImageFont.truetype(SERIF, 40*S), 276, 0.14, cx=cx)
        spaced(d, 'DISTRIBUTED OPERATING SYSTEM', ImageFont.truetype(SANS, 15*S), 331, 0.09, cx=cx)
        mono = ImageFont.truetype(MONO, 12*S)
        spaced(d, 'DIS VM  \u2022  STYX PROTOCOL  \u2022  SLEEPING', mono, 362, 0.06, cx=cx)
        spaced(d, 'DIS VM // STYX 9P', mono, 446, 0.06, x=26)
        spaced(d, '\u2022 STANDBY \u2022 [SLEEP]', mono, 446, 0.06, right=W-26)
    else:
        # at 2x every pixel is four on the glass: the small words would
        # be a smudge, so the corners go and the rest is a bit larger
        emblem(d, cx, 84, 40, 1.5)
        spaced(d, 'INFERNO OS', ImageFont.truetype(SERIF, 22*S), 144, 0.14, cx=cx)
        spaced(d, 'DISTRIBUTED OPERATING SYSTEM', ImageFont.truetype(SANS, 9*S), 175, 0.08, cx=cx)
        spaced(d, 'SLEEPING', ImageFont.truetype(MONO, 9*S), 198, 0.3, cx=cx)
    return im.resize((W, H), Image.LANCZOS)

def tones(im):
    """Grey to the panel's 4 levels: 0 ink, 3 paper."""
    return im.point(lambda v: min(3, (v*3 + 127)//255))

def writebit(lv, path):
    w, h = lv.size
    bpl = (w*2 + 7)//8
    px = lv.load()
    out = bytearray(('%11s %11d %11d %11d %11d ' % ('k2', 0, 0, w, h)).encode())
    for y in range(h):
        row = bytearray(bpl)
        for x in range(w):
            row[x >> 2] |= px[x, y] << (6 - 2*(x & 3))
        out += row
    open(path, 'wb').write(out)

prev = None
if len(sys.argv) == 3 and sys.argv[1] == '--preview':
    prev = sys.argv[2]
    os.makedirs(prev, exist_ok=True)
PANEL = (0x22, 110, 176, 0xEE)		# the 4 tones roughly as the glass shows them
for k in (1, 2):
    lv = tones(draw(k))
    if prev:
        light = lv.point(lambda v: PANEL[min(v, 3)])
        dark = lv.point(lambda v: PANEL[3 - min(v, 3)])
        light.save('%s/sleep-light-%d.png' % (prev, k))
        dark.save('%s/sleep-dark-%d.png' % (prev, k))
    else:
        writebit(lv, os.path.join(ROOT, 'rootimg/icons/sleep-%d.bit' % k))
