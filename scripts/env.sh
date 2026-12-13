#!/bin/sh
# Full ESP-IDF environment inside the workspace (nothing in ~/.espressif).
#
#   cd <workspace root> && . ./scripts/env.sh
#
# Afterwards idf.py, esptool, qemu-system-xtensa and xtensa-esp32s3-elf-gcc
# are on PATH.

if [ ! -d "$PWD/esp-idf" ] || [ ! -d "$PWD/.espressif" ]; then
	echo "env.sh: rode a partir da raiz do workspace (onde ficam esp-idf/ e .espressif/)" >&2
	return 1 2>/dev/null || exit 1
fi

ROOT=$PWD

export IDF_PATH="$ROOT/esp-idf"
export IDF_TOOLS_PATH="$ROOT/.espressif"
# o component manager da IDF grava em ~/Library/Caches, fora do workspace
export HOME="$ROOT/.home"
mkdir -p "$HOME"

export PATH="$IDF_PATH/tools:$(echo "$IDF_TOOLS_PATH"/python_env/*/bin):$PATH"
export PATH="$(echo "$IDF_TOOLS_PATH"/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin):$PATH"
export PATH="$(echo "$IDF_TOOLS_PATH"/tools/qemu-xtensa/*/qemu/bin):$PATH"

unset CFLAGS CXXFLAGS
