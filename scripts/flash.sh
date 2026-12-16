#!/bin/sh
# Write the complete image (bootloader + partition table + app + root FS) to
# the Sticky.
#
#   ./scripts/flash.sh [image.bin] [/dev/cu.usbmodem5CBC4437941]
#
# The image is assembled by ./scripts/mkflash.sh from
# inferno-os/os/$BOARD/{kernel.bin,rootfs.img} and partitions.csv.  Before
# writing, mkflash runs ckimage.py (app against the ELF, app inside the 4 MB
# partition, root FS image with its checksum verified).
#
# --flash_size 16MB: esptool rewrites the bootloader size field (offset 0x0)
# and the `rootfs' partition ends at 0x1000000.  The chip has 32 MB, but with
# the current bootloader the S3 cache addresses flash with 24 bits; the upper
# 16 MB are unused -- see docs/port-plan.md §67.
#
# For a clean state (erases the old FS, NVS, everything):
#   $(PY) -m esptool --chip esp32s3 --port <port> erase_flash
# and then this script.
#
# KEEPDATA=1 writes everything EXCEPT the `data' partition (/data): the
# image is cut at the partition's offset (0xE10000).  It is the cable path
# that keeps the user's files: the migration to the A/B table (docs/ota.md)
# and the recovery of a unit whose two slots are bad.  It rewrites both
# slots and otadata, so the unit boots slot 0.
#   KEEPDATA=1 ./scripts/flash.sh out/flash-inferno-rootfs.bin /dev/cu.usbmodemXXXX
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-$ROOT/out/flash-inferno-rootfs.bin}
PORT=${2:-/dev/cu.usbmodem5CBC4437941}
PY=$(echo "${IDF_TOOLS_PATH:-$ROOT/.espressif}"/python_env/*/bin/python)

test -f "$IMG" || { echo "uso: $0 [imagem.bin] [porta]" >&2; exit 1; }

if [ "${KEEPDATA:-0}" != 0 ]; then
	CSV=${CSV:-$ROOT/partitions.csv}
	DOFF=$("$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --get data --field offset)
	CUT=$(mktemp "${TMPDIR:-/tmp}/flash-keepdata.XXXXXX")
	trap 'rm -f "$CUT"' EXIT
	head -c $((DOFF)) "$IMG" > "$CUT"
	echo "KEEPDATA: gravando so' 0x0..$DOFF (a particao data fica como esta')"
	IMG=$CUT
fi

echo "gravando $IMG ($(wc -c <"$IMG" | tr -d ' ') bytes) em $PORT (0x0, 16MB, 921600)"
"$PY" -m esptool --chip esp32s3 --port "$PORT" --baud 921600 \
	--before default_reset --after hard_reset \
	write_flash --flash_mode dio --flash_size 16MB 0x0 "$IMG"
