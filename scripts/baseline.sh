#!/bin/sh
# Baseline metrics for inferno-sticky: build, run in QEMU, measure, tabulate.
#
#   ./scripts/baseline.sh                     # 3 reps, 120 s idle, bench, typing
#   ./scripts/baseline.sh --quick             # 1 rep, 20 s idle, short bench
#   ./scripts/baseline.sh --flags "IDLEGC=1" --tag=-idlegc
#   ./scripts/baseline.sh --no-build --no-bench --no-typing -o out/baseline/run1
#   ./scripts/baseline.sh --compare DIR_A DIR_B
#
# Every run creates a self-contained directory (default
# out/baseline/YYYYMMDD-HHMM[-tag]/) with:
#
#   metrics.tsv        the stable table (median/min/max over the reps)
#   metrics-raw.tsv    one line per repetition (for the A/B diff)
#   build-info         git rev, build flags, kernel/rootfs sizes
#   repN/seq.log|png   palm + cards 01..08 (the stability sequence)
#   repN/idle.log|png  idle run (the beat lines prove ref/draw do not move)
#   click.log|png      the documented frame (no-regression gate)
#   bench-N.log        Dis benchmark image (bench + dispro)
#   typing.log|png     TapTrace probe build (key latency)
#   build.log          make/mkflash output
#
# The instruments are the ones already in the tree: perf.c boot marks,
# beat.c counters (ref/draw/mem/free/procs/vm/gc), epd.c refresh lines
# (part/nchg/wave/total), Mesa's `mesa: toque' line and DISPROF.  This
# script adds no measurement of its own; it only runs the same QEMU
# launcher the tests use and parses the logs.
#
# Images (all QEMU-only probe variants are rebuilt into the tree and the
# delivery image is restored at the end):
#   1. mesa   : $BASE_FLAGS (the delivery config, see below) + $EXTRA
#   2. bench  : INITMOD=/dis/bench.dis DISPROF=1, scale 10 (--bench-secs)
#   3. trace  : the same Mesa build with TapTrace=1 (key latency)
#
# --flags passes extra Makefile variables (e.g. IDLEGC=1 HOTDEC=1) and is
# how the A/B of docs/dis-performance.md is run; the flags enter .imgconf,
# so the relevant objects are rebuilt.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

SEQ_TAPS="16,16;105,228;143,228;181,228;219,228;257,228;295,228;333,228;371,228"
TYPE_TAPS="371,228;100,52;29,126;67,126"
FRAME_SHA=5b1a4a2c5ba209ba9df084acd14ef2614c025b05d9b3323c47a5301c93ceaf38
# delivery image: the flags the baseline measures and README documents.
# IDLEGC/HOTDEC were adopted after the A/B in docs/baseline.md (the
# Makefile defaults stay off; the image turns them on explicitly).
BASE_FLAGS="EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1"

usage() {
	sed -n '2,40p' "$0" | sed 's/^# \{0,1\}//'
}

REPS=3
IDLE=120
BENCH_REPS=2
BENCH_SECS=45
BENCH=1
TYPING=1
BUILD=1
QUICK=0
EXTRA=""
TAG=""
OUTDIR=""
COMPARE=""

while [ $# -gt 0 ]; do
	case "$1" in
	-n|--reps)	REPS=$2; shift 2 ;;
	--idle)		IDLE=$2; shift 2 ;;
	--bench-reps)	BENCH_REPS=$2; shift 2 ;;
	--bench-secs)	BENCH_SECS=$2; shift 2 ;;
	--no-bench)	BENCH=0; shift ;;
	--no-typing)	TYPING=0; shift ;;
	--no-build)	BUILD=0; shift ;;
	--quick)	QUICK=1; shift ;;
	--flags)	EXTRA=$2; shift 2 ;;
	--flags=*)	EXTRA=${1#--flags=}; shift ;;
	--tag)		TAG=$2; shift 2 ;;
	--tag=*)	TAG=${1#--tag=}; shift ;;
	-o|--out)	OUTDIR=$2; shift 2 ;;
	--compare)	COMPARE=$2; COMPARE_B=$3; shift 3 ;;
	-h|--help)	usage; exit 0 ;;
	*)		echo "baseline.sh: opcao desconhecida: $1" >&2; usage; exit 1 ;;
	esac
done

