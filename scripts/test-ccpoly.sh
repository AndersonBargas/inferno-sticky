#!/bin/sh
# Test ChaCha20-Poly1305 (libsec/port/ccpoly.c) on the host: the vectors of
# RFC 8439, the carries at the edges of Poly1305, every length up to four
# blocks at every alignment, and forged tags.
#
#   ./scripts/test-ccpoly.sh
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-ccpoly
rm -rf "$OUT"
mkdir -p "$OUT"
# ccpoly.c finds these before the kernel's headers: test-ccpoly.c has it all
: > "$OUT/os.h"
: > "$OUT/libsec.h"
cp "$ROOT/inferno-os/libsec/port/ccpoly.c" "$OUT/ccpoly.c"
${CC:-cc} -O1 -g -w -fsanitize=address,undefined \
	-o "$OUT/test" -I "$OUT" "$ROOT/scripts/test-ccpoly.c"
"$OUT/test" "$@"
