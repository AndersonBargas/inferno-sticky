#!/usr/bin/env python3
"""Make a photo ready to be the Sticky's wallpaper.

A phone's photo is far bigger than the 1 megapixel the device decodes
(module/wallpaper.m).  This crops it to the screen's 5:3, scales it to
800x480 and turns it grey; copy the result to wallpapers/ on the microSD
card (or /data/wallpapers) and pick it in Virgil.

  python3 scripts/mkwallpaper.py photo.jpg [out.png]
"""
import sys
from PIL import Image, ImageOps

W, H = 800, 480


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    src = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else src.rsplit(".", 1)[0] + "_sticky.png"
    im = ImageOps.exif_transpose(Image.open(src)).convert("L")
    im = ImageOps.fit(im, (W, H), Image.LANCZOS)
    im = ImageOps.autocontrast(im, cutoff=1)
    im.save(out, optimize=True)
    print(out)


if __name__ == "__main__":
    main()
