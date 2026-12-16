#!/bin/sh
# Build the IDF second-stage bootloader the port reuses, in DIO or QIO, with
# the app rollback of the A/B slots (docs/ota.md).
#
#   ./scripts/mkbootloader.sh        # dio -> esp-idf/.../hello_world/build/bootloader/bootloader.bin
#   ./scripts/mkbootloader.sh qio    # qio -> esp-idf/.../hello_world/build-qio/bootloader/bootloader.bin
#
# Why QIO lives here and not in the kernel: the kernel executes in place
# from flash through the I-cache, and every cache miss is a flash read.  In
# DIO a 32-byte line takes ~2x the bus time of QIO.  IDF switches a quad
# flash to QIO in the *bootloader* (bootloader_enable_qio_mode: sets the QE
# bit in the status register, then puts SPI0 in QIO read), and only when it
# is built with CONFIG_ESPTOOLPY_FLASHMODE_QIO=y.  The image headers stay
# `dio' in both cases (that is what IDF writes too), so kernel.bin does not
# change.  The Sticky's flash is a W25Q256 (JEDEC ef4019, flash.c), which
# the IDF QIO table knows (Winbond, QE in SR2).
#
# Then:  FLASHMODE=qio ./scripts/mkflash.sh   (picks the build-qio bootloader)
#
# Uses the workspace toolchain (scripts/env.sh) and cmake + ninja.  The
# Python dependency check of IDF is skipped (only the bootloader is built).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
MODE=${1:-dio}
case "$MODE" in
dio)	BUILD=build ;;
qio)	BUILD=build-qio ;;
*)	echo "uso: $0 [dio|qio]" >&2; exit 1 ;;
esac

cd "$ROOT"
# The workspace IDF (esp-idf/ + .espressif/) if there is one; otherwise an
# IDF already in the environment (the espressif/idf image, used by
# scripts/build-all.sh and CI), with the build under $BOOTDIR.
if [ -d "$ROOT/esp-idf" ]; then
	# shellcheck disable=SC1091
	. "$ROOT/scripts/env.sh" >/dev/null
fi
test -n "${IDF_PATH:-}" -a -n "${IDF_TOOLS_PATH:-}" || {
	echo "mkbootloader: no ESP-IDF (esp-idf/ in the workspace or IDF_PATH)" >&2
	exit 1
}
PY=$(echo "$IDF_TOOLS_PATH"/python_env/*/bin/python)
APP=$IDF_PATH/examples/get-started/hello_world
OUT=${BOOTDIR:-$APP/$BUILD}
mkdir -p "$OUT"

DEFAULTS=$OUT/sdkconfig.defaults.inferno
if [ "$MODE" = qio ]; then
	printf 'CONFIG_ESPTOOLPY_FLASHMODE_QIO=y\nCONFIG_ESPTOOLPY_FLASHFREQ_80M=y\n' > "$DEFAULTS"
else
	printf 'CONFIG_ESPTOOLPY_FLASHMODE_DIO=y\nCONFIG_ESPTOOLPY_FLASHFREQ_80M=y\n' > "$DEFAULTS"
fi
# A/B slots (docs/ota.md): the bootloader does the rollback -- an otadata
# entry NEW becomes PENDING_VERIFY when it boots and, if the kernel has not
# confirmed it (VALID) by the next boot, ABORTED, so the other slot boots.
printf 'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y\n' >> "$DEFAULTS"

cmake -S "$APP" -B "$OUT" -G Ninja -DIDF_TARGET=esp32s3 \
	-DPYTHON="$PY" -DPYTHON_DEPS_CHECKED=1 \
	-DSDKCONFIG="$OUT/sdkconfig" -DSDKCONFIG_DEFAULTS="$DEFAULTS" >/dev/null
ninja -C "$OUT" bootloader >/dev/null
grep -q "^CONFIG_ESPTOOLPY_FLASHMODE_$(echo "$MODE" | tr a-z A-Z)=y" "$OUT/sdkconfig" || {
	echo "mkbootloader: sdkconfig sem FLASHMODE_$MODE" >&2
	exit 1
}
grep -q "^CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y" "$OUT/sdkconfig" || {
	echo "mkbootloader: sdkconfig sem APP_ROLLBACK_ENABLE (apague $OUT/sdkconfig e rode de novo)" >&2
	exit 1
}
echo "mkbootloader: $MODE -> $OUT/bootloader/bootloader.bin"
sha256sum "$OUT/bootloader/bootloader.bin" 2>/dev/null || shasum -a 256 "$OUT/bootloader/bootloader.bin"
