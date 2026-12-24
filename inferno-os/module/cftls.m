# The system's TLS 1.3 client (RFC 8446), and the handshake alone for
# QUIC (RFC 9001).  Suites TLS_CHACHA20_POLY1305_SHA256 (preferred; not
# over QUIC) and TLS_AES_128_GCM_SHA256, groups x25519 (preferred) and P-256.  Charon, the updater (lib/https, lib/sysupdate) and cftunnel
# share it; it lives in /dis/lib, in the base system, so the programs
# that use it can be optional.  init() takes the roots: CAFILE is the
# Cloudflare roots cloudflared carries (cftunnel); Charon and the updater
# pass the Mozilla list in /lib/tls/ca.pem.
Cftls: module
{
	PATH:	con "/dis/lib/cftls.dis";
	CAFILE:	con "/lib/cftunnel/ca.pem";

	# encryption levels (QUIC numbers its packet spaces the same way)
	Linitial, Lhandshake, Lapp: con iota;

	Keys: adt {
		secret:	array of byte;
		key:	array of byte;
		iv:	array of byte;
		hp:	array of byte;	# QUIC header protection
	};

	# A client handshake.  start() gives the ClientHello; recv() takes
	# handshake bytes the server sent at a level and returns what to
	# send (at Lhandshake: the client Finished) once there is any.
	# After the ServerHello, hsr/hsw hold the handshake keys; when done,
	# apr/apw the application keys, alpn and peertp what the server said.
	Hs: adt {
		name:	string;
		alpn:	list of string;
		tp:	array of byte;	# our QUIC transport parameters; nil: TLS over TCP
		quic:	int;
		priv:	array of byte;	# x25519; after the ServerHello, the shared secret
		p256priv:	array of byte;
		transcript:	array of byte;
		nt:	int;
		buf:	array of byte;	# partial handshake message
		state:	int;
		hs:	array of byte;	# handshake secret
		chs, shs:	array of byte;
		hsr, hsw:	ref Keys;
		apr, apw:	ref Keys;
		certs:	list of array of byte;
		thcert:	array of byte;	# transcript hash through Certificate
		done:	int;
		chosenalpn:	string;
		peertp:	array of byte;

		start:	fn(name: string, alpn: list of string, tp: array of byte): (ref Hs, array of byte);
		recv:	fn(h: self ref Hs, level: int, data: array of byte): (array of byte, string);
		addtranscript:	fn(h: self ref Hs, m: array of byte);
		msg:	fn(h: self ref Hs, typ: int, msg: array of byte): (array of byte, string);
		serverhello:	fn(h: self ref Hs, b: array of byte): string;
		encext:	fn(h: self ref Hs, b: array of byte): string;
		certificate:	fn(h: self ref Hs, b: array of byte): string;
		certverify:	fn(h: self ref Hs, b: array of byte): string;
	};

	init:	fn(cafile: string): string;	# nil: CAFILE

	# TLS over a connection: the fd returned carries the plaintext
	client:	fn(fd: ref Sys->FD, servername: string, alpn: list of string): (ref Sys->FD, string);

	# key derivation, for QUIC
	hkdfextract:	fn(salt, ikm: array of byte): array of byte;
	hkdfexpandlabel:	fn(secret: array of byte, label: string, ctx: array of byte, n: int): array of byte;
	keys:	fn(secret: array of byte, quic: int): ref Keys;
	sha256:	fn(a: array of byte): array of byte;

	# AEAD: AES-128-GCM, or ChaCha20-Poly1305 for a 32-byte key, with the TLS 1.3 nonce (iv xor sequence number)
	seal:	fn(k: ref Keys, seq: big, aad, pt: array of byte): array of byte;
	open:	fn(k: ref Keys, seq: big, aad, ct: array of byte): array of byte;
	# one AES block, for QUIC header protection
	aesblock:	fn(key, b: array of byte): array of byte;
};
