#!/bin/sh
# Run a flash image in the Espressif QEMU (esp32s3 machine).
#
#   ./scripts/runqemu.sh /tmp/flash.bin        # keeps running (Ctrl-A x to quit)
#   ./scripts/runqemu.sh /tmp/flash.bin 10     # stops after 10 s
#
# stdin is forwarded to the guest UART, so the shell can be tested:
#   (sleep 8; echo 'echo ok') | ./scripts/runqemu.sh /tmp/flash.bin 20
#
# PSRAM: by default QEMU boots with 8 MB of octal PSRAM (-m 8M; the -m size is
# the PSRAM size in this machine -- see esp32s3_machine_init_psram in QEMU)
# and with the TIMG WDT disabled, otherwise a guest hang resets the machine.
# PSRAM=0 disables PSRAM, to test the DRAM fallback:
#   PSRAM=0 ./scripts/runqemu.sh /tmp/flash.bin 20
#
# NET=1 plugs in QEMU's open_eth card on a user-mode (slirp) network, for an
# image built with `make image QEMUETH=1' (docs/network.md).  Host port 5641
# is forwarded to the guest's 564 (9P), so `listen ... {export /}' inside is
# reachable from the host at 127.0.0.1:5641:
#   NET=1 ./scripts/runqemu.sh out/flash-inferno-rootfs.bin
# NET=tap puts the card on a host tap interface instead (TAP=tap0 by
# default, created beforehand: see docs/mdns.md).  slirp carries no
# multicast; a tap link does, which is what mDNS needs:
#   NET=tap ./scripts/runqemu.sh out/flash-inferno-rootfs.bin
# Two guests on one bridge need different MACs: MAC=52:54:00:12:34:57.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=$1
SECS=$2
Q=${QEMU:-$(echo "${IDF_TOOLS_PATH:-$ROOT/.espressif}"/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa)}

PSRAM=${PSRAM:-8}
# ICOUNT=n: deterministic virtual clock, one guest instruction = 2^n ns
# (ICOUNT=2 is ~250 MIPS, close to the S3 at 240 MHz with CPI ~1).  The
# times the guest measures then count Xtensa instructions instead of the
# host's wall clock, so A/B runs give the same number every time (no
# cache or PSRAM latency is modelled).  Much slower to run.
IC=
if [ -n "$ICOUNT" ]; then
	IC="-icount shift=$ICOUNT,sleep=off"
fi
NIC=
if [ "$NET" = tap ]; then
	NIC="-nic tap,model=open_eth,ifname=${TAP:-tap0},script=no,downscript=no${MAC:+,mac=$MAC}"
elif [ -n "$NET" ] && [ "$NET" != 0 ]; then
	NIC="-nic user,model=open_eth,hostfwd=tcp:127.0.0.1:5641-:564${HOSTFWD:+,hostfwd=$HOSTFWD}"
fi

test -f "$IMG" || { echo "uso: $0 <imagem.bin> [segundos]" >&2; exit 1; }

if [ -n "$SECS" ]; then
	# after exec, $$ is the QEMU pid
	( sleep "$SECS"; kill -TERM $$ 2>/dev/null ) &
fi

# exec (not "&") so QEMU inherits stdin: with "cmd &" in a script,
# stdin becomes /dev/null and the guest shell never receives keys.
if [ "$PSRAM" != 0 ]; then
	exec "$Q" -nographic -machine esp32s3 -m "${PSRAM}M" $IC $NIC \
		-drive "file=$IMG,if=mtd,format=raw" \
		-global driver=ssi_psram,property=is_octal,value=true \
		-global driver=timer.esp32s3.timg,property=wdt_disable,value=true
fi
exec "$Q" -nographic -machine esp32s3 $IC $NIC \
	-drive "file=$IMG,if=mtd,format=raw" \
	-global driver=timer.esp32s3.timg,property=wdt_disable,value=true
