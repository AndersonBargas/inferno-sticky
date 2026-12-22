#!/bin/sh
# Build the ESP32-S31 image and drive its shell on Espressif's emulator
# (https://github.com/espressif/esp-emulator), with and without PSRAM.
#
#   RISCV=/path/bin/riscv32-esp-elf- [ESPEMU=esp-emu] [ESPTOOL=esptool] \
#	[BOOTLOADER=bootloader.bin] ./scripts/smoke-s31.sh
#
# With BOOTLOADER (ESP-IDF 6.1 or later, for this chip) it boots through the
# mask ROM and the bootloader; without it, straight into the kernel.  Needs
# the interpreter headers (STEPS="limbo headers" scripts/build-all.sh).
# The logs go to out/smoke/esp32s31*.log.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
K=$ROOT/inferno-os/os/esp32s31
SMOKE=$ROOT/out/smoke
OUT=$ROOT/out/esp32s31
ESPEMU=${ESPEMU:-esp-emu}
BOOTLOADER=${BOOTLOADER:-}
mkdir -p "$SMOKE" "$OUT"
command -v "$ESPEMU" >/dev/null || { echo "smoke: no $ESPEMU" >&2; exit 1; }

{
	make -C "$K" rootfs &&
	make -C "$K" -j"$(getconf _NPROCESSORS_ONLN)" image &&
	make -C "$K" flash BOOTLOADER="$BOOTLOADER"
} >"$SMOKE/esp32s31-build.log" 2>&1 || {
	tail -30 "$SMOKE/esp32s31-build.log" >&2
	exit 1
}

# boot <name> <seconds> <PSRAM>: stdin lines go to the shell; `@n' waits n s
boot() {
	# one copy each: the emulator may write to its flash
	cp "$K/flash.bin" "$OUT/$1.bin"
	(
		sleep 8
		while read -r l; do
			case $l in
			@*)	sleep "${l#@}";;
			*)	printf '%s\n' "$l"; sleep 2;;
			esac
		done
	) | "$ESPEMU" --chip esp32s31 --net user --psram-size "$3" --timeout "$2s" \
		$([ -n "$BOOTLOADER" ] || echo --skip-rom --skip-bootloader) \
		--firmware "$OUT/$1.bin" 2>&1 |
		tr -d '\r' | grep -v 'write8 unmapped 0x0000' >"$SMOKE/$1.log" || true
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

boot esp32s31 56 16M <<'EOF' &
echo smoke-ok
ls /dis/lib | wc -l
ps
sleeptest
@2
jitcheck
@6
cat /dis/sh.dis | gzip | gunzip | sha1sum
@5
{ echo bind loopback /dev/null; echo add 127.0.0.1 255.0.0.0 } > /net/ipifc/clone
load std
styxlisten -A tcp!*!6667 export /
mount -A tcp!127.0.0.1!6667 /n/remote
sum /n/remote/dis/sh.dis
@1
EOF
boot esp32s31-nopsram 26 0 <<'EOF' &
echo smoke-ok
ps
date
echo end-ok
EOF
wait

L=esp32s31
expect $L "16 MB of PSRAM pass the test"	'^psram: 16 MB, ok$'
expect $L "root FS from the flash"	'^rootfs: partition .* ok$'
expect $L "sysinit applies the settings" 'sysinit: /data/config applied'
expect $L "shell runs echo"		'^smoke-ok$'
expect $L "ls through a pipe"		'^ +[0-9]+$'
expect $L "ps"				' Ps\[\$Sys\]$'
expect $L "the clock keeps time"	'10x sleep\(100\) -> 1[0-9]{3} ms'
expect $L "Dis operations"		'^ok   quanta: '
# not at the start of the line if the echo of the next command got there first
expect $L "gzip pipeline"		"$(sha1sum <"$ROOT/rootimg/dis/sh.dis" | cut -d' ' -f1)"
expect $L "9P over TCP on the loopback"	'^[0-9a-f]+ +[0-9]+ /n/remote/dis/sh\.dis$'

L=esp32s31-nopsram
expect $L "says there is no PSRAM"	'^psram: 0 MB, no chip answers$'
expect $L "the shell is the init"	'Initial Dis: "/dis/sh.dis"'
expect $L "ps"				' Ps\[\$Sys\]$'
expect $L "alive at the end"		'^end-ok$'

for L in esp32s31 esp32s31-nopsram; do
	if grep -En 'panic|RISC-V exception|link typecheck|Broken' "$SMOKE/$L.log" >&2; then
		echo "smoke: FAIL $L: error lines in the log" >&2
		FAIL=1
	fi
done
[ "$FAIL" = 0 ] || { tail -n 40 "$SMOKE"/esp32s31.log "$SMOKE"/esp32s31-nopsram.log >&2; exit 1; }
echo "smoke: esp32s31 ok"
