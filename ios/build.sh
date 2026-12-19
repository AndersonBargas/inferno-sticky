#!/bin/sh
# Constrói o Inferno (inferno64sdl) como app de iPhone/iPad.
#
#   ios/build.sh [--team TEAMID] [--bundle-id ID] [--sim] [--device] [--open]
#
# Roda no Mac, com Xcode, Homebrew (sdl3 pkg-config bison) e cmake >= 3.28.
# Tudo fica em ios/work (ou $WORK):
#   host/         inferno64sdl compilado para o Mac (limbo, .dis, headers gerados)
#   iphoneos/     cópia do host com as libs e o emu compilados para o iPhone
#   iphonesimulator/  idem para o simulador
#   SDL/          fonte do SDL3 (o Xcode compila para o SDK escolhido)
#   root/         a árvore do Inferno que vai dentro do app
#   Inferno.xcframework, xcode/Inferno.xcodeproj
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$HERE/work}
COMMIT=$(cat "$HERE/INFERNO64SDL_COMMIT")
SDLTAG=$(cat "$HERE/SDL_TAG")
MINIOS=15.0
TEAM=""
BUNDLE_ID=""
DO_SIM=0
DO_DEV=0
DO_OPEN=0

while [ $# -gt 0 ]; do
	case "$1" in
	--team) TEAM=$2; shift 2 ;;
	--bundle-id) BUNDLE_ID=$2; shift 2 ;;
	--sim) DO_SIM=1; shift ;;
	--device) DO_DEV=1; shift ;;
	--open) DO_OPEN=1; shift ;;
	-h|--help) sed -n 2,14p "$0"; exit 0 ;;
	*) echo "build.sh: opção desconhecida: $1" >&2; exit 1 ;;
	esac
done

say() { printf '\n==> %s\n' "$*"; }
[ "$(uname -s)" = Darwin ] || { echo "build.sh: precisa de macOS com Xcode" >&2; exit 1; }
xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1 || { echo "build.sh: falta o Xcode (SDK do iOS)" >&2; exit 1; }
command -v cmake >/dev/null || { echo "build.sh: falta o cmake (brew install cmake)" >&2; exit 1; }
mkdir -p "$WORK"

# 1. o inferno64sdl para o Mac: fornece limbo, mk, os .dis e os headers gerados
H=$WORK/host
if [ ! -d "$H/.git" ]; then
	say "Baixando o inferno64sdl ($COMMIT)"
	git clone https://github.com/pkreyenhop/inferno64sdl "$H"
fi
(cd "$H" && git fetch -q origin && git checkout -q "$COMMIT")
if ! pkg-config --exists sdl3 2>/dev/null; then
	say "Instalando sdl3, pkg-config e bison (Homebrew) para o build do Mac"
	brew install sdl3 pkg-config bison
fi
if [ ! -x "$H/MacOSX/arm64/bin/emu" ] || [ ! -f "$H/dis/wm/wm.dis" ]; then
	say "Compilando o inferno64sdl para o Mac (uma vez)"
	(cd "$H" && ./build.sh)
fi

# 2. o SDL3
S=$WORK/SDL
if [ ! -d "$S/.git" ]; then
	say "Baixando o SDL3 ($SDLTAG)"
	git clone -q --depth 1 -b "$SDLTAG" https://github.com/libsdl-org/SDL "$S"
fi

