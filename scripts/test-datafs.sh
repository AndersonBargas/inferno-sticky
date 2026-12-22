#!/bin/sh
# Test /data (os/esp32s3/ramfs.c) on the host against power loss: the file
# system runs on a simulated NOR flash that loses power at every single
# program and erase command, and must come back with the files as they
# were before or after the operation that was cut.
#
#   ./scripts/test-datafs.sh            # all tests
#   RAMFS=/tmp/old.c ./scripts/test-datafs.sh    # another ramfs.c
#   VERBOSE=1 ...                       # with the prints of the kernel
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-datafs
rm -rf "$OUT"
mkdir -p "$OUT/port" "$OUT/src"
# ramfs.c finds these before the kernel's headers: test-datafs.c has it all
for h in src/u.h port/lib.h src/mem.h src/dat.h src/fns.h port/error.h; do
	: > "$OUT/$h"
done
cp "${RAMFS:-$ROOT/inferno-os/os/esp32s3/ramfs.c}" "$OUT/src/ramfs.c"
# the file system before issue #143 has no Rnode.old
old=
grep -q oldlen "$OUT/src/ramfs.c" || old=-DOLDFS
${CC:-cc} $old -O1 -g -w -fno-builtin -fno-strict-aliasing -fplan9-extensions \
	-fsanitize=address,undefined -fno-sanitize=alignment \
	-o "$OUT/test" -I "$OUT/src" -I "$ROOT/scripts" "$ROOT/scripts/test-datafs.c"
# the tests do not depend on each other
pids=
for t in $("$OUT/test" list); do
	"$OUT/test" "$t" > "$OUT/$t.log" 2>&1 &
	pids="$pids $!:$t"
done
fail=0
for p in $pids; do
	if wait "${p%%:*}"; then
		tail -1 "$OUT/${p#*:}.log"
	else
		tail -15 "$OUT/${p#*:}.log"
		echo "test-datafs: FAIL ${p#*:}"
		fail=1
	fi
done
exit $fail
