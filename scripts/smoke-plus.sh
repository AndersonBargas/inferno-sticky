#!/bin/sh
# Build the Metalio E-Ink4 Plus image and bring up the window system on
# Espressif's emulator, with the board's I2C devices and without them.
#
#   RISCV=/path/bin/riscv32-esp-elf- [ESPEMU=esp-emu] [ESPTOOL=esptool] \
#	[BOOTLOADER=bootloader.bin] [ESPEMU_TOOLS=dir] ./scripts/smoke-plus.sh
#
# ESPEMU_TOOLS is tools/ of the emulator's sources: with it the board's chips
# are those of plus-board.py, which also touches the screen and the keys.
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
ESPEMU_TOOLS=${ESPEMU_TOOLS:-}
PORT=${PORT:-5631}
mkdir -p "$SMOKE" "$OUT"
command -v "$ESPEMU" >/dev/null || { echo "smoke: no $ESPEMU" >&2; exit 1; }

"$ROOT/scripts/test-epdimg.sh"

# image [make arguments]
image() {
	make -C "$K" -j"$(getconf _NPROCESSORS_ONLN)" image "$@" &&
	make -C "$K" flash BOOTLOADER="$BOOTLOADER" "$@"
}

# the emulator has no UART2, where the modem is: one more image, with it on
# UART1, first so that the one left is the device's
{
	make -C "$K" rootfs &&
	image MODEMUART=1 &&
	cp "$K/flash.bin" "$OUT/uart1.bin" &&
	image
} >"$SMOKE/metalio-plus-build.log" 2>&1 || {
	tail -30 "$SMOKE/metalio-plus-build.log" >&2
	exit 1
}

