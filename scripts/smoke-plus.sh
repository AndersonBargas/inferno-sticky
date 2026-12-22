#!/bin/sh
# Build the Metalio E-Ink4 Plus image and bring up the window system on
# Espressif's emulator, with the board's I2C devices and without them.
#
#   RISCV=/path/bin/riscv32-esp-elf- [ESPEMU=esp-emu] [ESPTOOL=esptool] \
#	[BOOTLOADER=bootloader.bin] ./scripts/smoke-plus.sh
#
# As scripts/smoke-s31.sh.  The emulator runs the panel's scan (LCD, DMA,
# RMT and their interrupts) but has no panel: the picture checked is the one
# in memory.  The logs go to out/smoke/metalio-plus*.log, the screen to
# out/smoke/metalio-plus.png.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
K=$ROOT/inferno-os/os/metalio-plus
SMOKE=$ROOT/out/smoke
OUT=$ROOT/out/metalio-plus
ESPEMU=${ESPEMU:-esp-emu}
BOOTLOADER=${BOOTLOADER:-}
mkdir -p "$SMOKE" "$OUT"
command -v "$ESPEMU" >/dev/null || { echo "smoke: no $ESPEMU" >&2; exit 1; }

"$ROOT/scripts/test-epdimg.sh"

{
	make -C "$K" rootfs &&
	make -C "$K" -j"$(getconf _NPROCESSORS_ONLN)" image &&
	make -C "$K" flash BOOTLOADER="$BOOTLOADER"
} >"$SMOKE/metalio-plus-build.log" 2>&1 || {
	tail -30 "$SMOKE/metalio-plus-build.log" >&2
	exit 1
}

# boot <name> <seconds> [emulator options]; ^P asks for the screen
boot() {
	name=$1
	secs=$2
	shift 2
	cp "$K/flash.bin" "$OUT/$name.bin"
	(sleep $((secs-8)); printf '\020'; sleep 6) |
		"$ESPEMU" --chip esp32s31 --psram-size 16M --timeout "${secs}s" \
		$([ -n "$BOOTLOADER" ] || echo --skip-rom --skip-bootloader) \
		--firmware "$OUT/$name.bin" "$@" 2>&1 |
		tr -d '\r' | grep -v 'write8 unmapped 0x0000' >"$SMOKE/$name.log" || true
}

FAIL=0
expect() {
	# expect <log> <description> <extended regex>
	if grep -Eq "$3" "$SMOKE/$1.log"; then
		echo "smoke: ok   $1: $2"
	else
		echo "smoke: FAIL $1: $2 (/$3/)" >&2
		FAIL=1
	fi
}

boot metalio-plus 40 --cosim-board "$K/emulator.json" &
boot metalio-plus-bare 40 &
wait

L=metalio-plus
expect $L "16 MB of PSRAM pass the test"	'^psram: 16 MB, ok$'
expect $L "I/O expander"		'^board: I/O expander at 0x20$'
expect $L "the panel is updated"	'epd: update 1: .*, 0 underruns$'
expect $L "the toolbar is up"		'toolbar: menu'
if python3 "$ROOT/scripts/fbdump2png.py" "$SMOKE/$L.log" "$SMOKE/$L.png" |
	tee "$OUT/fbdump" | grep -q '342x608.*00:'; then
	echo "smoke: ok   $L: something is drawn on the screen"
else
	echo "smoke: FAIL $L: the screen: $(cat "$OUT/fbdump")" >&2
	FAIL=1
fi

L=metalio-plus-bare
expect $L "says there is no expander"	'^board: no I/O expander'
expect $L "the toolbar is up"		'toolbar: menu'

for L in metalio-plus metalio-plus-bare; do
	if grep -En 'panic|RISC-V exception|link typecheck|Broken|the scan stopped|epd: power|[1-9][0-9]* underruns' "$SMOKE/$L.log" >&2; then
		echo "smoke: FAIL $L: error lines in the log" >&2
		FAIL=1
	fi
done
[ "$FAIL" = 0 ] || { grep -hv '^[0-9]*x' "$SMOKE"/metalio-plus.log "$SMOKE"/metalio-plus-bare.log | tail -n 80 >&2; exit 1; }
echo "smoke: metalio-plus ok"
