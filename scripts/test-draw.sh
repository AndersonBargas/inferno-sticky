#!/bin/sh
# libmemdraw's memimagedraw on the host, against the pixels of the version
# before its loops were made faster: every format, operator, mask, clipping,
# alignment and overlap, drawn at random (scripts/test-draw.c).
#
#   ./scripts/test-draw.sh
#   DRAWC=/tmp/old-draw.c ./scripts/test-draw.sh -v > /tmp/old  # one line per
#   ./scripts/test-draw.sh -v > /tmp/new                        # case, to diff
#   ./scripts/test-draw.sh -v 1234                              # only case 1234
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-draw
I=$ROOT/inferno-os
DRAWC=${DRAWC:-$I/libmemdraw/draw.c}
mkdir -p "$OUT/include"

# ulong has 32 bits in the kernel, and memdraw counts on it
sed 's/^typedef	unsigned long	ulong;/typedef unsigned int ulong;/' \
	"$I/Inferno/riscv/include/u.h" > "$OUT/include/u.h"
grep -q '^typedef unsigned int ulong;' "$OUT/include/u.h" || {
	echo "test-draw: ulong not found in u.h; fix the sed above" >&2
	exit 1
}

# the kernel's functions must not have the names of the host's libc
# -fno-pie: wordaddr keeps an address in a ulong
# shellcheck disable=SC2086
${CC:-cc} -O2 -g -w -ffreestanding -fno-stack-protector -fno-strict-aliasing -fwrapv \
	-fcommon -fno-pie -no-pie -std=gnu89 -fplan9-extensions ${SAN:-} \
	-D'USED(...)=((void)0)' -Dmemmove=k_memmove -Dmemset=k_memset -Dmalloc=k_malloc -Dmallocz=k_mallocz -Dfree=k_free \
	-nostdinc -I "$OUT/include" -I "$I/include" -I "$I/Inferno/riscv/include" \
	-o "$OUT/test" "$ROOT/scripts/test-draw.c" "$DRAWC" \
	"$I/libmemdraw/alloc.c" "$I/libmemdraw/cmap.c" \
	"$I/libdraw/arith.c" "$I/libdraw/badrect.c" "$I/libdraw/bytesperline.c" \
	"$I/libdraw/chan.c" "$I/libdraw/drawrepl.c" "$I/libdraw/rectclip.c"
"$OUT/test" "$@"
