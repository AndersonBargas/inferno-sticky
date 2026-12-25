#!/usr/bin/env python3
"""Draw the title bar's button glyphs (rootimg/icons/tk/*.bit).

Plain 1-bit Inferno images ("k1", uncompressed): a set bit is drawn in
the button's foreground, so the glyph takes the title bar's colours, black
on paper or paper on black (appl/sticky/lib/titlebar.b).  Flat shapes with
2-pixel strokes, no shading: the e-ink panel shows them in its fast mono
update at both scales.

    python3 scripts/mktitlebits.py
"""

import os

N = 12

GLYPHS = {
    # close: an X
    "exit": [
        "##........##",
        "###......###",
        ".###....###.",
        "..###..###..",
        "...######...",
        "....####....",
        "....####....",
        "...######...",
        "..###..###..",
        ".###....###.",
        "###......###",
        "##........##",
    ],
    # maximise: a window outline with a heavy top
    "maxf": [
        "############",
        "############",
        "############",
        "##........##",
        "##........##",
        "##........##",
        "##........##",
        "##........##",
        "##........##",
        "##........##",
        "############",
        "############",
    ],
    # to the task bar: a bar at the bottom
    "task": [
        "............",
        "............",
        "............",
        "............",
        "............",
        "............",
        "............",
        "............",
        "............",
        "############",
        "############",
        "............",
    ],
    "help": [
        "...######...",
        "..########..",
        "..##....##..",
        "........##..",
        ".......###..",
        ".....####...",
        "....###.....",
        "....##......",
        "............",
        "....##......",
        "....##......",
        "............",
    ],
    "ok": [
        "............",
        "..........##",
        ".........###",
        "........###.",
        ".......###..",
        "##....###...",
        "###..###....",
        ".######.....",
        "..####......",
        "...##.......",
        "............",
        "............",
    ],
}


def image(rows):
    w, h = len(rows[0]), len(rows)
    hdr = "".join("%11s " % f for f in ("k1", 0, 0, w, h)).encode()
    data = bytearray()
    for r in rows:
        assert len(r) == w
        bits = 0
        nbits = 0
        line = bytearray()
        for c in r:
            bits = bits << 1 | (c == "#")
            nbits += 1
            if nbits == 8:
                line.append(bits)
                bits = nbits = 0
        if nbits:
            line.append(bits << (8 - nbits))
        data += line
    return hdr + bytes(data)


def main():
    d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "rootimg", "icons", "tk")
    for name, rows in GLYPHS.items():
        assert len(rows) == N
        with open(os.path.join(d, name + ".bit"), "wb") as f:
            f.write(image(rows))
        # the same twice the size, for scale 1
        with open(os.path.join(d, name + "2.bit"), "wb") as f:
            f.write(image(["".join(c * 2 for c in r) for r in rows for _ in "12"]))
    print("mktitlebits: %d glyphs, two sizes, in rootimg/icons/tk" % len(GLYPHS))


if __name__ == "__main__":
    main()
