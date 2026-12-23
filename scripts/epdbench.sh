#!/bin/sh
# A fixed drawing workload for the e-ink panel, to compare two kernels
# (inferno-os/appl/bench/epdbench.b, docs/epd-measure.md).
#
#   ./scripts/epdbench.sh qemu         build the image and run it in QEMU
#   ./scripts/epdbench.sh image        only build it, to flash at 0x0
#
# Before and after a change, with the same settings:
#
#   LABEL=before ./scripts/epdbench.sh image     # flash, save the UART log
#   LABEL=after  ./scripts/epdbench.sh image     # the same with the change
#   python3 scripts/epdstats.py --compare before.log after.log
#
# The image is the whole 16 MB flash: writing it at 0x0 erases /data.
#
# Environment (all of it goes to the log, in the `epdbench: conf' line):
#   LABEL=x              names the output, out/epdbench/<label>.{bin,log}
#   SCALE=2              1 = 800x480, 2 = 400x240
#   POWER=balanced       saver (80 MHz), balanced (160), performance (240)
#   ROUNDS=3             times the scenes run, 80 s each; P99 is only
#                        another name for the maximum under 100 refreshes
#   FLAGS="..."          the kernel's build flags; the default is those of
#                        the release without the radios
#   SECS=n               how long QEMU runs (default: what ROUNDS needs)
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
MODE=${1:-}
LABEL=${LABEL:-epdbench}
SCALE=${SCALE:-2}
POWER=${POWER:-balanced}
ROUNDS=${ROUNDS:-3}
FLAGS=${FLAGS:-EPDPARTIAL=1 LATEINIT=1 BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1}
SECS=${SECS:-$((60 + ROUNDS * 90))}

die() { echo "epdbench: $*" >&2; exit 1; }

case "$MODE" in qemu|image) ;; *) die "usage: $0 qemu|image" ;; esac
case "$SCALE" in 1|2) ;; *) die "SCALE is 1 or 2" ;; esac
case "$POWER" in saver|balanced|performance) ;; *) die "no profile $POWER" ;; esac
case "$ROUNDS" in ''|*[!0-9]*|0) die "ROUNDS is a number" ;; esac
case "$LABEL" in ''|*[!A-Za-z0-9._-]*) die "LABEL: letters, digits, . _ -" ;; esac
case "$FLAGS" in *[!A-Za-z0-9=_./\ -]*) die "FLAGS: only NAME=value" ;; esac

LIMBO=${LIMBO:-$ROOT/out/host/limbo}
test -x "$LIMBO" || die "no limbo at $LIMBO (STEPS=limbo scripts/build-all.sh)"
if [ "$MODE" = qemu ]; then
	QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
	test -x "$QEMU" || die "no $QEMU (qemu/build.sh)"
	export QEMU
fi

OUT=$ROOT/out/epdbench
K=$ROOT/inferno-os/os/reterminal-sticky
DIS=$ROOT/rootimg/dis/epdbench.dis
mkdir -p "$OUT"

REV=$(git -C "$ROOT" describe --always --dirty --abbrev=12 2>/dev/null || echo unknown)
sed -e "s/^Scale: con .*/Scale: con $SCALE;/" \
	-e "s/^Rounds: con .*/Rounds: con $ROUNDS;/" \
	-e "s/^Profile: con .*/Profile: con \"$POWER\";/" \
	-e "s|^Conf: con .*|Conf: con \"label=$LABEL rev=$REV flags=$FLAGS\";|" \
	"$ROOT/inferno-os/appl/bench/epdbench.b" > "$OUT/epdbench.b"

# the root FS tables are versioned: put them back without the workload
restore() {
	rm -f "$DIS"
	make -C "$K" rootfs >/dev/null
}
trap restore EXIT
trap 'exit 1' INT TERM
"$LIMBO" -I "$ROOT/inferno-os/module" -o "$DIS" "$OUT/epdbench.b"
make -C "$K" rootfs >/dev/null
# shellcheck disable=SC2086
make -C "$K" image INITMOD=/dis/epdbench.dis INITBINDI=1 $FLAGS > "$OUT/$LABEL-build.log" 2>&1 || {
	tail -30 "$OUT/$LABEL-build.log" >&2
	die "the kernel did not build"
}
BOOT=$ROOT/out/bootloader/bootloader/bootloader.bin
if [ -z "${BOOTLOADER:-}" ] && [ -f "$BOOT" ]; then
	export BOOTLOADER="$BOOT"
fi
"$ROOT/scripts/mkflash.sh" "" "$OUT/$LABEL.bin" >/dev/null
echo "epdbench: $OUT/$LABEL.bin (scale $SCALE, $POWER, $ROUNDS rounds, $FLAGS)"
[ "$MODE" = qemu ] || exit 0

python3 "$ROOT/scripts/qemu-session.py" --img "$OUT/$LABEL.bin" --at 0 \
	--until 'epdbench: (end|failed)' --secs "$SECS" \
	--log "$OUT/$LABEL.log" --monlog "$OUT/$LABEL-monitor.log" >/dev/null
echo "epdbench: log at $OUT/$LABEL.log"
python3 "$ROOT/scripts/epdstats.py" --strict "$OUT/$LABEL.log"
grep -q 'epdbench: end' "$OUT/$LABEL.log" || die "the workload did not finish in $SECS s"
