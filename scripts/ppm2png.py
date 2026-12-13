#!/usr/bin/env python3
"""Converte o PPM (P6) do `screendump` do QEMU em PNG, sem Pillow.

    ./scripts/ppm2png.py /tmp/tela.ppm /tmp/tela.png

O HMP do QEMU 9.2 escreve PNG ou PPM; o PPM serve para nao depender de
nenhuma biblioteca de imagem no host.
"""

import struct
import sys
import zlib


def ppm2png(src: str, dst: str) -> tuple[int, int]:
    data = open(src, "rb").read()
    fields = data.split(b"\n", 3)
    if len(fields) != 4 or fields[0] != b"P6":
        raise SystemExit(f"ppm2png: {src}: esperava P6")
    width, height = map(int, fields[1].split())
    maxval = int(fields[2])
    if maxval != 255:
        raise SystemExit(f"ppm2png: {src}: maxval {maxval} nao suportado")
    pixels = fields[3]
    if len(pixels) < width * height * 3:
        raise SystemExit(f"ppm2png: {src}: faltam bytes")

    stride = width * 3
    raw = b"".join(b"\x00" + pixels[y * stride:(y + 1) * stride]
                   for y in range(height))

    def chunk(tag: bytes, payload: bytes) -> bytes:
        return (struct.pack(">I", len(payload)) + tag + payload +
                struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))

    png = (b"\x89PNG\r\n\x1a\n" +
           chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(raw, 6)) +
           chunk(b"IEND", b""))
    with open(dst, "wb") as f:
        f.write(png)
    return width, height


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit("uso: ppm2png.py entrada.ppm saida.png")
    w, h = ppm2png(sys.argv[1], sys.argv[2])
    print(f"ppm2png: {sys.argv[2]} ({w}x{h})")


if __name__ == "__main__":
    main()
