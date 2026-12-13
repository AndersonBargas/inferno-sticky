#!/bin/sh
# Monta a imagem de flash completa:
#
#   bootloader (0x0) + tabela de particoes (0x8000) + app (0x10000) +
#   imagem do root FS (offset da particao `rootfs', 0x410000)
#
#   ./scripts/mkflash.sh [app.bin] [saida.bin] [rootfs.img]
#
# Defaults: inferno-os/os/esp32s3/{kernel.bin,rootfs.img} ->
#           out/flash-inferno-rootfs.bin (16 MB)
#
# A tabela vem de partitions.csv (hostbuild/genparts.py): o kernel NAO tem
# os offsets compilados, ele le' a tabela da flash no boot e acha a
# particao pelo rotulo `rootfs' (ver os/esp32s3/flash.c/rootsel.c).
#
# O bootloader e' o do build da IDF do workspace; se ele nao existir (a
# copia isolada do repo nao tem esp-idf/), usa hostbuild/bootloader/
# bootloader.bin, que e' uma copia do mesmo (config de fabrica: DIO,
# 80 MHz; o merge_bin reescreve o campo de tamanho para 16 MB).
#
# O QEMU (e o chip) trabalham com a imagem preenchida ate' 16 MB: o
# `--fill-flash-size` garante que a particao rootfs inteira (ate'
# 0x1000000) va' como 0xFF onde o FS nao chega -- e' o estado "apagado".
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
APP=${1:-$ROOT/inferno-os/os/esp32s3/kernel.bin}
OUT=${2:-$ROOT/out/flash-inferno-rootfs.bin}
FS=${3:-$ROOT/inferno-os/os/esp32s3/rootfs.img}
ELF=${ELF:-$ROOT/inferno-os/os/esp32s3/kernel.elf}
CSV=${CSV:-$ROOT/partitions.csv}
PY=$(echo "$ROOT"/.espressif/python_env/*/bin/python)

test -f "$APP" || { echo "uso: $0 [app.bin] [saida.bin] [rootfs.img]" >&2; exit 1; }
test -f "$FS" || {
	echo "rootfs.img nao encontrado ($FS)." >&2
	echo "rode: cd inferno-os/os/esp32s3 && make rootfs && make image" >&2
	exit 1
}
test -f "$CSV" || { echo "partitions.csv nao encontrado" >&2; exit 1; }

BOOT=${BOOTLOADER:-}
if [ -z "$BOOT" ]; then
	for b in \
		"$ROOT/esp-idf/examples/get-started/hello_world/build/bootloader/bootloader.bin" \
		"$ROOT/hostbuild/bootloader/bootloader.bin"
	do
		test -f "$b" && { BOOT=$b; break; }
	done
fi
test -f "$BOOT" || {
	echo "bootloader nao encontrado; compilou o hello_world da IDF?" >&2
	echo "  cd esp-idf/examples/get-started/hello_world && idf.py set-target esp32s3 && idf.py build" >&2
	exit 1
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/mkflash.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

"$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --bin "$TMP/partitions.bin" >/dev/null
APP_OFF=$("$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --get factory --field offset)
FS_OFF=$("$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --get rootfs --field offset)
FS_SIZE=$("$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --get rootfs --field size)

# confere app (ELF) + tabela + imagem do FS antes de montar
if test -f "$ELF"; then
	"$PY" "$ROOT/scripts/ckimage.py" "$APP" "$ELF" \
		--part "$TMP/partitions.bin" --fs "$FS"
else
	"$PY" "$ROOT/scripts/ckimage.py" "$APP" \
		--part "$TMP/partitions.bin" --fs "$FS"
fi

echo "mkflash: app    $APP em $APP_OFF"
echo "mkflash: rootfs $FS em $FS_OFF (particao $FS_SIZE)"
echo "mkflash: boot   $BOOT em 0x0"

# sem exec: o trap apaga o diretorio temporario (com exec o trap nao roda)
"$PY" -m esptool --chip esp32s3 merge_bin \
	--flash_mode dio --flash_size 16MB --fill-flash-size 16MB \
	-o "$OUT" \
	0x0 "$BOOT" \
	0x8000 "$TMP/partitions.bin" \
	"$APP_OFF" "$APP" \
	"$FS_OFF" "$FS"
