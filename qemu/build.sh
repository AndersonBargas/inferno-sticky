#!/bin/sh
# Constroi o QEMU da Espressif com o painel SSD1677 emulado (Sticky).
#
#   ./qemu/build.sh                 # clona, aplica o patch e compila -> qemu/build/
#   ./qemu/build.sh /tmp/qemu-work  # arvore de trabalho em outro lugar
#
# O patch em qemu/patches/ adiciona:
#   - hw/display/ssd1677.c   painel e-paper 800x480 4 tons + bloco GPSPI2
#   - hw/gpio/esp32_gpio.c   GPIO_OUT/W1TS/W1TC/GPIO_IN de verdade (o modelo
#                            original era um stub que ignorava tudo)
#   - hw/xtensa/esp32s3.c    instancia o painel em 0x60024000 e desliga o
#                            esp_rgb (duas consoles graficas nao convivem)
#
# Requisitos (macOS/Homebrew): glib, pixman, sdl2, libgcrypt, ninja, meson.
#   brew install glib pixman sdl2 libgcrypt ninja meson pkg-config
#
# O pin e' o mesmo binario que esta em .espressif/tools/qemu-xtensa
# (esp_develop_9.2.2_20260417).  O SHA do commit e' verificado.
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

if git -C "$SRC" apply --reverse --check "$ROOT/qemu/patches/"*.patch 2>/dev/null; then
	echo "build.sh: patch ja' aplicado"
else
	git -C "$SRC" apply "$ROOT/qemu/patches/"*.patch
	echo "build.sh: patch aplicado"
fi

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
# install (e nao cp): o QEMU procura as ROMs em <prefix>/share/qemu
# (esp32s3_rev0_rom.bin, esp32-v3-rom.bin) e recusa subir sem elas.
PATH=$(dirname "$NINJA"):$PATH "$NINJA" -C "$BUILD" install

test -x "$OUT/bin/qemu-system-xtensa" || {
	echo "build.sh: install nao produziu $OUT/bin/qemu-system-xtensa" >&2
	exit 1
}
echo "build.sh: ok -> $OUT/bin/qemu-system-xtensa"
"$OUT/bin/qemu-system-xtensa" --version | head -1
