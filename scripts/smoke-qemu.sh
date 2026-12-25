#!/bin/sh
# Boot a flash image in QEMU, drive it a little and check the UART log.
# Used by CI (.github/workflows/ci.yml); runs the same way locally.
#
#   ./scripts/smoke-qemu.sh esp32s3-devkitc   [out/esp32s3-devkitc/flash.bin]
#   ./scripts/smoke-qemu.sh reterminal-sticky [out/reterminal-sticky/flash.bin]
#
# Both need the patched QEMU (qemu/build.sh, or QEMU=...): the OTA layout
# relies on qemu/patches/0003 and 0004, and the Sticky's screen and touch
# on the SSD1677/GT911 models.
#
# esp32s3-devkitc: the shell is the init and reads the UART.  Types two
#   commands and expects their output.
# reterminal-sticky: the window system is the init.  Taps the start menu
#   and its "shell" item, types the setting commands (power, charge,
#   sound) on the UART into that shell, opens and hides the on-screen
#   keyboard, opens it again and closes the shell (the keyboard goes
#   too), then opens the About from the menu; saves a screendump next
#   to the log.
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
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/sysinit.dis"'
	expect "sysinit applies the settings" 'sysinit: /data/config applied'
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
	# 400x240 logical taps: start menu (15,224), its "shell" (30,70) and
	# "about" (30,195) items (eight 25 px rows that end at the bar; apps,
	# kill and shell are the first three, about is the last),
	# the keyboard button (318,224) and the
	# keyboard's hide key (370,226), the keyboard again and the shell's X
	# (385,12), which takes the keyboard with it (nothing else takes
	# text), then the menu's about; the tray (370,226) opens Virgil,
	# its Bluetooth tile (100,45), Back (40,35) and the Time zone tile
	# (100,180)
	python3 "$ROOT/scripts/qemu-session.py" --img "$IMG" \
		--clicks '28:15,224;31:30,70;48:318,224;56:370,226;60:318,224;66:385,12;72:15,224;75:30,195;79:370,226;84:100,45;87:40,35;90:100,180' \
		--sendat 40 'power -t balanced; charge -t off; charge -t on; sound -t on; sound -t off' \
		--shotat 96 --shot "$SMOKE/$BOARD.png" \
		--log "$LOG" --monlog "$SMOKE/$BOARD-monitor.log" >/dev/null 2>&1 || true
	expect "boot reaches the Dis VM"     'Initial Dis: "/dis/sysinit.dis"'
	expect "sysinit applies the settings" 'sysinit: /data/config applied'
	expect "theme applied"               '^wmstart: theme paradiso'
	expect "panel refreshed"             "^($STAMP)?epd: r#1 "
	if python3 "$ROOT/scripts/epdstats.py" "$LOG" > "$SMOKE/$BOARD-epd.txt"; then
		echo "smoke: ok   refreshes measured ($SMOKE/$BOARD-epd.txt)"
	else
		echo "smoke: FAIL scripts/epdstats.py finds no refresh in $LOG" >&2
		FAIL=1
	fi
	expect "wm starts the toolbar"       'command: calling /dis/wm/toolbar.dis'
	expect "menu has eight items"        'toolbar: menu last index=7'
	expect "menu opens a shell"          'wm: join client id=2'
	# the setting commands (appl/sticky/cmd), typed on the UART into the
	# shell window: the kernel logs each write
	expect "power writes /dev/power"     'power: profile=balanced '
	expect "charge off"                  "^($STAMP)?charge: off"
	expect "charge on"                   "^($STAMP)?charge: on"
	expect "sound on"                    'buttons: sound on'
	expect "sound off"                   'buttons: sound off.?$'
	expect "keyboard docks"              '^wm: dock 112'
	expect "keyboard hides"              '^wm: dock 0'
	# hidden by its key once, and once by the end of the shell
	if [ "$(grep -c '^wm: dock 0' "$LOG")" -eq 2 ]; then
		echo "smoke: ok   keyboard goes with the last window that takes text"
	else
		echo "smoke: FAIL keyboard goes with the last window that takes text (not two 'dock 0')" >&2
		FAIL=1
	fi
	# the wm reuses client ids, so count: toolbar, Log, shell, keyboard
	# twice, About, Virgil
	if [ "$(grep -c '^wm: join client' "$LOG")" -ge 7 ]; then
		echo "smoke: ok   menu opens About"
	else
		echo "smoke: FAIL menu opens About (fewer than 7 clients joined)" >&2
		FAIL=1
	fi
	expect "tray opens Virgil"           '^virgil: 400x208 u=1'
	expect "Virgil opens Bluetooth"      '^virgil: go bt -> bt'
	expect "Virgil opens a page"         '^virgil: go zone -> zone'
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
BAD='panic|deadlock:|link typecheck|[Bb]roken:|exception|[Ff]atal'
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
