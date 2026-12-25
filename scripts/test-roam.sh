#!/bin/sh
# When the Wi-Fi station changes access points (os/esp32s3/wifi/roam.c),
# on the host: test-roam.c walks it through a mesh.
#
#   ./scripts/test-roam.sh
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-roam
mkdir -p "$OUT"

sed -e '/^#include/d' "$ROOT/inferno-os/os/esp32s3/wifi/roam.c" > "$OUT/roam-host.c"
${CC:-cc} -std=gnu11 -O2 -g -Wall -I "$OUT" -I "$ROOT/inferno-os/os/esp32s3/wifi" \
	-o "$OUT/test" "$ROOT/scripts/test-roam.c"
"$OUT/test"