# 3. libs e emu para cada SDK
LIBS="lib9 libbio libmp libsec libmath libinterp libkeyring libdraw libtk libmemdraw libmemlayer"
buildsdk() {
	sdk=$1; target=$2
	T=$WORK/$sdk
	say "Compilando o Inferno para $sdk"
	rsync -a --delete --exclude .git --exclude '*.o' --exclude '*.a' \
		--exclude 'o.*' --exclude '/dis' --exclude '/fonts' --exclude '/man' --exclude '/doc' \
		"$H/" "$T/"
	sysroot=$(xcrun --sdk "$sdk" --show-sdk-path)
	cc="xcrun -sdk $sdk clang"
	sed -e "s|^CC=.*|CC=		$cc -c|" \
	    -e "s|^AS=.*|AS=		$cc -c|" \
	    -e "s|^LD=.*|LD=		$cc -target $target -isysroot $sysroot|" \
	    -e "s|^AR=.*|AR=		xcrun -sdk $sdk ar|" \
	    -e "s|^CFLAGS=.*-arch arm64|CFLAGS=		-target $target -isysroot $sysroot -DINFERNO_IOS -Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types|" \
	    "$H/mkfiles/mkfile-MacOSX-arm64" > "$T/mkfiles/mkfile-MacOSX-arm64"
	cp "$HERE/emu/emu" "$T/emu/MacOSX/emu"
	cp "$HERE/emu/mkfile" "$T/emu/MacOSX/mkfile"
	cp "$HERE/emu/win-sdl3.c" "$T/emu/port/win-sdl3.c"
	for p in "$HERE"/patches/*.patch; do
		(cd "$T" && patch -s -p1 -N < "$p")
	done
	rm -f "$T/emu/MacOSX/emu.c" "$T/emu/MacOSX/emu.root.c" "$T/emu/MacOSX/emu.root.h"
	(cd "$T/emu/MacOSX" && AWK=awk O=o /bin/sh ../port/mkdevlist emu > mkdevlist.vars)
	PATH="$T/MacOSX/arm64/bin:$PATH"
	export PATH
	for d in $LIBS; do
		(cd "$T/$d" && mk ROOT="$T" SYSHOST=MacOSX OBJTYPE=arm64 install) >"$T/build-$d.log" 2>&1 ||
			{ tail -30 "$T/build-$d.log"; echo "build.sh: falhou em $sdk/$d (log: $T/build-$d.log)" >&2; exit 1; }
	done
	(cd "$T/emu/MacOSX" && mk ROOT="$T" SYSHOST=MacOSX OBJTYPE=arm64 SDLINC="$S/include" install) >"$T/build-emu.log" 2>&1 ||
		{ tail -30 "$T/build-emu.log"; echo "build.sh: falhou em $sdk/emu (log: $T/build-emu.log)" >&2; exit 1; }
	# uma lib só com tudo
	libs=$(sed -n 's/^LIBS=//p' "$T/emu/MacOSX/mkdevlist.vars")
	files="$T/MacOSX/arm64/lib/libemu.a"
	for l in $libs; do files="$files $T/MacOSX/arm64/lib/lib$l.a"; done
	mkdir -p "$WORK/out/$sdk"
	xcrun libtool -static -o "$WORK/out/$sdk/libinferno.a" $files 2>/dev/null
}
buildsdk iphoneos "arm64-apple-ios$MINIOS"
buildsdk iphonesimulator "arm64-apple-ios$MINIOS-simulator"

say "Juntando em Inferno.xcframework"
rm -rf "$WORK/Inferno.xcframework"
xcodebuild -create-xcframework \
	-library "$WORK/out/iphoneos/libinferno.a" \
	-library "$WORK/out/iphonesimulator/libinferno.a" \
	-output "$WORK/Inferno.xcframework" >/dev/null

# 4. a árvore do Inferno que vai no app
say "Montando a raiz do Inferno"
R=$WORK/root
rm -rf "$R"
mkdir -p "$R"
for d in dis fonts lib module icons locale usr Apps services man; do
	# never ship keys: $H may be a tree that has been used
	[ -d "$H/$d" ] && rsync -a --exclude '*.b' --exclude mkfile --exclude '/usr/*/keyring' "$H/$d" "$R/"
done
(cd "$R" && grep -v '^\(Inferno\|Linux\)/' "$H/lib/emptydirs" | xargs mkdir -p)
rsync -a "$HERE/root/" "$R/"
rm -f "$R/lib/ios/config" "$R/lib/wmsession"
ver=$(cd "$HERE/.." && git rev-parse --short HEAD 2>/dev/null || echo dev)
echo "$ver-$(date +%Y%m%d%H%M%S)" > "$R/.version"
chmod -R u+w "$R"

# 5. o projeto Xcode
say "Gerando o projeto Xcode"
set -- -DINFERNO_XCFRAMEWORK="$WORK/Inferno.xcframework" -DSDL_SOURCE_DIR="$S" -DINFERNO_ROOT_STAGE="$R"
[ -n "$TEAM" ] && set -- "$@" -DDEVELOPMENT_TEAM="$TEAM"
[ -n "$BUNDLE_ID" ] && set -- "$@" -DBUNDLE_ID="$BUNDLE_ID"
cmake -G Xcode -S "$HERE/app" -B "$WORK/xcode" -DCMAKE_SYSTEM_NAME=iOS "$@" >"$WORK/cmake.log" 2>&1 ||
	{ tail -30 "$WORK/cmake.log"; exit 1; }

if [ "$DO_SIM" = 1 ]; then
	say "Compilando para o simulador"
	xcodebuild -project "$WORK/xcode/InfernoIOS.xcodeproj" -scheme Inferno -configuration Debug \
		-sdk iphonesimulator -destination 'generic/platform=iOS Simulator' \
		CODE_SIGNING_ALLOWED=NO -derivedDataPath "$WORK/dd" build >"$WORK/xcodebuild-sim.log" 2>&1 ||
		{ grep -E 'error:' "$WORK/xcodebuild-sim.log" | head -30; exit 1; }
	echo "app: $WORK/dd/Build/Products/Debug-iphonesimulator/Inferno.app"
fi
if [ "$DO_DEV" = 1 ]; then
	say "Compilando para o iPhone"
	xcodebuild -project "$WORK/xcode/InfernoIOS.xcodeproj" -scheme Inferno -configuration Release \
		-sdk iphoneos -destination 'generic/platform=iOS' -allowProvisioningUpdates \
		-derivedDataPath "$WORK/dd" build >"$WORK/xcodebuild-dev.log" 2>&1 ||
		{ grep -E 'error:' "$WORK/xcodebuild-dev.log" | head -30; exit 1; }
	echo "app: $WORK/dd/Build/Products/Release-iphoneos/Inferno.app"
fi
[ "$DO_OPEN" = 1 ] && open "$WORK/xcode/InfernoIOS.xcodeproj"
say "Pronto. Projeto: $WORK/xcode/InfernoIOS.xcodeproj"
