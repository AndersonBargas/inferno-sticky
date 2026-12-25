#!/bin/sh
# Run the Sticky's panel driver (os/reterminal-sticky/epd.c) on the host,
# against a model of the SSD1677 and a clock of its own, and break the
# panel on purpose: see scripts/test-epd.c.
#
#   ./scripts/test-epd.sh              # all the configurations
#   V=1 ./scripts/test-epd.sh          # with the driver's own log
#   EPDC=/tmp/old-epd.c ./scripts/test-epd.sh   # another version of it
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out/test-epd
EPDC=${EPDC:-$ROOT/inferno-os/os/reterminal-sticky/epd.c}
mkdir -p "$OUT"
rm -f "$OUT"/test*.log

# the driver as it is, with its register accesses sent to the model
sed -e '/^#include/d' \
	-e 's/\*(volatile ulong\*)(/*hostreg(/g' \
	-e 's/\*op \([=&]\)/*hostreg(SYSTIMER+STUNIT0_OP) \1/' \
	"$EPDC" > "$OUT/epd-host.c"
sed -e '/^#include/d' "$ROOT/inferno-os/os/reterminal-sticky/sleeppic.c" > "$OUT/sleeppic-host.c"
grep -q 'hostreg(SYSTIMER+STUNIT0_OP) =' "$OUT/epd-host.c" || {
	echo "test-epd: the register accesses of $EPDC changed; fix the sed above" >&2
	exit 1
}

# the release flags (.github/workflows/release.yml), and what is optional
# each run has its own clock: all of them at once
for conf in "" "-DEPDSPI=0"; do
	bin=$OUT/test$(echo "$conf" | tr -dc 'A-Z0-9')
	# shellcheck disable=SC2086
	${CC:-cc} -std=c11 -O2 -g -w -fno-strict-aliasing \
		-DEPDPARTIAL=1 -DBATGUARD=1 -DBATLOW=15 $conf \
		-I "$OUT" -I "$ROOT/inferno-os/os/reterminal-sticky" \
		-o "$bin" "$ROOT/scripts/test-epd.c"
	# with memory for only the first 0-3 buffers: the same in every one
	few=
	[ -n "$conf" ] || few="0 1 2 3"
	for scale in 1 2; do
		for mem in "" nodith $few; do
			# shellcheck disable=SC2086
			{ "$bin" $scale $mem; echo "exit $?"; } \
				> "$bin-$scale${mem:+-$mem}.log" 2>&1 &
		done
	done
done
wait
FAIL=0
for log in "$OUT"/test*.log; do
	echo "== $(basename "$log" .log)"
	grep -v '^exit 0' "$log" || true
	grep -q '^exit 0' "$log" || FAIL=1
done
# the driver's log is what the measures are made of: every record of it
# has to be readable by scripts/epdstats.py
V=1 "$OUT/test" 2 > "$OUT/driver.txt" 2>&1 || true
if python3 "$ROOT/scripts/epdstats.py" --strict "$OUT/driver.txt" > "$OUT/epdstats.txt"; then
	echo "== epdstats: $(sed -n 's/^target //p' "$OUT/epdstats.txt")"
else
	head -20 "$OUT/epdstats.txt"
	echo "test-epd: FAIL scripts/epdstats.py does not read the log of epd.c" >&2
	FAIL=1
fi
exit $FAIL