# boot <name> <seconds> [emulator options]; ^P asks for the screen.  With
# TYPE, what to type once a window opens, and LAST, a line that says all of it
# happened: the clock of the emulator may run at half the host's, so <seconds>
# is only the most to wait.  With FLASH, another image
boot() {
	name=$1
	secs=$2
	shift 2
	cp "${FLASH:-$K/flash.bin}" "$OUT/$name.bin"
	: >"$SMOKE/$name.log"		# it is read while it grows
	(
		if [ -n "${TYPE:-}" ]; then
			i=0
			until grep -q 'wm: join client id=2' "$SMOKE/$name.log" || [ $i -ge $((secs-20)) ]; do
				sleep 1
				i=$((i+1))
			done
			sleep 3
			printf '%s\n' "$TYPE"
			until grep -Eq "$LAST" "$SMOKE/$name.log" || [ $i -ge $((secs-13)) ]; do
				sleep 1
				i=$((i+1))
			done
			sleep 2
		else
			sleep $((secs-8))
		fi
		printf '\020'
		sleep 6
	) |
		"$ESPEMU" --chip esp32s31 --psram-size 16M --timeout "${secs}s" --exit-on FBEND \
		$([ -n "$BOOTLOADER" ] || echo --skip-rom --skip-bootloader) \
		--firmware "$OUT/$name.bin" "$@" 2>&1 |
		sed -u -e 's/\r//g' -e 's/^dhcp: .*; retrying/&\n/' -e '/write8 unmapped 0x0000/d' >"$SMOKE/$name.log" || true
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

# board <name> <port> [options]: plus-board.py for that boot
board() {
	name=$1
	port=$2
	shift 2
	python3 "$ROOT/scripts/plus-board.py" "$ESPEMU_TOOLS" "$port" "$@" \
		>"$SMOKE/$name-board.log" 2>&1 || true
}

boot metalio-plus 40 --cosim-board "$K/emulator.json" &
boot metalio-plus-bare 40 &
if [ -n "$ESPEMU_TOOLS" ]; then
	# hold home; the start menu, and "shell" in it; and once the shell has
	# the keys: volume, which wakes it, power, next, and power held to
	# turn it off; and it turns itself off
	board metalio-plus-touch "$PORT" --tap 14:30:1184 --tap 18:50:876 \
		--tap 11.5:100:1600:900 \
		--key +8:volup --key +9:power:1000 --tap +11:300:1600 \
		--key +13:power:3500 &
	TYPE="cat /dev/buttons > '#c/cons' &
echo 80 100 > /dev/light
echo 6 16 > /dev/idle
cat /dev/light /dev/battery /dev/idle > '#c/cons'" \
		LAST='without use: turning off$' boot metalio-plus-touch 180 --cosim-tcp "127.0.0.1:$PORT" &
	# the key held since before the boot; then an empty battery
	board metalio-plus-notouch $((PORT+1)) --no-touch --key 0.01:power:6000 \
		--gauge cx2271 --battery 3050:-200 &
	boot metalio-plus-notouch 45 --cosim-tcp "127.0.0.1:$((PORT+1))" &
fi
wait
if [ -n "$ESPEMU_TOOLS" ]; then
	# a modem out of the factory, with the SIM in its second slot
	# (the emulator puts what is typed on UART1 too, where it spoils a frame:
	# type nothing, not even ^P, while packets go by)
	board metalio-plus-modem $((PORT+2)) --modem new --tap 14:30:1184 --tap 18:50:876 &
	TYPE="echo sim internal > /dev/modem
echo on > /dev/modem
sleep 25; ip/ping -n 5 -s 1400 8.8.8.8 > '#c/cons'
cat /net/ndb /dev/modem > '#c/cons'
echo at AT+CPIN? > /dev/modem; cat /dev/modem > '#c/cons'
echo off > /dev/modem; sleep 1; cat /dev/modem > '#c/cons'" \
		FLASH="$OUT/uart1.bin" LAST='^state off$' \
		boot metalio-plus-modem 180 --cosim-tcp "127.0.0.1:$((PORT+2))" &
	wait
fi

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

LOGS="metalio-plus metalio-plus-bare"
if [ -n "$ESPEMU_TOOLS" ]; then
	LOGS="$LOGS metalio-plus-touch metalio-plus-notouch metalio-plus-modem"
	L=metalio-plus-touch
	expect $L "touch controller"	'^touch: FT6336U$'
	expect $L "a tap reaches wm"	'wm: touch down x=15 y=592'
	expect $L "a tap on the menu"	'wm: touch down x=25 y=438'
	expect $L "a program opens"	'wm: join client id=2'
	expect $L-board "holding home lights the panel"	'^light: cool 3\.9% warm 3\.9%$'
	expect $L "/dev/light"		'^80 100$'
	expect $L-board "warm light only"	'^light: cool 0\.0% warm 7\.9%$'
	expect $L "/dev/idle"		'^6 16 awake [0-9]+MHz$'
	expect $L "unused, it dozes"	'^idle: dozing at 40 MHz$'
	expect $L "a key wakes it"	'^idle: awake at [0-9]+ MHz$'
	expect $L "unused, it turns off"	'^idle: 1[67] s without use: turning off$'
	expect $L "volume key"		'volup up$'
	expect $L "power key, held"	'power long$'
	expect $L "key under the panel"	'next up$'
	expect $L "/dev/battery"	'^voltage=3900mV percent=78% current=-150mA status=discharging$'
	expect $L "power key turns it off"	'^power: turning off$'
	expect $L "the panel goes white"	'^epd: white$'
	[ "$(grep -c '^epd: white$' "$SMOKE/$L.log")" -le \
		"$(grep -c '^power: turning off$' "$SMOKE/$L.log")" ] || {
		echo "smoke: FAIL $L: the panel went white too often" >&2
		FAIL=1
	}
	expect $L-board "with the pulses of the maker's"	'^board: off$'
	expect $L "goes on if it was not"	'^power: still on$'
	expect $L-board "supplies and resets in order"	'^board: ok$'
	python3 "$ROOT/scripts/fbdump2png.py" "$SMOKE/$L.log" "$SMOKE/$L.png" || true
	L=metalio-plus-notouch
	expect $L "says there is no touch"	'^touch: no answer: it stays off$'
	expect $L "the toolbar is up"	'toolbar: menu'
	expect $L "the other gauge"	'^battery: CX2271$'
	if grep -E '^battery: .*turning off$|^power: turning off$' "$SMOKE/$L.log" |
		head -n 1 | grep -q '^battery'; then
		echo "smoke: ok   $L: the press that turned it on does not turn it off"
	else
		echo "smoke: FAIL $L: the press that turned it on turned it off" >&2
		FAIL=1
	fi
	expect $L "an empty battery turns it off"	'^battery: 30[45][0-9] mV: turning off$'
	expect $L "says there is no modem"	'^modem: no answer$'
	expect $L-board "with its pulses"	'^board: off$'
	expect $L-board "supplies in order"	'^board: ok$'
	L=metalio-plus-modem
	expect $L "the modem is found"	'^modem: found at [23]000000 baud$'
	expect $L-board "its radio is off until asked for"	'^modem: radio off$'
	expect $L "it connects"		'^modem: connected$'
	expect $L "/dev/modem"		'^state connected$'
	expect $L "operator"		'^operator Simulated Net$'
	expect $L "the other SIM"	'^sim internal 8900'
	expect $L "an address by DHCP"	'^ip=192\.168\.10\.2 '
	expect $L "packets of 1400 bytes"	'^4: rtt '
	expect $L "a command by hand"	'^reply \+CPIN: READY$'
	expect $L "it turns off"	'^state off$'
	expect $L-board "it may sleep"	'^modem: 5 pings, slept [1-9]'
	expect $L-board "the lines and the frames"	'^board: ok$'
fi

for L in $LOGS; do
	if grep -En 'panic|RISC-V exception|link typecheck|Broken|the scan stopped|epd: power|[1-9][0-9]* underruns' "$SMOKE/$L.log" >&2; then
		echo "smoke: FAIL $L: error lines in the log" >&2
		FAIL=1
	fi
done
[ "$FAIL" = 0 ] || { grep -hv '^[0-9]*x' "$SMOKE"/metalio-plus*.log | tail -n 80 >&2; exit 1; }
echo "smoke: metalio-plus ok"
