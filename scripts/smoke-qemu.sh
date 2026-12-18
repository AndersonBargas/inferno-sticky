#!/bin/sh
# Boot a flash image in QEMU, drive it a little and check the UART log.
# Used by CI (.github/workflows/ci.yml); runs the same way locally.
#
#   ./scripts/smoke-qemu.sh esp32s3-devkitc   [out/esp32s3-devkitc/flash.bin]
#   ./scripts/smoke-qemu.sh reterminal-sticky [out/reterminal-sticky/flash.bin]
#
# Both need the patched QEMU (qemu/build.sh, or QEMU=...): the OTA layout
# relies on qemu/patches/0003 and 0004, and the Sticky's glass console on
# the SSD1677/GT911 models.
#
# esp32s3-devkitc: the shell is the init and reads the UART.  Types two
#   commands and expects their output.
# reterminal-sticky: types the setting commands (power, charge, sound), then
#   `wm' on a line of its own (the vt only hands the screen over on a line
#   that is just `wm'), and expects the window manager to start the
#   toolbar, then taps the start menu and its "about" item and expects the
#   About window; saves a screendump next to the log.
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

QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
export QEMU
test -x "$QEMU" || { echo "smoke: $QEMU missing (./qemu/build.sh)" >&2; exit 1; }

# the kernel's UART lines start with a time stamp, "[    1.234567] "
STAMP='\[ *[0-9]+\.[0-9]{6}\] '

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
		# OTRUNC: a shorter file over a longer one must not keep the tail
		printf 'echo trunc-long-old-tail > /tmp/t; echo trunc-new > /tmp/t; cat /tmp/t\n'
		sleep 3
		# files over the old 64 KB cap on /tmp, and writes over one log
		# record (3 KB) on /data
		printf 'cat /dis/sh.dis /dis/sh.dis > /tmp/big; ls -l /tmp/big\n'
		sleep 3
		printf 'cat /dis/sh.dis > /data/big; ls -l /data/big; rm /data/big\n'
		sleep 4
		sleep 7
	) | "$ROOT/scripts/runqemu.sh" "$IMG" 55 2>&1 | tr -d '\r' >"$LOG" || true
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/sh.dis"'
	expect "shell runs echo"             '^smoke-ok$'
	expect "ls through a pipe"           '^ +[0-9]+$'
	expect "OTRUNC shortens a file"      '^trunc-new$'
	SH=$(wc -c < "$ROOT/rootimg/dis/sh.dis" | tr -d ' ')
	expect "/tmp holds a file over 64 KB" " $((2*SH)) .*/tmp/big"
	expect "/data takes a write over 3 KB" " $SH .*/data/big"
	if grep -v 'echo trunc' "$LOG" | grep -q 'old-tail'; then
		echo "smoke: FAIL OTRUNC kept the old tail" >&2
		FAIL=1
	fi
	;;
reterminal-sticky)
	python3 "$ROOT/scripts/vt-session.py" --img "$IMG" \
		--at 18 --send 'power -t balanced; charge -t off; charge -t on; sound -t on; sound -t off' \
		--sendat 32 'wm' --clicks '54:15,224;58:25,184' \
		--shotat 74 --shot "$SMOKE/$BOARD.png" \
		--log "$LOG" --monlog "$SMOKE/$BOARD-monitor.log" >/dev/null 2>&1 || true
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/vt.dis"'
	expect "panel refreshed"             "^($STAMP)?epd: r#1 "
	# the setting commands (appl/sticky/cmd): the kernel logs each write
	expect "power writes /dev/power"     'power: profile=balanced '
	expect "charge off"                  "^($STAMP)?charge: off"
	expect "charge on"                   "^($STAMP)?charge: on"
	expect "sound on"                    'buttons: som ligado'
	expect "sound off"                   'buttons: som desligado.?$'
	expect "wm starts the toolbar"       'command: calling /dis/wm/toolbar.dis'
	expect "menu has about and Exit"     'toolbar: menu last index=5'
	expect "menu opens About"            'wm: join client id=2'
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
