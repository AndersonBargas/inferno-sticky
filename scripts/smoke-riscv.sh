#!/bin/sh
# Build the RV32 kernel for QEMU's `virt' machine and drive its shell.
#
#   RISCV=/path/bin/riscv32-esp-elf- ./scripts/smoke-riscv.sh
#
# Two kernels: one with 32 MB (IP stack, sysinit) and one with the memory
# the ESP32-S31 has without PSRAM (docs/riscv.md).  Needs a stock
# qemu-system-riscv32 (Debian: qemu-system-misc) and the interpreter
# headers (STEPS="limbo headers" scripts/build-all.sh).
# The logs go to out/smoke/qemu-rv32*.log.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
K=$ROOT/inferno-os/os/qemu-rv32
SMOKE=$ROOT/out/smoke
OUT=$ROOT/out/qemu-rv32
QEMU=${QEMU:-qemu-system-riscv32}
mkdir -p "$SMOKE" "$OUT"
command -v "$QEMU" >/dev/null || { echo "smoke: no $QEMU" >&2; exit 1; }

# build <name> [make arguments]
build() {
	n=$1
	shift
	make -C "$K" -j"$(getconf _NPROCESSORS_ONLN)" "$@" >"$SMOKE/$n-build.log" 2>&1 || {
		tail -30 "$SMOKE/$n-build.log" >&2
		exit 1
	}
	cp "$K/kernel.elf" "$OUT/$n.elf"
}

# boot <name> <seconds>: stdin lines go to the shell; a line `@n' waits n s
boot() {
	(
		sleep 4
		while read -r l; do
			case $l in
			@*)	sleep "${l#@}";;
			*)	printf '%s\n' "$l"; sleep 1;;
			esac
		done
	) | timeout "$2" "$QEMU" -M virt -m 256M -bios none -nographic \
		-monitor none -serial stdio -kernel "$OUT/$1.elf" \
		-device loader,file="$K/rootfs.img",addr=0x88000000,force-raw=on 2>&1 |
		tr -d '\r' >"$SMOKE/$1.log" || true
}

FAIL=0
expect() {
	# expect <log> <description> <extended regex>
	if grep -Eq "$3" "$SMOKE/$1.log"; then
		echo "smoke: ok   $1: $2"
	else
		echo "smoke: FAIL $1: $2 (/$3/)" >&2
		FAIL=1
	fi
}

make -C "$K" rootfs >/dev/null
build qemu-rv32-small POOLKB=375
build qemu-rv32

boot qemu-rv32 40 <<'EOF' &
echo smoke-ok
ls /dis/lib | wc -l
ps
sleeptest
@2
spawntest
floattest
@1
jitcheck
@3
cat /dis/sh.dis | gzip | gunzip | sha1sum
ssltest
@2
{ echo bind loopback /dev/null; echo add 127.0.0.1 255.0.0.0 } > /net/ipifc/clone
load std
styxlisten -A tcp!*!6667 export /
@1
mount -A tcp!127.0.0.1!6667 /n/remote
sum /n/remote/dis/sh.dis
sum /dis/sh.dis
@1
EOF
boot qemu-rv32-small 22 <<'EOF' &
echo smoke-ok
ps
date
ls /tmp
sleeptest
@2
echo end-ok
@1
EOF
wait

L=qemu-rv32
expect $L "boot reaches the Dis VM"	'Initial Dis: "/dis/sysinit.dis"'
expect $L "sysinit applies the settings" 'sysinit: /data/config applied'
expect $L "shell runs echo"		'^smoke-ok$'
expect $L "ls through a pipe"		'^ +[0-9]+$'
expect $L "ps"				' Ps\[\$Sys\]$'
expect $L "the clock keeps time"	'10x sleep\(100\) -> 1[0-9]{3} ms'
expect $L "spawn"			'^in the thread$'
expect $L "soft-float"			'checks, 0 failed$'
expect $L "Dis operations"		'^ok   quanta: '
expect $L "gzip pipeline"		"^$(sha1sum <"$ROOT/rootimg/dis/sh.dis" | cut -d' ' -f1)"
expect $L "TLS records"			'^ssltest: ok$'
# a command typed while the one before still runs is echoed at once, and the
# prompt then comes on the line of its output: take it off
sums=$(sed 's/^\(; \)*//' "$SMOKE/$L.log" | grep -E '^[0-9a-f]+ +[0-9]+ .*/dis/sh\.dis$' || true)
if [ "$(echo "$sums" | grep -c .)" = 2 ] &&
   [ "$(echo "$sums" | awk '{print $1, $2}' | sort -u | wc -l)" = 1 ]; then
	echo "smoke: ok   $L: 9P over TCP on the loopback"
else
	echo "smoke: FAIL $L: 9P over TCP on the loopback" >&2
	FAIL=1
fi
# known: the interpreter gives nil, not an exception, for a pointer at
# offset 0 of a nil reference (movp in libinterp/xec.c), on every machine
if grep '^FAIL' "$SMOKE/$L.log" | grep -v '^FAIL nil: '; then
	echo "smoke: FAIL $L: jitcheck" >&2
	FAIL=1
fi

L=qemu-rv32-small
expect $L "the shell is the init"	'Initial Dis: "/dis/sh.dis"'
expect $L "shell runs echo"		'^smoke-ok$'
expect $L "ps"				' Ps\[\$Sys\]$'
expect $L "the clock keeps time"	'10x sleep\(100\) -> 1[0-9]{3} ms'
expect $L "alive at the end"		'^end-ok$'

for L in qemu-rv32 qemu-rv32-small; do
	if grep -En 'panic|RISC-V exception|link typecheck|Broken' "$SMOKE/$L.log" >&2; then
		echo "smoke: FAIL $L: error lines in the log" >&2
		FAIL=1
	fi
done
[ "$FAIL" = 0 ] || { tail -n 40 "$SMOKE"/qemu-rv32.log "$SMOKE"/qemu-rv32-small.log >&2; exit 1; }
echo "smoke: riscv ok"
