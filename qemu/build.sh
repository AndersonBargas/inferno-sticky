#!/bin/sh
# Build Espressif's QEMU with the SSD1677 panel and GT911 touch (Sticky).
#
#   ./qemu/build.sh                 # clone, apply patches and build -> qemu/build/
#   ./qemu/build.sh /tmp/qemu-work  # work tree elsewhere
#
# The patches in qemu/patches/ (in this order) add:
#   0001-esp32s3-ssd1677-panel.patch
#   - hw/display/ssd1677.c   800x480 4-tone e-paper panel + GPSPI2 block
#   - hw/gpio/esp32_gpio.c   real GPIO_OUT/W1TS/W1TC/GPIO_IN (the original
#                            model was a stub that ignored everything)
#   - hw/xtensa/esp32s3.c    instantiates the panel at 0x60024000 and disables
#                            esp_rgb (two graphical consoles do not coexist)
#   0002-esp32s3-gt911-touch.patch
#   - hw/input/gt911.c       I2C slave at the GPIO level (SCL=GPIO2,
#                            SDA=GPIO3) + GT911 map + QEMU input
#   - hw/gpio/esp32_gpio.c   enable/pull-up and wired-AND on GPIO_IN, with the
#                            line handler the slave observes
#   - hw/xtensa/esp32s3.c    instantiates the gt911
#   0003-ssi-psram-negative-address.patch
#   - hw/misc/ssi_psram.c    bounds check of a negative PSRAM address (a
#                            Linux build segfaulted in the kernel's probe)
#   0004-esp32s3-cache-flush-translated-code.patch
#   - hw/misc/esp32s3_cache.c flush translated code when a flash page is
#                            mapped (a slot rewritten by OTA ran stale code)
#   0005-esp32s3-timg-watchdog-reset.patch
#   - the watchdogs of the timer groups reset the chip, with their cause
#   0006-esp32s3-ssd1677-bit-bang.patch
#   - the panel takes its bytes from the GPIOs too, as when SPI2 failed
#
# Requirements (macOS/Homebrew): glib, pixman, sdl2, libgcrypt, ninja, meson.
#   brew install glib pixman sdl2 libgcrypt ninja meson pkg-config
# Linux (Debian/Ubuntu):
#   apt install libglib2.0-dev libpixman-1-dev libsdl2-dev libgcrypt20-dev \
#       libslirp-dev ninja-build meson pkg-config
#
# The pin is the same binary as in .espressif/tools/qemu-xtensa
# (esp_develop_9.2.2_20260417).  The commit SHA is verified.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=${1:-$ROOT/qemu/build-src}
SRC=$WORK/qemu
TAG=esp-develop-9.2.2-20260417
COMMIT=40edccac415693c5130f91c01d84176ae6008566
OUT=$ROOT/qemu/build

echo "build.sh: fonte em $SRC"
mkdir -p "$WORK" "$OUT"

if [ ! -d "$SRC/.git" ]; then
	git clone --depth 1 --branch "$TAG" \
		https://github.com/espressif/qemu.git "$SRC"
fi

HAVE=$(git -C "$SRC" rev-parse HEAD)
if [ "$HAVE" != "$COMMIT" ]; then
	echo "build.sh: commit $HAVE != $COMMIT (tag $TAG); refazendo o clone" >&2
	rm -rf "$SRC"
	git clone --depth 1 --branch "$TAG" \
		https://github.com/espressif/qemu.git "$SRC"
	HAVE=$(git -C "$SRC" rev-parse HEAD)
	test "$HAVE" = "$COMMIT" || {
		echo "build.sh: commit inesperado $HAVE" >&2
		exit 1
	}
fi
echo "build.sh: QEMU $TAG ($HAVE)"

# The work tree is disposable: reset to the pin and apply the patches from
# scratch.  Testing "already applied" with two overlapping patches does not
# work (0001's reverse-check fails after 0002 has touched the same files),
# and a reset also repairs a partial application from a previous run.
if [ -n "$(git -C "$SRC" status --porcelain)" ]; then
	echo "build.sh: restaurando $SRC no pin $COMMIT"
	git -C "$SRC" reset --hard "$COMMIT" >/dev/null
	git -C "$SRC" clean -fd >/dev/null
fi
git -C "$SRC" apply "$ROOT/qemu/patches/"*.patch
echo "build.sh: patches aplicados"

# ninja/meson: usa o PATH, ou o ninja do PlatformIO se existir.
NINJA=${NINJA:-$(command -v ninja || true)}
if [ -z "$NINJA" ] && [ -x "$HOME/.platformio/packages/tool-ninja/ninja" ]; then
	NINJA=$HOME/.platformio/packages/tool-ninja/ninja
fi
test -n "$NINJA" || { echo "build.sh: ninja nao encontrado" >&2; exit 1; }
command -v meson >/dev/null 2>&1 || {
	echo "build.sh: meson nao encontrado (pip install meson)" >&2
	exit 1
}

BUILD=$WORK/build
mkdir -p "$BUILD"
if [ ! -f "$BUILD/build.ninja" ]; then
	(
		cd "$BUILD"
		"$SRC/configure" \
			--target-list=xtensa-softmmu \
			--enable-sdl --enable-gcrypt --disable-gnutls \
			--disable-docs --disable-werror --disable-gtk --disable-vnc \
			--disable-opengl --disable-curses --disable-vte --disable-tools \
			--disable-guest-agent \
			--prefix="$OUT" --ninja="$NINJA"
	)
fi

PATH=$(dirname "$NINJA"):$PATH "$NINJA" -C "$BUILD" -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
# install (not cp): QEMU looks for the ROMs in <prefix>/share/qemu
# (esp32s3_rev0_rom.bin, esp32-v3-rom.bin) and refuses to start without them.
PATH=$(dirname "$NINJA"):$PATH "$NINJA" -C "$BUILD" install

test -x "$OUT/bin/qemu-system-xtensa" || {
	echo "build.sh: install nao produziu $OUT/bin/qemu-system-xtensa" >&2
	exit 1
}
echo "build.sh: ok -> $OUT/bin/qemu-system-xtensa"
"$OUT/bin/qemu-system-xtensa" --version | head -1