if [ -n "$COMPARE" ]; then
	exec python3 "$ROOT/scripts/baseline-metrics.py" --compare "$COMPARE" "$COMPARE_B"
fi

if [ "$QUICK" = 1 ]; then
	REPS=1
	IDLE=20
	BENCH_REPS=1
	BENCH_SECS=20
fi

if [ -z "$OUTDIR" ]; then
	OUTDIR=$ROOT/out/baseline/$(date +%Y%m%d-%H%M)$TAG
fi
mkdir -p "$OUTDIR"
OUTDIR=$(cd "$OUTDIR" && pwd)
echo "baseline: diretorio $OUTDIR" >&2

BUILDLOG=$OUTDIR/build.log
: > "$BUILDLOG"

# --------------------------------------------------------------------------
# images

qemu_display=$ROOT/qemu/build/bin/qemu-system-xtensa
qemu_uart=$(echo "$ROOT"/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa 2>/dev/null | tr ' ' '\n' | head -1)
test -x "$qemu_display" || { echo "baseline: falta $qemu_display (rode ./qemu/build.sh)" >&2; exit 1; }
test -n "$qemu_uart" && test -x "$qemu_uart" || qemu_uart=$qemu_display

# make/mkflash need the IDF toolchain on PATH
(
	cd "$ROOT"
	# shellcheck disable=SC1091
	. "$ROOT/scripts/env.sh"
) >/dev/null 2>&1 || {
	echo "baseline: scripts/env.sh falhou (esp-idf/.espressif no workspace?)" >&2
	exit 1
}

build_mesa() {
	name=$1
	flags=$2
	echo "baseline: build $name ($flags)" >&2
	(
		cd "$ROOT"
		# shellcheck disable=SC1091
		. "$ROOT/scripts/env.sh" >/dev/null
		cd inferno-os
		"$ROOT/hostbuild/limbo" -I module -o "$ROOT/rootimg/dis/mesa.dis" \
			appl/mesa/mesa.b
		cd os/esp32s3
		make rootfs
		# shellcheck disable=SC2086
		make image INITMOD=/dis/mesa.dis $flags
	) >>"$BUILDLOG" 2>&1
	"$ROOT/scripts/mkflash.sh" \
		"$ROOT/inferno-os/os/esp32s3/kernel.bin" \
		"$OUTDIR/flash-$name.bin" \
		"$ROOT/inferno-os/os/esp32s3/rootfs.img" >>"$BUILDLOG" 2>&1
}

build_bench() {
	echo "baseline: build bench (DISPROF, scale 10)" >&2
	mkdir -p "$ROOT/out/tmp"
	sed 's/^Scale: con 1;/Scale: con 10;/' \
		"$ROOT/inferno-os/appl/bench/bench.b" > "$ROOT/out/tmp/baseline-bench.b"
	(
		cd "$ROOT"
		# shellcheck disable=SC1091
		. "$ROOT/scripts/env.sh" >/dev/null
		"$ROOT/hostbuild/limbo" -I inferno-os/module \
			-o "$ROOT/rootimg/dis/bench.dis" "$ROOT/out/tmp/baseline-bench.b"
		cd inferno-os/os/esp32s3
		make rootfs
		make image INITMOD=/dis/bench.dis DISPROF=1
	) >>"$BUILDLOG" 2>&1
	"$ROOT/scripts/mkflash.sh" \
		"$ROOT/inferno-os/os/esp32s3/kernel.bin" \
		"$OUTDIR/flash-bench.bin" \
		"$ROOT/inferno-os/os/esp32s3/rootfs.img" >>"$BUILDLOG" 2>&1
	# The scale-10 probe above overwrote the tracked rootimg/dis/bench.dis.
	# Restore the tree copy from the source (scale 1) so the run does not
	# leave a modified binary behind and the final rootfs is the normal one.
	"$ROOT/hostbuild/limbo" -I "$ROOT/inferno-os/module" \
		-o "$ROOT/rootimg/dis/bench.dis" \
		"$ROOT/inferno-os/appl/bench/bench.b" >>"$BUILDLOG" 2>&1
}

