#!/bin/sh
# Build everything from source, in order, the way CI does:
#
#   1. limbo       hostbuild/build-limbo.sh  -> out/host/limbo (native)
#   2. headers     hostbuild/gen-headers.sh  (libinterp/sysmod.h, runt.h, ...)
#   3. dis         scripts/build-dis.sh      (every versioned .dis)
#   4. bootloader  scripts/mkbootloader.sh   -> out/bootloader/ (needs IDF)
#   5. kernel      make rootfs + make image + mkflash.sh, for each board
#                  -> out/<board>/{kernel.bin,rootfs.img,flash.bin}
#
#   ./scripts/build-all.sh                 # all steps, all boards
#   STEPS="limbo headers dis" ./scripts/build-all.sh
#   BOARDS=esp32s3-devkitc ./scripts/build-all.sh
#
# The reproducible environment is the espressif/idf:v5.5.6 image, which
# has the Xtensa toolchain, esptool, cmake/ninja, gcc and bison:
#
#   ./scripts/docker-build.sh              # this script inside the image
#
# Outside the image it needs IDF_TOOLS_PATH/IDF_PATH (scripts/env.sh) and a
# C compiler and bison for the host.  See docs/build.md.
#
# Steps 2 and 3 rewrite files that are versioned (rootimg*/dis/*.dis,
# os/<board>/rootfs-*.[ch]); scripts/check-tree.sh fails if they differ.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
STEPS=${STEPS:-limbo headers dis bootloader kernel}
BOARDS=${BOARDS:-reterminal-sticky esp32s3-devkitc}
OUT=$ROOT/out
HOSTLIMBO=$OUT/host/limbo
LIMBO=${LIMBO:-$HOSTLIMBO}
export LIMBO

has() { case " $STEPS " in *" $1 "*) return 0;; esac; return 1; }
say() { echo "== build-all: $*"; }

mkdir -p "$OUT/host"

if has limbo; then
	say "limbo from inferno-os/limbo"
	OUT=$HOSTLIMBO "$ROOT/hostbuild/build-limbo.sh"
fi
test -x "$LIMBO" || { echo "build-all: no limbo at $LIMBO (step limbo)" >&2; exit 1; }

if has headers; then
	say "interpreter headers"
	"$ROOT/hostbuild/gen-headers.sh"
fi

if has dis; then
	say "Dis modules"
	"$ROOT/scripts/build-dis.sh" >/dev/null 2>"$OUT/host/build-dis.log" || {
		cat "$OUT/host/build-dis.log" >&2
		exit 1
	}
	echo "build-dis: $(grep -c . "$OUT/host/build-dis.log" || true) warning lines (out/host/build-dis.log)"
fi

BOOT=${BOOTLOADER:-$OUT/bootloader/bootloader/bootloader.bin}
if has bootloader; then
	say "IDF second-stage bootloader (DIO)"
	BOOTDIR=$OUT/bootloader "$ROOT/scripts/mkbootloader.sh" dio
fi

if has kernel; then
	for b in $BOARDS; do
		say "kernel for $b"
		K=$ROOT/inferno-os/os/$b
		test -f "$K/board.h" || { echo "build-all: no board $b" >&2; exit 1; }
		# a clean kernel: a .imgconf of another configuration would
		# leave stale objects behind
		make -C "$K" clean >/dev/null 2>&1 || true
		make -C "$K" rootfs
		make -C "$K" image
		mkdir -p "$OUT/$b"
		cp "$K/kernel.bin" "$K/kernel.elf" "$K/rootfs.img" "$OUT/$b/"
		if [ -f "$BOOT" ]; then
			BOARD=$b BOOTLOADER=$BOOT "$ROOT/scripts/mkflash.sh" \
				"$K/kernel.bin" "$OUT/$b/flash.bin" "$K/rootfs.img"
		else
			echo "build-all: no bootloader ($BOOT): out/$b/flash.bin not built"
		fi
	done
fi
say "ok"
