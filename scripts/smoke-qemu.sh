#!/bin/sh
# Boot a flash image in QEMU, drive it a little and check the UART log.
# Used by CI (.github/workflows/ci.yml); runs the same way locally.
#
#   ./scripts/smoke-qemu.sh esp32s3-devkitc   [out/esp32s3-devkitc/flash.bin]
#   ./scripts/smoke-qemu.sh reterminal-sticky [out/reterminal-sticky/flash.bin]
#
# esp32s3-devkitc: the shell is the init and reads the UART; Espressif's
#   stock QEMU is enough (the one in the espressif/idf image, or QEMU=...).
#   Types two commands and expects their output.
# reterminal-sticky: the glass console (vt) needs the SSD1677/GT911 models,
#   so QEMU must be the patched build (qemu/build.sh; QEMU=... to point at
#   it).  Types `wm' on the UART and expects the window manager to start
#   the toolbar and the About window; saves a screendump next to the log.
#
# Fails on a kernel panic, a Dis exception, a link typecheck, or when the
# expected lines do not show up.  The log goes to out/smoke/<board>.log.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOARD=${1:?uso: $0 <placa> [flash.bin]}
IMG=${2:-$ROOT/out/$BOARD/flash.bin}
SMOKE=$ROOT/out/smoke
LOG=$SMOKE/$BOARD.log
mkdir -p "$SMOKE"
rm -f "$LOG"
test -f "$IMG" || { echo "smoke: no image $IMG (scripts/build-all.sh)" >&2; exit 1; }

expect() {
	# expect <description> <extended regex>
	if grep -Eq "$2" "$LOG"; then
		echo "smoke: ok   $1"
	else
		echo "smoke: FAIL $1 (/$2/ not in $LOG)" >&2
		FAIL=1
	fi
}

FAIL=0
case "$BOARD" in
esp32s3-devkitc)
	# runqemu.sh: stdin -> UART, stdout <- UART; stops after 45 s
	(
		sleep 25
		printf 'echo smoke-ok\n'
		sleep 3
		printf 'ls /dis/lib | wc -l\n'
		sleep 3
		sleep 10
	) | "$ROOT/scripts/runqemu.sh" "$IMG" 45 2>&1 | tr -d '\r' >"$LOG" || true
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/sh.dis"'
	expect "shell runs echo"             '^smoke-ok$'
	expect "ls through a pipe"           '^ +[0-9]+$'
	;;
reterminal-sticky)
	QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
	export QEMU
	test -x "$QEMU" || { echo "smoke: $QEMU missing (./qemu/build.sh)" >&2; exit 1; }
	python3 "$ROOT/scripts/vt-session.py" --img "$IMG" \
		--at 18 --send 'wm' --shotat 55 --shot "$SMOKE/$BOARD.png" \
		--log "$LOG" --monlog "$SMOKE/$BOARD-monitor.log" >/dev/null 2>&1 || true
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/vt.dis"'
	expect "panel refreshed"             '^epd: r#1 '
	expect "wm starts the toolbar"       'command: calling /dis/wm/toolbar.dis'
	expect "toolbar starts About"        'wm: join client id=2'
	test -s "$SMOKE/$BOARD.png" && echo "smoke: ok   screendump $SMOKE/$BOARD.png" || {
		echo "smoke: FAIL no screendump" >&2
		FAIL=1
	}
	;;
*)
	echo "smoke: no test for board $BOARD" >&2
	exit 1
	;;
esac

# what must never show up
BAD='panic|link typecheck|[Bb]roken:|exception|[Ff]atal'
if grep -Eq "$BAD" "$LOG"; then
	echo "smoke: FAIL error lines in the log:" >&2
	grep -En "$BAD" "$LOG" | head -20 >&2
	FAIL=1
fi

if [ "$FAIL" != 0 ]; then
	echo "---- last 40 lines of $LOG" >&2
	tail -40 "$LOG" >&2
	exit 1
fi
echo "smoke: $BOARD ok"