build_trace() {
	echo "baseline: build trace (TapTrace=1)" >&2
	sed 's/^TapTrace:[[:space:]]*con 0;/TapTrace:\tcon 1;/' \
		"$ROOT/inferno-os/appl/mesa/mesa.b" > "$OUTDIR/mesa-trace.b"
	grep -q '^TapTrace:[[:space:]]*con 1;' "$OUTDIR/mesa-trace.b" || {
		echo "baseline: nao achei TapTrace con 0 em mesa.b" >&2
		exit 1
	}
	(
		cd "$ROOT"
		# shellcheck disable=SC1091
		. "$ROOT/scripts/env.sh" >/dev/null
		"$ROOT/hostbuild/limbo" -I inferno-os/module -o "$ROOT/rootimg/dis/mesa.dis" \
			"$OUTDIR/mesa-trace.b"
		cd inferno-os/os/esp32s3
		make rootfs
		# shellcheck disable=SC2086
		make image INITMOD=/dis/mesa.dis $BASE_FLAGS $EXTRA
	) >>"$BUILDLOG" 2>&1
	"$ROOT/scripts/mkflash.sh" \
		"$ROOT/inferno-os/os/esp32s3/kernel.bin" \
		"$OUTDIR/flash-trace.bin" \
		"$ROOT/inferno-os/os/esp32s3/rootfs.img" >>"$BUILDLOG" 2>&1
}

# --------------------------------------------------------------------------
# runs

# A QEMU run can stall in the host main loop (rare; the emulated second
# core spins, the monitor stops reading but the guest keeps running), and
# then the screendump never happens.  The tests below are not measuring
# the emulator's luck: each one checks its own artifact and is retried.
attempt() {
	file=$1
	shift
	tries=${ATTEMPTS:-2}
	n=0
	while [ "$n" -lt "$tries" ]; do
		n=$((n + 1))
		"$@" && return 0
		if [ "$n" -lt "$tries" ]; then
			echo "baseline: tentativa $n sem $file; repetindo" >&2
			rm -f "$file"
		fi
	done
	return 1
}

run_seq() {
	n=$1
	CFG=$((8 + 9 * 4 + 3 + 60))	# CLICKAT + 9*(move+hold+gap) + POSTCLICK + folga
	CLICKS=$SEQ_TAPS TAPGAP=2.5 CLICKAT=8 POSTCLICK=3 \
	HEADLESS=1 SHOT="$OUTDIR/rep$n/seq.png" LOGF="$OUTDIR/rep$n/seq.log" \
	timeout "$CFG" "$ROOT/scripts/run-qemu-display.sh" \
		"$OUTDIR/flash-mesa.bin" >/dev/null 2>&1 || true
	test -f "$OUTDIR/rep$n/seq.png" &&
		[ "$(grep -c 'mesa: toque' "$OUTDIR/rep$n/seq.log" 2>/dev/null)" -ge 8 ] 2>/dev/null
}

run_idle() {
	n=$1
	SECS=$((IDLE + 10))
	SHOTAT=$SECS HEADLESS=1 SHOT="$OUTDIR/rep$n/idle.png" \
	LOGF="$OUTDIR/rep$n/idle.log" \
	timeout $((IDLE + 80)) "$ROOT/scripts/run-qemu-display.sh" \
		"$OUTDIR/flash-mesa.bin" >/dev/null 2>&1 || true
	test -f "$OUTDIR/rep$n/idle.png" &&
		[ "$(grep -c '^beat:' "$OUTDIR/rep$n/idle.log" 2>/dev/null)" -ge 3 ] 2>/dev/null
}

run_click() {
	CLICK=234,47 HEADLESS=1 SHOT="$OUTDIR/click.png" \
	LOGF="$OUTDIR/click.log" \
	timeout 120 "$ROOT/scripts/run-qemu-display.sh" \
		"$OUTDIR/flash-mesa.bin" >/dev/null 2>&1 || true
	test -f "$OUTDIR/click.png"
}

run_typing() {
	CLICKS=$TYPE_TAPS TAPGAP=2.5 CLICKAT=8 POSTCLICK=3 \
	HEADLESS=1 SHOT="$OUTDIR/typing.png" LOGF="$OUTDIR/typing.log" \
	timeout 120 "$ROOT/scripts/run-qemu-display.sh" \
		"$OUTDIR/flash-trace.bin" >/dev/null 2>&1 || true
	test -f "$OUTDIR/typing.png" &&
		grep -q 'mesa: tecla' "$OUTDIR/typing.log" 2>/dev/null
}

