#!/bin/sh
# Test the images of the Metalio E-Ink4 Plus's panel on the host: what
# epdimg.c puts on the bus has to be the screen, turned and dithered.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-epdimg
mkdir -p "$OUT"
${CC:-cc} -O2 -w -fno-builtin -I "$ROOT/inferno-os/Inferno/riscv/include" \
	-c "$ROOT/inferno-os/os/metalio-plus/epdimg.c" -o "$OUT/epdimg.o"
${CC:-cc} -O2 -Wall -Wno-parentheses -o "$OUT/test" \
	"$ROOT/scripts/test-epdimg.c" "$OUT/epdimg.o"
"$OUT/test"
