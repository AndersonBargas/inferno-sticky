#!/bin/sh
# Assemble the complete flash image:
#
#   bootloader (0x0) + partition table (0x8000) + app (`ota_0', 0x10000) +
#   root FS image (`rootfs0', 0x610000) -- slot 0 of the A/B table
#   (docs/ota.md); slot 1, otadata and /data go erased (0xFF)
#
#   ./scripts/mkflash.sh [app.bin] [output.bin] [rootfs.img]
#
# Defaults: inferno-os/os/$BOARD/{kernel.bin,rootfs.img} (BOARD=reterminal-sticky) ->
#           out/flash-inferno-rootfs.bin (sized by the partition table: 16 MB on
#           the Sticky, 8 MB on esp32s3-devkitc)
#
# The table comes from partitions.csv (hostbuild/genparts.py): the kernel does
# NOT have the offsets compiled in, it reads the table from flash at boot and
# finds the partition by its label, `rootfsN' for the slot it runs from
# (see os/esp32s3/flash.c, rootsel.c and ota.c).
#
# The bootloader is the one from the workspace IDF build; if it does not exist
# (an isolated copy of the repo has no esp-idf/), it uses
# hostbuild/bootloader/bootloader.bin, a copy of the same one (factory config:
# DIO, 80 MHz; merge_bin rewrites the size field to $FLASHSIZE).
#
# QEMU (and the chip) work with the image filled to the whole flash:
# `--fill-flash-size` makes the whole rootfs partition (up to the end of the flash) go as
# 0xFF where the FS does not reach -- that is the "erased" state.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOARD=${BOARD:-reterminal-sticky}
KDIR=$ROOT/inferno-os/os/$BOARD
APP=${1:-$KDIR/kernel.bin}
OUT=${2:-$ROOT/out/flash-inferno-rootfs.bin}
FS=${3:-$KDIR/rootfs.img}
ELF=${ELF:-$KDIR/kernel.elf}
# a board with its own flash layout ships os/<board>/partitions.csv
if [ -z "${CSV:-}" ] && [ -f "$KDIR/partitions.csv" ]; then
	CSV=$KDIR/partitions.csv
fi
CSV=${CSV:-$ROOT/partitions.csv}
PY=$(echo "${IDF_TOOLS_PATH:-$ROOT/.espressif}"/python_env/*/bin/python)

test -f "$APP" || { echo "uso: $0 [app.bin] [saida.bin] [rootfs.img]" >&2; exit 1; }
test -f "$FS" || {
	echo "rootfs.img nao encontrado ($FS)." >&2
	echo "rode: cd inferno-os/os/$BOARD && make rootfs && make image" >&2
	exit 1
}
test -f "$CSV" || { echo "partitions.csv nao encontrado" >&2; exit 1; }
# flash size: the end of the last partition, rounded up to 4/8/16/32 MB
FLASHSIZE=${FLASHSIZE:-$(python3 - "$CSV" <<'PY'
import sys
end = 0
for l in open(sys.argv[1]):
    l = l.split('#')[0].strip()
    if not l:
        continue
    f = [x.strip() for x in l.split(',')]
    if len(f) >= 5 and f[3] and f[4]:
        end = max(end, int(f[3], 0) + int(f[4], 0))
mb = 4
while mb * 1024 * 1024 < end:
    mb *= 2
print("%dMB" % mb)
PY
)}

# FLASHMODE=qio: use the QIO bootloader (./scripts/mkbootloader.sh qio).  It
# switches the flash to QIO itself; the headers below stay `dio', as in IDF.
FLASHMODE=${FLASHMODE:-dio}
case "$FLASHMODE" in
dio)	BDIR=build ;;
qio)	BDIR=build-qio ;;
*)	echo "mkflash: FLASHMODE=$FLASHMODE (dio|qio)" >&2; exit 1 ;;
esac

BOOT=${BOOTLOADER:-}
if [ -z "$BOOT" ]; then
	for b in \
		"$ROOT/esp-idf/examples/get-started/hello_world/$BDIR/bootloader/bootloader.bin" \
		"$ROOT/hostbuild/bootloader-$FLASHMODE/bootloader.bin" \
		$([ "$FLASHMODE" = dio ] && echo "$ROOT/hostbuild/bootloader/bootloader.bin")
	do
		test -f "$b" && { BOOT=$b; break; }
	done
fi
test -f "$BOOT" || {
	echo "bootloader ($FLASHMODE) nao encontrado; rode ./scripts/mkbootloader.sh $FLASHMODE" >&2
	exit 1
}

mkdir -p "$(dirname "$OUT")"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mkflash.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

"$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --bin "$TMP/partitions.bin" >/dev/null
# A/B table (OTA, docs/ota.md): the image goes to slot 0 (`ota_0' +
# `rootfs0'); slot 1 and `otadata' stay erased, so the bootloader boots
# ota_0 and writes its first otadata entry by itself.  An old one-slot
# table (`factory' + `rootfs') still works.
part() {
	"$PY" "$ROOT/hostbuild/genparts.py" "$CSV" --get "$1" --field "$2" 2>/dev/null
}
APPNAME=ota_0
part ota_0 offset >/dev/null || APPNAME=factory
FSNAME=rootfs0
part rootfs0 offset >/dev/null || FSNAME=rootfs
APP_OFF=$(part $APPNAME offset)
FS_OFF=$(part $FSNAME offset)
FS_SIZE=$(part $FSNAME size)
test -n "$APP_OFF" && test -n "$FS_OFF" || {
	echo "mkflash: $CSV sem ota_0/rootfs0 (ou factory/rootfs)" >&2
	exit 1
}

# check app (ELF) + table + FS image before assembling
if test -f "$ELF"; then
	"$PY" "$ROOT/scripts/ckimage.py" "$APP" "$ELF" \
		--part "$TMP/partitions.bin" --fs "$FS"
else
	"$PY" "$ROOT/scripts/ckimage.py" "$APP" \
		--part "$TMP/partitions.bin" --fs "$FS"
fi

echo "mkflash: app    $APP em $APP_OFF ($APPNAME)"
echo "mkflash: rootfs $FS em $FS_OFF ($FSNAME, particao $FS_SIZE)"
echo "mkflash: boot   $BOOT em 0x0 ($FLASHMODE)"

# no exec: the trap removes the temporary directory (with exec the trap does not run)
"$PY" -m esptool --chip esp32s3 merge_bin \
	--flash_mode dio --flash_size $FLASHSIZE --fill-flash-size $FLASHSIZE \
	-o "$OUT" \
	0x0 "$BOOT" \
	0x8000 "$TMP/partitions.bin" \
	"$APP_OFF" "$APP" \
	"$FS_OFF" "$FS"