run_bench() {
	n=$1
	PSRAM=8 "$ROOT/scripts/runqemu.sh" "$OUTDIR/flash-bench.bin" \
		"$BENCH_SECS" > "$OUTDIR/bench-$n.log" 2>&1 || true
	# all 12 tests, not a cut-off run: the last line is the sentinel
	grep -q '^bench: fim' "$OUTDIR/bench-$n.log" 2>/dev/null
}

# --------------------------------------------------------------------------

if [ "$BUILD" = 1 ]; then
	build_mesa mesa "$BASE_FLAGS $EXTRA"
fi

test -f "$OUTDIR/flash-mesa.bin" || {
	echo "baseline: $OUTDIR/flash-mesa.bin nao existe (use sem --no-build)" >&2
	exit 1
}

sha256() {
	if command -v shasum >/dev/null 2>&1; then
		shasum -a 256 "$1" | cut -d' ' -f1
	else
		sha256sum "$1" | cut -d' ' -f1
	fi
}

# frame gate first: it is the cheapest answer to "did anything regress?"
FRAME_FAIL=0
attempt "$OUTDIR/click.png" run_click || true
if [ -f "$OUTDIR/click.png" ]; then
	got=$(sha256 "$OUTDIR/click.png")
	if [ "$got" = "$FRAME_SHA" ]; then
		echo "baseline: frame ok ($got)" >&2
	else
		echo "baseline: FRAME REGRESSOU: $got != $FRAME_SHA" >&2
		FRAME_FAIL=1
	fi
else
	echo "baseline: click.png nao saiu (o teste de frame falhou)" >&2
	FRAME_FAIL=1
fi

i=1
while [ "$i" -le "$REPS" ]; do
	mkdir -p "$OUTDIR/rep$i"
	echo "baseline: rep $i/$REPS (seq + idle ${IDLE}s)" >&2
	attempt "$OUTDIR/rep$i/seq.png" run_seq "$i" || true
	attempt "$OUTDIR/rep$i/idle.png" run_idle "$i" || true
	i=$((i + 1))
done

if [ "$BENCH" = 1 ]; then
	if [ "$BUILD" = 1 ] || [ ! -f "$OUTDIR/flash-bench.bin" ]; then
		build_bench
	fi
	i=1
	while [ "$i" -le "$BENCH_REPS" ]; do
		echo "baseline: bench $i/$BENCH_REPS (${BENCH_SECS}s)" >&2
		attempt "$OUTDIR/bench-$i.log" run_bench "$i" || true
		i=$((i + 1))
	done
fi

if [ "$TYPING" = 1 ]; then
	if [ "$BUILD" = 1 ] || [ ! -f "$OUTDIR/flash-trace.bin" ]; then
		build_trace
	fi
	echo "baseline: typing probe (TapTrace)" >&2
	attempt "$OUTDIR/typing.png" run_typing || true
fi

# --------------------------------------------------------------------------
# build-info + restore the delivery image in the tree

if [ "$BUILD" = 1 ]; then
	echo "baseline: restaurando a imagem de uso na arvore" >&2
	build_mesa mesa "$BASE_FLAGS"
fi

{
	echo "git=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo '?')"
	echo "flags=$BASE_FLAGS $EXTRA"
	echo "started=$(date '+%Y-%m-%d %H:%M:%S %Z')"
	echo "host=$(uname -sm)"
	echo "qemu=$("$qemu_display" --version 2>/dev/null | head -1)"
	echo "reps=$REPS idle_s=$IDLE bench_reps=$BENCH_REPS bench_s=$BENCH_SECS"
	echo "kernel_mesa_bytes=$(wc -c < "$ROOT/inferno-os/os/esp32s3/kernel.bin" | tr -d ' ')"
	echo "rootfs_bytes=$(wc -c < "$ROOT/inferno-os/os/esp32s3/rootfs.img" | tr -d ' ')"
	echo "rootfs_files=$(grep -o '[0-9]* arquivos' "$BUILDLOG" | tail -1 | cut -d' ' -f1)"
	echo "frame_expected=$FRAME_SHA"
} > "$OUTDIR/build-info"

python3 "$ROOT/scripts/baseline-metrics.py" "$OUTDIR"

if [ "$FRAME_FAIL" = 1 ]; then
	echo "baseline: ATENCAO o frame documentado mudou -- ver docs/baseline.md" >&2
	exit 1
fi
