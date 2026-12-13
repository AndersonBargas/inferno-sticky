#!/bin/sh
# Compila o compilador Limbo no host (macOS arm64) para gerar runt.h/sysmod.h.
set -e
R=/Users/anderson/repos/esp32/inferno-os
O=/Users/anderson/repos/esp32/hostbuild
mkdir -p $O/obj
CF="-c -O1 -w -fcommon -std=gnu89 -I$R/MacOSX/386/include -I$R/include -I$O/obj"

# nomes especificos de arq/SO que nao servem no host
skip() {
	case "$1" in
	*-386.c|*-arm.c|*-mips.c|*-power.c|*-sparc.c|*-spim.c|*-thumb.c|*-plan9.c|*-Nt.c|*-win32.c|*-sun4.c|*-s800.c) return 0;;
	*dirstat-*.c) case "$1" in *posix*) return 1;; *) return 0;; esac;;
	*errstr-*.c)  case "$1" in *posix*) return 1;; *) return 0;; esac;;
	*getuser-*.c) case "$1" in *posix*) return 1;; *) return 0;; esac;;
	*getcallerpc-*.c|*setfcr-*.c) return 0;;
	esac
	return 1
}

build() {
	dir=$1; lib=$2
	: > $O/obj/$lib.files
	for f in $R/$dir/*.c; do
		b=$(basename $f .c)
		skip "$b" && continue
		case "$b" in *-posix) ;; esac
		echo "$b" >> $O/obj/$lib.files
		clang $CF -o $O/obj/$lib-$b.o "$f" 2>>$O/$lib.err || echo "FAIL $dir/$b" >> $O/$lib.fail
	done
	echo "== $lib: $(wc -l < $O/obj/$lib.files) arquivos, $(wc -l < $O/$lib.fail 2>/dev/null || echo 0) falhas"
}

build lib9 lib9
build libbio libbio
build libmath libmath
build libmp/port libmp
build libsec libsec
