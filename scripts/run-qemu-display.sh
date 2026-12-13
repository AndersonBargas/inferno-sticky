#!/bin/sh
# Roda o kernel do Sticky no QEMU com o painel SSD1677 emulado.
#
#   ./scripts/run-qemu-display.sh                     # janela + shell na UART
#   ./scripts/run-qemu-display.sh out/flash.bin 30    # encerra depois de 30 s
#   HEADLESS=1 SHOT=/tmp/mesa.png ./scripts/run-qemu-display.sh
#                                                     # sem janela, salva PNG
#
# Variaveis:
#   QEMU=...     binario com o device ssd1677 (default qemu/build/bin/qemu-system-xtensa)
#   PSRAM=0      sobe sem PSRAM (testa o fallback na DRAM)
#   HEADLESS=1   -display none; UART vai para $LOGF e o monitor para o stdio
#   SHOT=arq     com HEADLESS: screendump em SHOTAT s (default 15) e sai
#   SHOTAT=N     segundos ate' o screendump
#   LOGF=arq     log da UART no modo headless (default /tmp/qemu-display-uart.log)
#
# Na janela: o kernel desenha no painel 800x480 (4 tons).  A UART/shell fica
# no terminal (Ctrl-A c abre o monitor, Ctrl-A x sai; no monitor `quit`).
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-}
SECS=${2:-}

QEMU=${QEMU:-$ROOT/qemu/build/bin/qemu-system-xtensa}
test -x "$QEMU" || {
	echo "$0: QEMU com o device ssd1677 nao encontrado em $QEMU" >&2
	echo "  construa com: ./qemu/build.sh   (ou aponte QEMU=...)" >&2
	exit 1
}

PSRAM=${PSRAM:-8}
HEADLESS=${HEADLESS:-0}
SHOTAT=${SHOTAT:-15}
LOGF=${LOGF:-/tmp/qemu-display-uart.log}

# A imagem de flash completa (bootloader + particoes + kernel + rootfs).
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
	# Janela SDL + UART no terminal.  exec para o qemu herdar o stdin.
	if [ -n "$SECS" ]; then
		( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
	fi
	exec "$QEMU" "$@" -serial mon:stdio
fi

# Headless: UART em arquivo, monitor no stdio.  Serve para CI e screenshots.
rm -f "$LOGF"
echo "$0: headless, UART em $LOGF" >&2
if [ -n "${SHOT:-}" ]; then
	PPM=$(mktemp /tmp/qemu-shot-XXXXXX.ppm)
	trap 'rm -f "$PPM"' EXIT
	{
		sleep "$SHOTAT"
		echo "screendump $PPM"
		sleep 2
		echo quit
	} | "$QEMU" "$@" -display none -serial "file:$LOGF" -monitor stdio
	python3 "$ROOT/scripts/ppm2png.py" "$PPM" "$SHOT"
	echo "$0: screenshot em $SHOT" >&2
else
	if [ -n "$SECS" ]; then
		( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
	fi
	"$QEMU" "$@" -display none -serial "file:$LOGF" -monitor stdio
fi
