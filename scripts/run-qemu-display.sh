#!/bin/sh
# Roda o kernel do Sticky no QEMU com o painel SSD1677 e o touch GT911
# emulados.
#
#   ./scripts/run-qemu-display.sh                     # janela + shell na UART
#   ./scripts/run-qemu-display.sh out/flash.bin 30    # encerra depois de 30 s
#   HEADLESS=1 SHOT=/tmp/mesa.png ./scripts/run-qemu-display.sh
#                                                     # sem janela, salva PNG
#   CLICK=234,47 HEADLESS=1 SHOT=/tmp/ficha.png ./scripts/run-qemu-display.sh
#                                     # tap sintetico na Mesa, depois o dump
#
# Variaveis:
#   QEMU=...     binario com os devices ssd1677/gt911 (default qemu/build/bin/qemu-system-xtensa)
#   PSRAM=0      sobe sem PSRAM (testa o fallback na DRAM)
#   HEADLESS=1   -display none; UART vai para $LOGF e o monitor para o stdio
#   SHOT=arq     com HEADLESS: screendump em SHOTAT s (default 15) e sai
#   SHOTAT=N     segundos ate' o screendump (sem CLICK)
#   CLICK=x,y    com SHOT: tap sintetico em (x,y) da Mesa (400x240; o painel
#                tem 2x) antes do screendump.  Sai pelo monitor como
#                mouse_move/mouse_button, o mesmo caminho do mouse da janela;
#                o device GT911 transforma em report de toque.
#   CLICKAT=N    segundos ate' o tap (default 22: a Mesa ja' desenhou e o
#                GT911 ja' foi probado)
#   CLICKHOLD=S  tempo com o botao apertado (default 0.3 s; a Mesa trata
#                pressao >= 700 ms como long-press, que nao abre ficha)
#   POSTCLICK=N  segundos entre o tap e o screendump (default 15: composicao
#                da Mesa + refresh do painel)
#   LOGF=arq     log da UART no modo headless (default /tmp/qemu-display-uart.log)
#
# Na janela: o kernel desenha no painel 800x480 (4 tons) e o mouse do host e'
# o dedo no GT911 (a janela fica em modo absoluto: o cursor do QEMU aponta
# direto na coordenada, como num touch).  A UART/shell fica no terminal
# (Ctrl-A c abre o monitor, Ctrl-A x sai; no monitor `quit`).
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
CLICKAT=${CLICKAT:-22}
CLICKHOLD=${CLICKHOLD:-0.3}
POSTCLICK=${POSTCLICK:-15}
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
	if [ -n "$CLICK" ]; then
		# Coordenadas da Mesa (400x240) -> pixel do painel (800x480).
		# O ponteiro do device comeca no centro do painel (400,240);
		# mouse_move e' relativo, entao o delta sai daqui.  O hold curto
		# e' o que separa um tap de um long-press na Mesa.
		XL=${CLICK%,*}
		YL=${CLICK#*,}
		DX=$((XL * 2 - 400))
		DY=$((YL * 2 - 240))
		echo "$0: tap sintetico em ($XL,$YL) da Mesa -> painel ($((XL * 2)),$((YL * 2)))" >&2
		{
			sleep "$CLICKAT"
			echo "mouse_move $DX $DY"
			sleep 0.5
			echo "mouse_button 1"
			sleep "$CLICKHOLD"
			echo "mouse_button 0"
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
