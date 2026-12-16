#!/bin/sh
# Build the Limbo compiler for the host, from inferno-os/limbo and the
# libraries it links (lib9, libbio, libmath, libmp), plus
# hostbuild/compat.c (mallocz, md5, ...) and hostbuild/dtoa-local.c.
#
#   ./hostbuild/build-limbo.sh                     # native: macOS or Linux
#   OUT=/tmp/limbo ./hostbuild/build-limbo.sh      # somewhere else
#   CC="zig cc -target aarch64-macos" AR="zig ar" HOSTINC=MacOSX/386 \
#       ./hostbuild/build-limbo.sh                 # cross: macOS arm64 from Linux
#
# HOSTINC names the host directory whose include/lib9.h is used
# (MacOSX/386 or Linux/386): inferno-os/$HOSTINC if present, otherwise the
# copy in hostbuild/hostinc/$HOSTINC.
# INCPATH is the default -I of the compiler (the module/ it reads
# include "sys.m" from); scripts/build-dis.sh and gen-headers.sh pass -I
# anyway.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$H/../inferno-os
OUT=${OUT:-$H/limbo}
CC=${CC:-cc}
AR=${AR:-ar}
case "$(uname -s)" in
Darwin)	HOSTINC=${HOSTINC:-MacOSX/386};;
*)	HOSTINC=${HOSTINC:-Linux/386};;
esac
INCPATH=${INCPATH:-/Users/anderson/repos/esp32/inferno-os/module}
YACC=${YACC:-bison -y}

# lib9.h of the host: inferno-os/<HOSTINC>/include if a full upstream copy
# is there, else the one kept in hostbuild/hostinc (upstream inferno-os
# 36616fe5, unchanged).
HINC=$R/$HOSTINC/include
[ -f "$HINC/lib9.h" ] || HINC=$H/hostinc/$HOSTINC/include
if [ ! -f "$HINC/lib9.h" ]; then
	echo "build-limbo: no lib9.h for $HOSTINC (inferno-os/$HOSTINC or hostbuild/hostinc/$HOSTINC)" >&2
	exit 1
fi

O=$(mktemp -d)
trap 'rm -rf "$O"' EXIT
# include/mathi.h declares strtod(char*, char**) as the kernel's lib9.h
# does; the host's stdlib.h says const char*.  A copy with the host's
# declaration goes first on the include path.
mkdir -p "$O/fixinc"
sed 's/^extern[ 	]*double[ 	]*strtod(char \*/extern double strtod(const char */' "$R/include/mathi.h" > "$O/fixinc/mathi.h"
CF="-c -O1 -w -fcommon -std=gnu89 -I$O/fixinc -I$HINC -I$R/include -I$O"

cc1() {
	$CC $CF "$@"
}

# what is for another system, or what compat.c/dtoa-local.c replace
skip() {
	case "$1" in
	*-386|*-arm|*-mips|*-power|*-sparc|*-spim|*-thumb|*-plan9|*-Nt|*-win32|*-sun4|*-s800) return 0;;
	dirstat-*|errstr-*|getuser-*) case "$1" in *posix) return 1;; *) return 0;; esac;;
	getcallerpc-*|setfcr-*|dtoa|strtod) return 0;;
	esac
	return 1
}

# Each library goes into an archive, so that only what limbo uses is
# linked; a file that does not compile on this host (lock.c and the other
# kernel-only ones) is left out.
for dir in lib9 libbio libmath libmp/port; do
	lib=$(echo $dir | sed 's|/.*||')
	mkdir -p "$O/$lib"
	for f in "$R/$dir"/*.c; do
		b=$(basename "$f" .c)
		skip "$b" && continue
		cc1 -o "$O/$lib/$b.o" "$f" 2>/dev/null || rm -f "$O/$lib/$b.o"
	done
	$AR rcs "$O/$lib.a" "$O/$lib"/*.o
done
cc1 -D__LITTLE_ENDIAN -Dstrtod=limbo_strtod -I$R/libmath -o "$O/dtoa-local.o" "$H/dtoa-local.c"
cc1 -o "$O/compat.o" "$H/compat.c"

(cd "$O" && $YACC -d "$R/limbo/limbo.y" && mv y.tab.c limbo-y.tab.c)
for f in "$R"/limbo/*.c; do
	cc1 -I"$R/limbo" "-DINCPATH=\"$INCPATH\"" -o "$O/limbo-$(basename "$f" .c).o" "$f"
done
cc1 -I"$R/limbo" "-DINCPATH=\"$INCPATH\"" -o "$O/limbo-ytab.o" "$O/limbo-y.tab.c"

$CC -o "$OUT" "$O"/*.o "$O/libbio.a" "$O/libmath.a" "$O/libmp.a" "$O/lib9.a" -lm
echo "build-limbo: $OUT"
