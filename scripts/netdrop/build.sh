#!/bin/sh
# out/netdrop/flash.bin: the Sticky with a shell on the UART, the emulated
# Ethernet card and the failpoints, for run.py, hold.py,
# kill.py and late.py (needs scripts/env.sh and the boot loader and .dis of
# scripts/build-all.sh; never a release image); and out/netdrop/netkill.dis, which the last two copy into it
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/out/netdrop
BOARD=reterminal-sticky
K=$ROOT/inferno-os/os/$BOARD
BOOT=${BOOTLOADER:-$ROOT/out/bootloader/bootloader/bootloader.bin}
test -f "$BOOT" || { echo "netdrop: no boot loader $BOOT (scripts/build-all.sh)" >&2; exit 1; }
make -C "$K" clean >/dev/null 2>&1 || true
make -C "$K" rootfs
make -C "$K" image INITMOD=/dis/sh.dis QEMUETH=1 FAULTTEST=1
mkdir -p "$OUT"
"${LIMBO:-$ROOT/out/host/limbo}" -I"$ROOT/inferno-os/module" \
	-o "$OUT/netkill.dis" "$ROOT/scripts/netdrop/netkill.b"
cp "$K/kernel.elf" "$OUT/"
BOARD=$BOARD BOOTLOADER=$BOOT "$ROOT/scripts/mkflash.sh" \
	"$K/kernel.bin" "$OUT/flash.bin" "$K/rootfs.img"
# no object with the failpoints stays behind for the next build
make -C "$K" clean >/dev/null 2>&1 || true
