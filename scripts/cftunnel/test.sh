#!/bin/bash
# Test cftunnel in QEMU against a mock Cloudflare edge.
#
#   ./scripts/cftunnel/test.sh            # h2 (plain), h2 over TLS 1.3, QUIC
#   ./scripts/cftunnel/test.sh quic       # one mode: plain, tls, quic, quick
#                                         # or wm (quick: no token, a quick
#                                         # tunnel serving inferno_shell; wm:
#                                         # the image boots the window system
#                                         # and the edge drives inferno_wm)
#   TESTS=hello,cfg ./scripts/cftunnel/test.sh tls
#
# The mock edge (scripts/cftunnel/mockedge) is cloudflared's own RPC code
# playing the edge: it builds inside a cloudflared checkout ($CLOUDFLARED,
# cloned to /tmp/cloudflared if absent).  It makes a test root CA, which goes
# into the image as /lib/cftunnel/test-ca.pem (not versioned), so the image is
# rebuilt here: build-dis, make rootfs, make image QEMUETH=1, mkflash; at the
# end the test root is taken out and the root FS tables made again.
#
# Inside QEMU the guest reaches the host as 10.0.2.2; the edge listens on
# 127.0.0.1:7844 (TCP and UDP), the echo origin on 127.0.0.1:8080, and the
# guest runs `listen tcp!*!2222 {cat}' as the TCP origin for the ws/tcp tests.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd)
H=$R/scripts/cftunnel
CFD=${CLOUDFLARED:-/tmp/cloudflared}
CFDREV=a7753e7d3d132c5d93987ed7cd021189edfce97f
MOCK=$CFD/mockedge.bin
CA=/tmp/cftunnel-mockca.pem
MODES=${1:-plain tls quic quick wm}
# the QEMU with this repository's patches (qemu/build.sh), when built
[ -z "$QEMU" ] && [ -x "$R/qemu/build/bin/qemu-system-xtensa" ] && export QEMU=$R/qemu/build/bin/qemu-system-xtensa
TESTS=${TESTS:-hello,cfg,http,ws,tcp}
SECS=${SECS:-60}

# the mock edge
if [ ! -d "$CFD" ]; then
	git clone -q https://github.com/cloudflare/cloudflared "$CFD"
	git -C "$CFD" checkout -q $CFDREV
fi
mkdir -p "$CFD/cmd/mockedge"
cp "$H/mockedge/main.go" "$CFD/cmd/mockedge/main.go"
(cd "$CFD" && go build -o "$MOCK" ./cmd/mockedge)

