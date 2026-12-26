#!/bin/sh
# Build the image the soak test uses to reach the apps of Virgil's catalog
# (scripts/soak-qemu.py, docs/soak.md): the system as it is, plus Charon
# and Chess where a microSD card would hold them, /n/sd/apps/<name>.
#
#   . ./scripts/env.sh
#   ./scripts/mksoakimage.sh            # -> out/soak-image/flash.bin
#   ./scripts/soak-qemu.py --img out/soak-image/flash.bin
#
# IDLEGC=1 in the environment builds the kernel with the release's collector
# option, which the close test asks for (docs/closetest.md):
#
#   IDLEGC=1 ./scripts/mksoakimage.sh
#
# QEMU has no card and no network, and neither /tmp (1 MB) nor /data
# (256 KB a file) takes Chess's weights, so the apps go in the root FS.
# The kernel mounts only the root FS it was built with: this builds both,
# from the same sources as scripts/build-all.sh, which must have run (it
# makes limbo, the interpreter's headers and the bootloader).  The kernel directory is left
# clean, with the committed root FS table: build-all.sh again gives the
# plain image back.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOARD=${BOARD:-reterminal-sticky}
SOAK_APPS=${SOAK_APPS:-charon chess}
OUT=$ROOT/out/soak-image
K=$ROOT/inferno-os/os/$BOARD
BOOT=${BOOTLOADER:-$ROOT/out/bootloader/bootloader/bootloader.bin}

rm -rf "$OUT"
mkdir -p "$OUT/apps"
# shellcheck disable=SC2086
"$ROOT/scripts/mkapps.py" -o "$OUT/apps" --build "$OUT/build" $SOAK_APPS

cp -a "$ROOT/rootimg" "$OUT/root"
while IFS='	' read -r name version size sum file run title desc; do
	case $name in '#'*|'') continue ;; esac
	d=$OUT/root/n/sd/apps/$name
	mkdir -p "$d"
	tar -xf "$OUT/apps/$file" -C "$d"
	# the meta file lib/sysupdate writes when it installs (cmd/app.b reads it)
	printf 'version %s\nrun %s\ntitle %s\n' "$version" "$run" "$title" > "$d/app"
	echo "$name" >> "$OUT/installed"
done < "$OUT/apps/apps.txt"
# an image that has none of them would run the whole test with the
# steps skipped
for a in $SOAK_APPS; do
	grep -qx "$a" "$OUT/installed" 2>/dev/null ||
		{ echo "mksoakimage: no app $a in apps/" >&2; exit 1; }
done

restore() {
	make -C "$K" clean >/dev/null 2>&1 || true
	git -C "$ROOT" checkout -- "inferno-os/os/$BOARD/rootfs-full.c" \
		"inferno-os/os/$BOARD/rootfs-full.h" 2>/dev/null || true
}
trap restore EXIT
make -C "$K" clean >/dev/null 2>&1 || true
make -C "$K" rootfs ROOTDIR="$OUT/root"
make -C "$K" image IDLEGC="${IDLEGC:-}"
cp "$K/kernel.bin" "$K/kernel.elf" "$K/rootfs.img" "$OUT/"
# the bootloader build-all.sh made (in the soak workflow, the one of ci's
# `images' artifact); without it mkflash.sh looks where it always looks
test -f "$BOOT" && export BOOTLOADER="$BOOT"
BOARD=$BOARD "$ROOT/scripts/mkflash.sh" \
	"$K/kernel.bin" "$OUT/flash.bin" "$K/rootfs.img"
echo "mksoakimage: $OUT/flash.bin ($SOAK_APPS)"
