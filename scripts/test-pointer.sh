#!/bin/sh
# The queue of taps between the touch panel and the window system
# (os/port/devpointer.c) on the host: a reader that comes late gets every
# press and release, without another tap to push them (test-pointer.c).
#
#   ./scripts/test-pointer.sh
#   POINTERC=/tmp/old-devpointer.c ./scripts/test-pointer.sh   # another version
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-pointer
POINTERC=${POINTERC:-$ROOT/inferno-os/os/port/devpointer.c}
mkdir -p "$OUT"

# the file as it is, up to the device's own functions; mouse.Pointer, a
# member without a name, is Plan 9 C
sed -e '/^#include/d' -e '/^static Chan\*$/,$d' \
	-e 's/^	Pointer;$/	union { Pointer; Pointer whole; };/' \
	-e 's/mouse\.Pointer/mouse.whole/' "$POINTERC" > "$OUT/pointer-host.c"
grep -q '^mouseconsume(void)$' "$OUT/pointer-host.c" || {
	echo "test-pointer: $POINTERC changed; fix the sed above" >&2
	exit 1
}
${CC:-cc} -std=gnu11 -fms-extensions -O2 -g -w -I "$OUT" \
	-o "$OUT/test" "$ROOT/scripts/test-pointer.c"
"$OUT/test"
