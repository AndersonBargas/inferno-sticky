#!/bin/sh
# Roda uma imagem de flash no QEMU da Espressif (machine esp32s3).
#
#   ./scripts/runqemu.sh /tmp/flash.bin        # fica rodando (Ctrl-A x para sair)
#   ./scripts/runqemu.sh /tmp/flash.bin 10     # encerra depois de 10s
#
# O stdin e' repassado para o UART do guest, entao da' para testar o shell:
#   (sleep 8; echo 'echo ok') | ./scripts/runqemu.sh /tmp/flash.bin 20
#
# PSRAM: por padrao o QEMU sobe com 8 MB de PSRAM octal (-m 8M; o tamanho
# do -m e' o da PSRAM nesta machine -- ver esp32s3_machine_init_psram no
# QEMU) e com o WDT do TIMG desligado, senao um hang do guest reinicia a
# maquina.  PSRAM=0 desliga a PSRAM, para testar o fallback na DRAM:
#   PSRAM=0 ./scripts/runqemu.sh /tmp/flash.bin 20
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=$1
SECS=$2
Q=$(echo "$ROOT"/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa)

PSRAM=${PSRAM:-8}

test -f "$IMG" || { echo "uso: $0 <imagem.bin> [segundos]" >&2; exit 1; }

if [ -n "$SECS" ]; then
	# depois do exec, $$ e' o PID do qemu
	( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
fi

# exec (e nao "&") para o qemu herdar o stdin: com "cmd &" num script o
# stdin vira /dev/null e o shell do guest nunca recebe teclas.
if [ "$PSRAM" != 0 ]; then
	exec "$Q" -nographic -machine esp32s3 -m "${PSRAM}M" \
		-drive "file=$IMG,if=mtd,format=raw" \
		-global driver=ssi_psram,property=is_octal,value=true \
		-global driver=timer.esp32s3.timg,property=wdt_disable,value=true
fi
exec "$Q" -nographic -machine esp32s3 \
	-drive "file=$IMG,if=mtd,format=raw" \
	-global driver=timer.esp32s3.timg,property=wdt_disable,value=true
