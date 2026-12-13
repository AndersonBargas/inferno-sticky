#!/bin/sh
# Run the Sticky kernel in QEMU with the SSD1677 panel and GT911 touch
# emulated.
#
#   ./scripts/run-qemu-display.sh                     # window + shell on UART
#   ./scripts/run-qemu-display.sh out/flash.bin 30    # stop after 30 s
#   HEADLESS=1 SHOT=/tmp/mesa.png ./scripts/run-qemu-display.sh
#                                                     # no window, save PNG
#   CLICK=234,47 HEADLESS=1 SHOT=/tmp/ficha.png ./scripts/run-qemu-display.sh
#                                     # synthetic tap on Mesa, then the dump
#
# Variables:
#   QEMU=...     binary with the ssd1677/gt911 devices (default qemu/build/bin/qemu-system-xtensa)
#   PSRAM=0      boot without PSRAM (tests the DRAM fallback)
#   HEADLESS=1   -display none; UART goes to $LOGF and the monitor to stdio
#   SHOT=file    with HEADLESS: screendump after SHOTAT s (default 15) and quit
#   SHOTAT=N     seconds until the screendump (without CLICK)
#   CLICK=x,y    with SHOT: synthetic tap at Mesa (x,y) (400x240; the panel is
#                2x) before the screendump.  Sent through the monitor as
#                mouse_move/mouse_button, the same path as the window mouse;
#                the GT911 device turns it into a touch report.
#   CLICKS="x,y;x,y;..."  with SHOT: a sequence of taps, TAPGAP seconds apart,
#                followed by one screendump (the stability script uses it for
#                the palm + cards 01..08 run).  CLICK is ignored when set.
#   TAPGAP=S     seconds between the taps of CLICKS (default 3)
#   CLICKAT=N    seconds until the first tap (default 22: Mesa has drawn and
#                the GT911 has been probed)
#   CLICKHOLD=S  time the button is held (default 0.3 s; Mesa treats a press
#                >= 700 ms as a long-press, which does not open a card)
#   POSTCLICK=N  seconds between the last tap and the screendump (default 15:
#                Mesa composition + panel refresh)
#   LOGF=file    UART log in headless mode (default /tmp/qemu-display-uart.log)
#
# In the window: the kernel draws on the 800x480 panel (4 tones) and the host
# mouse is the finger on the GT911 (the window is in absolute mode: the QEMU
# cursor points straight at the coordinate, as on a touch).  The UART/shell
# stays in the terminal (Ctrl-A c opens the monitor, Ctrl-A x quits; `quit` in
# the monitor).
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-}
SECS=${2:-}

QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
test -x "$QEMU" || {
	echo "$0: QEMU com os devices ssd1677/gt911 nao encontrado em $QEMU" >&2
	echo "  construa com: ./qemu/build.sh   (ou aponte QEMU=...)" >&2
	exit 1
}

PSRAM=${PSRAM:-8}
HEADLESS=${HEADLESS:-0}
SHOTAT=${SHOTAT:-15}
CLICK=${CLICK:-}
CLICKS=${CLICKS:-}
TAPGAP=${TAPGAP:-3}
CLICKAT=${CLICKAT:-22}
CLICKHOLD=${CLICKHOLD:-0.3}
POSTCLICK=${POSTCLICK:-15}
LOGF=${LOGF:-/tmp/qemu-display-uart.log}

# The complete flash image (bootloader + partitions + kernel + rootfs).
if [ -z "${IMG:-}" ]; then
	IMG=$ROOT/out/flash-inferno-rootfs.bin
	if [ ! -f "$IMG" ] || [ "$ROOT/inferno-os/os/esp32s3/kernel.bin" -nt "$IMG" ]; then
		echo "$0: montando $IMG" >&2
		"$ROOT/scripts/mkflash.sh" >/dev/null
	fi
fi
test -f "$IMG" || { echo "uso: $0 [imagem.bin] [segundos]" >&2; exit 1; }

set -- -machine esp32s3 -display sdl
[ "$PSRAM" != 0 ] && set -- "$@" -m "${PSRAM}M"
set -- "$@" \
	-drive "file=$IMG,if=mtd,format=raw" \
	-global driver=timer.esp32s3.timg,property=wdt_disable,value=true
[ "$PSRAM" != 0 ] && set -- "$@" -global driver=ssi_psram,property=is_octal,value=true

if [ "$HEADLESS" != 1 ]; then
	# SDL window + UART in the terminal.  exec so QEMU inherits stdin.
	if [ -n "$SECS" ]; then
		( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
	fi
	exec "$QEMU" "$@" -serial mon:stdio
fi

# Headless: UART to a file, monitor on stdio.  Useful for CI and screenshots.
rm -f "$LOGF"
echo "$0: headless, UART em $LOGF" >&2
if [ -n "${SHOT:-}" ]; then
	# BSD mktemp only substitutes a template that ENDS in X's (a .ppm
	# suffix made it create the literal /tmp/qemu-shot-XXXXXX.ppm and the
	# next run failed with "File exists"); create the file, then add the
	# extension QEMU uses to pick the format.
	PPM=$(mktemp /tmp/qemu-shot-XXXXXX).ppm
	trap 'rm -f "$PPM"' EXIT
	if [ -n "$CLICK$CLICKS" ]; then
		# Mesa coordinates (400x240) -> panel pixel (800x480).
		# The device pointer starts at the panel centre (400,240);
		# mouse_move is relative, so the delta comes from here.  The short
		# hold is what separates a tap from a long-press in Mesa.
		if [ -n "$CLICKS" ]; then
			TAPS=$(echo "$CLICKS" | tr ';' '\n')
		else
			TAPS=$CLICK
		fi
		{
			sleep "$CLICKAT"
			cx=400
			cy=240
			oldifs=$IFS
			IFS='
'
			for pt in $TAPS; do
				[ -n "$pt" ] || continue
				x=${pt%,*}
				y=${pt#*,}
				px=$((x * 2))
				py=$((y * 2))
				echo "$0: tap sintetico em ($x,$y) da Mesa -> painel ($px,$py)" >&2
				echo "mouse_move $((px - cx)) $((py - cy))"
				cx=$px
				cy=$py
				sleep 0.5
				echo "mouse_button 1"
				sleep "$CLICKHOLD"
				echo "mouse_button 0"
				sleep "$TAPGAP"
			done
			IFS=$oldifs
			sleep "$POSTCLICK"
			echo "screendump $PPM"
			sleep 2
			echo quit
		} | "$QEMU" "$@" -display none -serial "file:$LOGF" -monitor stdio
	else
		{
			sleep "$SHOTAT"
			echo "screendump $PPM"
			sleep 2
			echo quit
		} | "$QEMU" "$@" -display none -serial "file:$LOGF" -monitor stdio
	fi
	python3 "$ROOT/scripts/ppm2png.py" "$PPM" "$SHOT"
	echo "$0: screenshot em $SHOT" >&2
else
	if [ -n "$SECS" ]; then
		( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
	fi
	"$QEMU" "$@" -display none -serial "file:$LOGF" -monitor stdio
fi
