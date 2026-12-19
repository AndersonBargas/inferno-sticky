#!/usr/bin/env python3
"""Draw the wallpapers that come with the system (rootimg/lib/wallpapers).

Original drawings, made here, so they carry no one else's rights:

  Nine_circles.png  Dante's funnel: nine rings narrowing down to the pit
  Paradiso_rays.png light from the top, rays over plain paper

800x480 grey PNG (the 1x screen); the wm scales them down for 2x and
keeps them in the panel's 4 tones.  Light on purpose: black windows and
the toolbar sit on top.

  python3 scripts/mkwallpapers.py
"""
import math, os
from PIL import Image, ImageDraw

W, H = 800, 480
OUT = os.path.join(os.path.dirname(__file__), "..", "rootimg", "lib", "wallpapers")


def circles():
    im = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(im)
    cx, cy = W // 2, int(H * 0.86)
    # nine rings, wide at the top, narrowing and darkening towards the pit
    for k in range(9):
        t = k / 8
        rx = int(W * 0.78 * (1 - t) + 24)
        ry = int(H * 0.82 * (1 - t) + 10)
        tone = int(250 - 90 * t)
        d.ellipse((cx - rx, cy - ry, cx + rx, cy + ry), fill=tone, outline=0, width=2)
    return im


def rays():
    im = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(im)
    cx, cy = W // 2, -60
    n = 36
    for k in range(n):
        if k % 2:
            continue
        a0 = math.pi * (k / n)
        a1 = math.pi * ((k + 1) / n)
        R = 1400
        p0 = (cx + R * math.cos(a0), cy + R * math.sin(a0))
        p1 = (cx + R * math.cos(a1), cy + R * math.sin(a1))
        d.polygon([(cx, cy), p0, p1], fill=228)
    d.ellipse((cx - 120, cy - 120, cx + 120, cy + 120), fill=255, outline=0, width=2)
    return im


def main():
    os.makedirs(OUT, exist_ok=True)
    for name, f in (("Nine_circles.png", circles), ("Paradiso_rays.png", rays)):
        p = os.path.join(OUT, name)
        f().save(p, optimize=True)
        print(p, os.path.getsize(p))


if __name__ == "__main__":
    main()
