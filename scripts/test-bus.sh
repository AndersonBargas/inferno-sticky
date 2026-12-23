#!/bin/sh
# The bit-banged buses of the Sticky on the host, with devices that fail:
#
#   test-i2c   esp32s3/i2c.c and reterminal-sticky/touch.c against a model
#              of I2C slaves (test-i2c.c): absent, holding the clock,
#              silent and back.
#   test-sd    reterminal-sticky/sd.c against a model of a card in SPI
#              mode (test-sd.c): pulled out, put back, exchanged.
#   test-batcrit  reterminal-sticky/batcrit.c, the decision to power off
#              with the battery empty (test-batcrit.c): dips, a wrong gauge.
#
#   ./scripts/test-bus.sh
#   V=1 ./scripts/test-bus.sh                   # with the drivers' own log
#   SDC=/tmp/old-sd.c I2CC=... TOUCHC=... ./scripts/test-bus.sh  # other versions
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-bus
OS=$ROOT/inferno-os/os
SDC=${SDC:-$OS/reterminal-sticky/sd.c}
I2CC=${I2CC:-$OS/esp32s3/i2c.c}
TOUCHC=${TOUCHC:-$OS/reterminal-sticky/touch.c}
mkdir -p "$OUT"

# the driver as it is, with its register accesses sent to the model
host() {
	sed -e '1i #include "test-bus.h"' -e '/^#include/d' \
		-e 's/^#define	\(GW\|W1TS\|W1TC\)(r, v).*/#define \1(r, v)	gpiow(r, v)/' \
		-e 's/\*(volatile ulong\*)(GPIOBASE+\(GIN1*\))/gpior(\1)/g' \
		-e 's/(volatile ulong\*)(IOMUXBASE + IOMUXREG + 4\*pin)/\&hostmux[pin]/' \
		-e 's/^	QLock;$/	union { QLock; QLock qlk; };/' \
		-e 's/qlock(&card)/qlock(\&card.qlk)/; s/qunlock(&card)/qunlock(\&card.qlk)/' \
		"$1" > "$2"
	if grep -q '(volatile ulong' "$2"; then
		echo "test-bus: the register accesses of $1 changed; fix the sed above" >&2
		exit 1
	fi
}
host "$SDC" "$OUT/sd-host.c"
host "$I2CC" "$OUT/i2c-host.c"
host "$TOUCHC" "$OUT/touch-host.c"

# with the limits of the kernel
{
	echo 'enum {'
	grep '^	BatCrit' "$OS/esp32s3/fns.h"
	echo '};'
	sed '/^#include/d' "$OS/reterminal-sticky/batcrit.c"
} > "$OUT/batcrit-host.c"

cd "$ROOT/scripts"
CC="${CC:-cc} -std=gnu11 -fms-extensions -O2 -g -w -fno-strict-aliasing -I $OUT -I . -I $OS/reterminal-sticky"
$CC -o "$OUT/test-sd" test-sd.c test-bus-lib.c
$CC -o "$OUT/test-i2c" test-i2c.c test-bus-lib.c \
	"$OUT/i2c-host.c" "$OUT/touch-host.c"
$CC -o "$OUT/test-batcrit" test-batcrit.c test-bus-lib.c
FAIL=0
"$OUT/test-batcrit" || FAIL=1
"$OUT/test-sd" || FAIL=1
"$OUT/test-i2c" || FAIL=1
exit $FAIL
