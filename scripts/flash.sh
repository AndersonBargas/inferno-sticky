#!/bin/sh
# Grava a imagem completa (bootloader + tabela + app + root FS) no Sticky.
#
#   ./scripts/flash.sh [imagem.bin] [/dev/cu.usbmodem5CBC4437941]
#
# A imagem e' montada por ./scripts/mkflash.sh a partir de
# inferno-os/os/esp32s3/{kernel.bin,rootfs.img} e de partitions.csv.
# Antes de gravar, mkflash roda o ckimage.py (app contra o ELF, app dentro
# da particao de 4 MB, imagem do root FS com a soma conferida).
#
# --flash_size 16MB: o esptool reescreve o campo de tamanho do bootloader
# (offset 0x0) e a particao `rootfs' termina em 0x1000000.  O chip tem
# 32 MB, mas o cache do S3 endereca a flash com 24 bits com o bootloader
# atual; os 16 MB de cima nao sao usados -- ver docs/port-plan.md §67.
#
# Para um estado limpo (apaga o FS antigo, a NVS, tudo):
#   $(PY) -m esptool --chip esp32s3 --port <porta> erase_flash
# e depois este script.  Nao e' necessario no primeiro flash do layout
# novo (a imagem antiga tinha 4 MB; a particao rootfs comeca em 0x410000).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-$ROOT/out/flash-inferno-rootfs.bin}
PORT=${2:-/dev/cu.usbmodem5CBC4437941}
PY=$(echo "$ROOT"/.espressif/python_env/*/bin/python)

test -f "$IMG" || { echo "uso: $0 [imagem.bin] [porta]" >&2; exit 1; }

echo "gravando $IMG ($(wc -c <"$IMG" | tr -d ' ') bytes) em $PORT (0x0, 16MB, 921600)"
exec "$PY" -m esptool --chip esp32s3 --port "$PORT" --baud 921600 \
	--before default_reset --after hard_reset \
	write_flash --flash_mode dio --flash_size 16MB 0x0 "$IMG"
