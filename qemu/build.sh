#!/bin/sh
# Constroi o QEMU da Espressif com o painel SSD1677 e o touch GT911 (Sticky).
#
#   ./qemu/build.sh                 # clona, aplica os patches e compila -> qemu/build/
#   ./qemu/build.sh /tmp/qemu-work  # arvore de trabalho em outro lugar
#
# Os patches em qemu/patches/ (nesta ordem) adicionam:
#   0001-esp32s3-ssd1677-panel.patch
#   - hw/display/ssd1677.c   painel e-paper 800x480 4 tons + bloco GPSPI2
#   - hw/gpio/esp32_gpio.c   GPIO_OUT/W1TS/W1TC/GPIO_IN de verdade (o modelo
#                            original era um stub que ignorava tudo)
#   - hw/xtensa/esp32s3.c    instancia o painel em 0x60024000 e desliga o
#                            esp_rgb (duas consoles graficas nao convivem)
#   0002-esp32s3-gt911-touch.patch
#   - hw/input/gt911.c       escravo I2C no nivel do GPIO (SCL=GPIO2,
#                            SDA=GPIO3) + mapa do GT911 + input do QEMU
#   - hw/gpio/esp32_gpio.c   enable/pull-up e wired-AND no GPIO_IN, com o
#                            line handler que o escravo observa
#   - hw/xtensa/esp32s3.c    instancia o gt911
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

# A arvore de trabalho e' descartavel: volta ao pin e aplica os patches do
# zero.  Testar "ja' aplicado" com dois patches sobrepostos nao funciona (o
# reverse-check do 0001 falha depois que o 0002 mexeu nos mesmos arquivos),
# e um reset tambem conserta uma aplicacao parcial de uma rodada anterior.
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
# install (e nao cp): o QEMU procura as ROMs em <prefix>/share/qemu
# (esp32s3_rev0_rom.bin, esp32-v3-rom.bin) e recusa subir sem elas.
PATH=$(dirname "$NINJA"):$PATH "$NINJA" -C "$BUILD" install

test -x "$OUT/bin/qemu-system-xtensa" || {
	echo "build.sh: install nao produziu $OUT/bin/qemu-system-xtensa" >&2
	exit 1
}
echo "build.sh: ok -> $OUT/bin/qemu-system-xtensa"
"$OUT/bin/qemu-system-xtensa" --version | head -1
