#!/bin/sh
# memmove, memset and memcmp (libkern) on the host, against the byte loops
# they replaced: every size, alignment and overlap that takes a different
# path through them, and buffers that end at an unmapped page.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-mem
mkdir -p "$OUT"
for f in memmove memset memcmp; do
	# -ffreestanding -Os: as the kernel is built; the names must not be
	# those of the host's libc
	${CC:-cc} -Os -g -w -ffreestanding -fno-stack-protector -std=gnu89 \
		-Dmemmove=k_memmove -Dmemcpy=k_memcpy -Dmemset=k_memset -Dmemcmp=k_memcmp \
		-nostdinc -I "$ROOT/inferno-os/include" -I "$ROOT/inferno-os/Inferno/riscv/include" \
		-c "$ROOT/inferno-os/libkern/$f.c" -o "$OUT/$f.o"
done
${CC:-cc} -O2 -g -Wall -fno-builtin -o "$OUT/test" "$ROOT/scripts/test-mem.c" \
	"$OUT/memmove.o" "$OUT/memset.o" "$OUT/memcmp.o"
"$OUT/test"
