#!/bin/sh
# Out-of-memory and fault tests in QEMU, with a kernel built with failpoints
# (FAULTTEST=1, see os/esp32s3/esp32s3.mk; never in a release).
#
#   ./scripts/faulttest-qemu.sh build   # out/faulttest/flash.bin (needs scripts/env.sh)
#   ./scripts/faulttest-qemu.sh run     # boot it in QEMU and check the UART log
#   ./scripts/faulttest-qemu.sh         # both
#
# What runs (esp32s3-devkitc image: the shell reads the UART):
#   pooltest   at boot (port/alloc.c): each pool is refused its arenas,
#              by the failpoint and by an xalloc with nothing left; it
#              must be left as it was and grow once memory is back.
#   jitfault   (appl/test/jitfault.b): the JIT fails at each of its
#              allocations in turn; the module must run right, compiled
#              or not, and nothing may stay allocated.
#   jitcheck   (appl/bench/jitcheck.b) compiled and then interpreted
#              (echo 0 > /dev/jit): the regression test of the JIT.
#
#   kerntest   in the kernel (os/port/faulttest.c): a clock tick inside
#              lock(), kernel processes that end by mistake, the stack
#              guard and high-water mark, nested interrupts, the boot
#              stack, a broken heap header; and, during procfull, a
#              process that ends while nobody runs the Dis VM.
#   memtest    at boot (os/esp32s3/memtest.c): memmove, memset and memcmp
#              against byte loops.
#   styxfault  (appl/test/styxfault.b): broken peers on both sides of a
#              9P connection.
#   procfull   (appl/test/procfull.b): more blocked Dis processes than
#              the machine has kernel processes.
#   memfault   (appl/test/memfault.b): each kernel allocation of a 9P
#              mount, and of processes and channels, refused in turn.
#
# `build' needs the boot loader and the .dis of scripts/build-all.sh.
# BOARD and OUT make the same image of another board, elsewhere:
# scripts/clocktest-qemu.py needs the Sticky's too.
# The log goes to out/smoke/faulttest.log.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-$ROOT/out/faulttest}
LOG=$ROOT/out/smoke/faulttest.log
BOARD=${BOARD:-esp32s3-devkitc}
STEP=${1:-all}

if [ "$STEP" = build ] || [ "$STEP" = all ]; then
	K=$ROOT/inferno-os/os/$BOARD
	BOOT=${BOOTLOADER:-$ROOT/out/bootloader/bootloader/bootloader.bin}
	test -f "$BOOT" || { echo "faulttest: no boot loader $BOOT (scripts/build-all.sh)" >&2; exit 1; }
	make -C "$K" clean >/dev/null 2>&1 || true
	make -C "$K" rootfs
	make -C "$K" image FAULTTEST=1
	mkdir -p "$OUT"
	cp "$K/kernel.bin" "$K/kernel.elf" "$K/rootfs.img" "$OUT/"
	BOARD=$BOARD BOOTLOADER=$BOOT "$ROOT/scripts/mkflash.sh" \
		"$K/kernel.bin" "$OUT/flash.bin" "$K/rootfs.img"
	# no object with the failpoints stays behind for the next build
	make -C "$K" clean >/dev/null 2>&1 || true
fi

[ "$STEP" = run ] || [ "$STEP" = all ] || exit 0

IMG=$OUT/flash.bin
test -f "$IMG" || { echo "faulttest: no image $IMG ($0 build)" >&2; exit 1; }
QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
export QEMU
test -x "$QEMU" || { echo "faulttest: $QEMU missing (./qemu/build.sh)" >&2; exit 1; }
mkdir -p "$(dirname "$LOG")"
rm -f "$LOG"

(
	sleep 25
	printf 'jitfault\n'
	sleep 10
	printf 'jitcheck\n'
	sleep 15
	printf 'echo 0 > /dev/jit; jitcheck\n'
	sleep 30
	printf 'echo 1 > /dev/jit; styxfault\n'
	sleep 40
	printf 'procfull\n'
	sleep 25
	printf 'memfault\n'
	sleep 50
) | "$ROOT/scripts/runqemu.sh" "$IMG" 200 2>&1 | tr -d '\r' >"$LOG" || true

FAIL=0
expect() {
	# expect <description> <count> <extended regex>
	n=$(grep -Ec "$3" "$LOG" || true)
	if [ "$n" -eq "$2" ]; then
		echo "faulttest: ok   $1"
	else
		echo "faulttest: FAIL $1 (/$3/ $n times in $LOG, expected $2)" >&2
		FAIL=1
	fi
}
expect "pools survive refused arenas"       1 'pooltest: all ok$'
expect "the JIT survives each allocation failing" 1 '^jitfault: all ok$'
expect "jitcheck compiled"                  1 '^jitcheck: all ok$'
# interpreted, a nil dereference reads near 0xFFFFFFFF on this port and
# raises nothing (docs/dis-jit.md): that check, and only that one, fails
expect "jitcheck interpreted"               1 '^jitcheck: 1 FAILED$'
expect "jitcheck interpreted: only the nil" 1 '^FAIL nil:'
expect "scheduler, kprocs, stacks, heap"    1 'kerntest: all ok$'
expect "memmove, memset, memcmp"            1 'memtest: all ok$'
expect "broken 9P peers"                    1 '^styxfault: all ok$'
expect "more blocked processes than slots"  1 '^procfull: all ok$'
expect "each allocation refused: 9P, channels" 1 '^memfault: all ok$'
expect "a freed slot goes to the VM"        1 'kerntest: the slot of a dead process goes to the VM: ok$'
if grep -E 'FAIL|panic|deadlock:|lock loop|no procs|Broken:|link typecheck' "$LOG" |
   grep -Ev '^FAIL nil:|^jitcheck: 1 FAILED$' >&2; then
	echo "faulttest: FAIL the log has failures" >&2
	FAIL=1
fi
if [ "$FAIL" != 0 ]; then
	tail -40 "$LOG" >&2
	exit 1
fi
echo "faulttest: ok ($LOG)"
