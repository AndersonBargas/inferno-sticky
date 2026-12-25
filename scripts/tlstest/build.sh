#!/bin/sh
# out/tlstest/flash.bin: the Sticky with a shell on the UART, the
# emulated Ethernet card, a test root CA and vmfree.b, for run.py (needs
# scripts/env.sh and the limbo, boot loader and .dis of scripts/build-all.sh;
# never a release image).  The CA and the servers' keys are made here.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/out/tlstest
BOARD=reterminal-sticky
K=$ROOT/inferno-os/os/$BOARD
BOOT=${BOOTLOADER:-$ROOT/out/bootloader/bootloader/bootloader.bin}
test -f "$BOOT" || { echo "tlstest: no boot loader $BOOT (scripts/build-all.sh)" >&2; exit 1; }
LIMBO=${LIMBO:-$ROOT/out/host/limbo}
test -x "$LIMBO" || { echo "tlstest: no limbo $LIMBO (scripts/build-all.sh)" >&2; exit 1; }
mkdir -p "$OUT/pki"

(
	cd "$OUT/pki"
	openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
		-keyout ca.key -out ca.pem -days 3650 -subj "/CN=tlstest root" \
		-addext basicConstraints=critical,CA:TRUE
	leaf() {
		n=$1; shift
		openssl req -newkey "$@" -nodes -keyout "$n.key" -out "$n.csr" -subj "/CN=t.test"
		openssl x509 -req -in "$n.csr" -CA ca.pem -CAkey ca.key -CAcreateserial \
			-days 3650 -extfile san.ext -out "$n.pem"
	}
	echo 'subjectAltName=DNS:t.test' > san.ext
	leaf ec ec -pkeyopt ec_paramgen_curve:P-256
	leaf rsa rsa:2048
	head -c 100000 /dev/urandom > body

	# longer chains: sign NAME ISSUER EXTENSIONS SUBJECT
	sign() {
		openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-384 -nodes \
			-keyout "$1.key" -out "$1.csr" -subj "/CN=$4"
		openssl x509 -req -in "$1.csr" -CA "$2.pem" -CAkey "$2.key" -CAcreateserial \
			-days 3650 -extfile "$3" -out "$1.pem"
	}
	echo 'basicConstraints=critical,CA:TRUE' > ca.ext
	sign int1 ca ca.ext "tlstest int1"
	sign int2 int1 ca.ext "tlstest int2"
	sign deep int2 san.ext t.test
	sign forged int1 ca.ext "tlstest int2"		# int2's name, another key
	sign under ec san.ext t.test			# signed by a server's key
	cat deep.pem int2.pem int1.pem > twice.chain
	cat int1.pem int2.pem > mixed.chain
	cat int2.pem > short.chain
	cat forged.pem int1.pem > forged.chain
	cat ec.pem > notca.chain
	# two that sign each other
	sign x ca ca.ext "tlstest x"
	sign y x ca.ext "tlstest y"
	openssl x509 -req -in x.csr -CA y.pem -CAkey y.key -CAcreateserial \
		-days 3650 -extfile ca.ext -out x2.pem
	sign loop y san.ext t.test
	cat y.pem x2.pem > loop.chain
) 2>/dev/null

# rootimg/lib/cftunnel is ignored by git: test roots only
CA=$ROOT/rootimg/lib/cftunnel/test-ca.pem
mkdir -p "$(dirname "$CA")"
cp "$OUT/pki/ca.pem" "$CA"
"$LIMBO" -I "$ROOT/inferno-os/module" -o "$(dirname "$CA")/vmfree.dis" "$ROOT/scripts/tlstest/vmfree.b"
make -C "$K" clean >/dev/null 2>&1 || true
make -C "$K" rootfs
make -C "$K" image INITMOD=/dis/sh.dis QEMUETH=1
BOARD=$BOARD BOOTLOADER=$BOOT "$ROOT/scripts/mkflash.sh" \
	"$K/kernel.bin" "$OUT/flash.bin" "$K/rootfs.img"
# leave the tree as it was: no test files in the image tables
rm -f "$CA" "$(dirname "$CA")/vmfree.dis"
rmdir "$(dirname "$CA")" 2>/dev/null || true
make -C "$K" clean >/dev/null 2>&1 || true
make -C "$K" rootfs >/dev/null
