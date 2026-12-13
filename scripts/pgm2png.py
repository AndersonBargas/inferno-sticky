#!/usr/bin/env python3
"""PGM (P5) -> PNG 8-bit cinza, sem Pillow (zlib puro)."""
import sys, zlib, struct

def pgm2png(src, dst, scale=2):
    d = open(src, 'rb').read()
    # header: P5 <w> <h> <max>\n
    parts = []
    i = 0
    while len(parts) < 4:
        while d[i:i+1].isspace(): i += 1
        if d[i:i+1] == b'#':
            while d[i:i+1] not in (b'\n', b''): i += 1
            continue
        j = i
        while not d[j:j+1].isspace(): j += 1
        parts.append(d[i:j]); i = j
    while d[i:i+1].isspace(): i += 1
    w, h = int(parts[1]), int(parts[2])
    px = d[i:i+w*h]
    assert len(px) == w*h, (len(px), w*h)
    if scale != 1:
        rows = []
        for y in range(h):
            row = px[y*w:(y+1)*w]
            rows.append(b''.join(bytes([b])*scale for b in row))
        big = b''.join(r*scale for r in rows)
        w, h, px = w*scale, h*scale, big
    raw = b''.join(b'\x00' + px[y*w:(y+1)*w] for y in range(h))
    def chunk(t, data):
        c = struct.pack('>I', len(data)) + t + data
        return c + struct.pack('>I', zlib.crc32(t + data) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 0, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 9))
    png += chunk(b'IEND', b'')
    open(dst, 'wb').write(png)
    print("%s -> %s (%dx%d)" % (src, dst, w, h))

if __name__ == '__main__':
    pgm2png(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 2)
