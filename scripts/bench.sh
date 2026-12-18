#!/bin/sh
# Build and run the Dis micro-benchmark (inferno-os/appl/bench/bench.b).
#
#   ./scripts/bench.sh qemu [scale] [seconds]
#       compile, build rootfs+image with INITMOD=/dis/bench.dis, run in
#       QEMU and filter the log (bench/dispro/beat).  Default: scale 10
#       (the kernel clock has 10 ms resolution; at scale 1 the short
#       tests report 0 ms in QEMU), 45 s of QEMU.
#
#   ./scripts/bench.sh image [scale]
#       only build out/flash-bench.bin (16 MB) to flash on the Sticky at
#       0x0.  Default scale 1 (on silicon each test takes ~1-3 s).
#
# Environment:
#   DISPROF=1            instrument the kernel (instr/s + top-16 opcodes)
#   DISPAIR=1            with DISPROF, also count opcode pairs
#   DISPROFMS=20000      when to dump the histogram (ms of uptime)
#   QEMU=0               do not run QEMU (only build the image)
#   JIT=0                interpreted (the JIT is on by default; docs/dis-jit.md)
#   HOTDEC=1             the inlined decode of the delivery image
#   ICOUNT=2             deterministic clock in QEMU (see runqemu.sh)
#
# The log goes to out/bench-<mode>.log and the hot lines also to stdout.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
MODE=${1:-qemu}
case "$MODE" in
qemu)  SCALE=${2:-10}; SECS=${3:-45} ;;
image) SCALE=${2:-1};  SECS=0 ;;
*) echo "usage: $0 [qemu|image] [scale] [seconds]" >&2; exit 1 ;;
esac

BENCH=$ROOT/inferno-os/appl/bench/bench.b
LIMBO=$ROOT/hostbuild/limbo
TMP=$ROOT/out/tmp/bench-$SCALE.b
LOG=$ROOT/out/bench-$MODE.log

test -x "$LIMBO" || { echo "$LIMBO does not exist (hostbuild/)" >&2; exit 1; }

mkdir -p "$ROOT/out/tmp"
sed "s/^Scale: con 1;/Scale: con $SCALE;/" "$BENCH" > "$TMP"
grep -q "^Scale: con $SCALE;" "$TMP" || {
	echo "could not set Scale in $BENCH" >&2; exit 1; }

"$LIMBO" -I "$ROOT/inferno-os/module" -o "$ROOT/rootimg/dis/bench.dis" "$TMP"
echo "bench: scale $SCALE -> rootimg/dis/bench.dis"

MK="INITMOD=/dis/bench.dis"
[ -n "${DISPROF:-}" ] && MK="$MK DISPROF=$DISPROF"
[ -n "${DISPAIR:-}" ] && MK="$MK DISPAIR=$DISPAIR"
[ -n "${DISPROFMS:-}" ] && MK="$MK DISPROFMS=$DISPROFMS"
[ -n "${JIT:-}" ] && MK="$MK JIT=$JIT"
[ -n "${HOTDEC:-}" ] && MK="$MK HOTDEC=$HOTDEC"

cd "$ROOT/inferno-os/os/${BOARD:-reterminal-sticky}"
make rootfs >/dev/null
# shellcheck disable=SC2086
make image $MK >/dev/null

if [ "$MODE" = image ]; then
	cd "$ROOT"
	./scripts/mkflash.sh "" "$ROOT/out/flash-bench.bin"
	echo "bench: out/flash-bench.bin (flash at 0x0, 16 MB, dio)"
	exit 0
fi

cd "$ROOT"
./scripts/mkflash.sh "" "$ROOT/out/flash-bench.bin" >/dev/null
[ "${QEMU:-1}" = 0 ] && { echo "bench: image ready, QEMU off"; exit 0; }

PSRAM=8 ./scripts/runqemu.sh "$ROOT/out/flash-bench.bin" "$SECS" > "$LOG" 2>&1 || true
echo "bench: log at $LOG"
grep -E "^(\[ *[0-9.]+\] )?(bench|dispro|beat:|schedmod|disinit: root)" "$LOG" || {
	echo "bench: nothing in the log -- see $LOG" >&2; exit 1; }
