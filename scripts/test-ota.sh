#!/bin/sh
# Test the update (os/esp32s3/ota.c) on the host against power loss: the
# power goes in every single program and erase command of the kernel and of
# the bootloader, and the Sticky must always come back with a whole system,
# the old one unless the new one was asked for.
#
#   ./scripts/test-ota.sh
#   OTA=/tmp/old.c ./scripts/test-ota.sh    # another ota.c
#   VERBOSE=1 ...                           # with the prints of the kernel
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-ota
rm -rf "$OUT"
mkdir -p "$OUT/port" "$OUT/src"
# ota.c finds these before the kernel's headers: test-ota.c has it all
for h in src/u.h port/lib.h src/mem.h src/dat.h src/fns.h port/error.h src/libsec.h; do
	: > "$OUT/$h"
done
cp "${OTA:-$ROOT/inferno-os/os/esp32s3/ota.c}" "$OUT/src/ota.c"
${CC:-cc} -O1 -g -w -fno-builtin -fno-strict-aliasing -fplan9-extensions \
	-fsanitize=address,undefined -fno-sanitize=alignment \
	-o "$OUT/test" -I "$OUT/src" -I "$ROOT/scripts" "$ROOT/scripts/test-ota.c"
"$OUT/test"