# its root CA (made once, kept with its key beside it) into the image
"$MOCK" -tls -ca $CA -l 127.0.0.1:0 >/dev/null 2>&1 & p=$!; sleep 1; kill $p 2>/dev/null || true
# cftunnel is a package now (apps/cftunnel), not part of the image: build
# it and put its files in the image for this test, where the shell finds
# them in /dis
LIMBO=${LIMBO:-limbo} python3 "$R/scripts/mkapps.py" cftunnel -o /tmp/cftunnel-pkg >/dev/null
PKG=/tmp/cftunnel-pkg/files
rm -rf "$PKG"; mkdir -p "$PKG" "$R/rootimg/lib/cftunnel" "$R/rootimg/dis/cftunnel"
tar xf /tmp/cftunnel-pkg/app-cftunnel.tar -C "$PKG"
cp "$PKG/dis/cftunnel.dis" "$R/rootimg/dis/cftunnel.dis"
cp "$PKG"/dis/cftunnel/*.dis "$R/rootimg/dis/cftunnel/"
cp "$PKG/dis/lib/capnp.dis" "$R/rootimg/dis/lib/capnp.dis"
cp "$PKG/ca.pem" "$R/rootimg/lib/cftunnel/ca.pem"
cp $CA "$R/rootimg/lib/cftunnel/test-ca.pem"
(cd "$R/inferno-os/os/reterminal-sticky" && make rootfs >/dev/null && make image INITMOD=/dis/sh.dis QEMUETH=1 >/dev/null)
(cd "$R" && ./scripts/mkflash.sh >/dev/null 2>&1)

fail=0
for mode in $MODES; do
	case $mode in
	plain)	EO=; CO="-n";;
	tls)	EO=-tls; CO="-C /lib/cftunnel/test-ca.pem";;
	quic)	EO=-quic; CO="-p quic -C /lib/cftunnel/test-ca.pem";;
	quick)	EO="-quic -quick 127.0.0.1:7443"; CO="-C /lib/cftunnel/test-ca.pem -q tcp!10.0.2.2!7443 -P /tmp/pw";;
	wm)	;;
	*)	echo "unknown mode $mode"; exit 2;;
	esac
	TOK=$("$MOCK" -token)
	if [ $mode = wm ]; then
		# the window system has to be up: the stock init, a shell window
		# opened from the start menu, cftunnel typed into it
		(cd "$R/inferno-os/os/reterminal-sticky" && make image QEMUETH=1 >/dev/null)
		(cd "$R" && ./scripts/mkflash.sh >/dev/null 2>&1)
		"$MOCK" -quic -ca $CA -t wm >/tmp/cftunnel-edge.log 2>&1 & edge=$!
		python3 "$R/scripts/qemu-session.py" --img "$R/out/flash-inferno-rootfs.bin" --net \
			--log /tmp/cftunnel-qemu.log --clicks "30:15,224;33:25,70" \
			--sendat 45 "cftunnel -v -p quic -C /lib/cftunnel/test-ca.pem -e tcp!10.0.2.2!7844 -c 1 -t '$TOK' inferno_wm &" \
			--shotat 100 --shot /tmp/cftunnel-wm.png >/dev/null 2>&1 || true
		kill $edge 2>/dev/null || true
		wait $edge 2>/dev/null || true
		echo "== wm"
		grep "TEST" /tmp/cftunnel-edge.log | sed 's/^[0-9/]* [0-9:]* //' || true
		grep -q "TEST wm: PASS" /tmp/cftunnel-edge.log || { fail=1; echo "(failed; logs in /tmp/cftunnel-{edge,qemu}.log)"; }
		continue
	fi
	T=$TESTS
	ARGS="-c 1 -t '$TOK' hello_world"
	if [ $mode = quick ]; then
		T=shell
		ARGS=inferno_shell
	fi
	python3 "$H/echoserver.py" 2>/tmp/cftunnel-echo.log & echo=$!
	"$MOCK" $EO -ca $CA -t "$T" -tcp 127.0.0.1:2222 >/tmp/cftunnel-edge.log 2>&1 & edge=$!
	( sleep 12; echo 'echo bind ether /net/ether0 > /net/ipifc/clone'; sleep 1; echo 'ip/dhcp /net/ipifc/0'; sleep 6
	  echo 'echo bind loopback /dev/null > /net/ipifc/clone'; sleep 1; echo 'echo add 127.0.0.1 255.0.0.0 > /net/ipifc/1/ctl'; sleep 1
	  echo 'listen -A tcp!*!2222 {cat} &'; sleep 1; echo 'echo test-password-123 > /tmp/pw'; sleep 1
	  echo "cftunnel -v $CO -e tcp!10.0.2.2!7844 $ARGS &"; sleep $SECS
	) | NET=1 timeout $((SECS + 25)) "$R/scripts/runqemu.sh" "$R/out/flash-inferno-rootfs.bin" $((SECS + 20)) >/tmp/cftunnel-qemu.log 2>&1 || true
	kill $edge $echo 2>/dev/null || true
	wait $edge $echo 2>/dev/null || true
	echo "== $mode"
	grep "TEST" /tmp/cftunnel-edge.log | sed 's/^[0-9/]* [0-9:]* //' || true
	n=$(echo "$T" | tr ',' '\n' | wc -l)
	p=$(grep -c "TEST .*: PASS" /tmp/cftunnel-edge.log || true)
	[ "$p" = "$n" ] || { fail=1; echo "($p of $n passed; logs in /tmp/cftunnel-{edge,qemu}.log)"; }
done
# leave the tree as it was: no test root in the image tables
rm -rf "$R/rootimg/lib/cftunnel" "$R/rootimg/dis/cftunnel" "$R/rootimg/dis/cftunnel.dis" "$R/rootimg/dis/lib/capnp.dis"
(cd "$R/inferno-os/os/reterminal-sticky" && make rootfs >/dev/null 2>&1)
exit $fail
