implement Cftls;

# A TLS 1.3 client (RFC 8446) cut to what this system needs:
# TLS_CHACHA20_POLY1305_SHA256, with TLS_AES_128_GCM_SHA256 for a server
# that takes no other, over x25519 or P-256, the server authenticated by ECDSA
# (P-256, P-384) or RSA (PSS, PKCS #1) with a chain that ends at a root
# of CAFILE.  The handshake (Hs) is shared with QUIC, which carries it in
# CRYPTO frames instead of records (RFC 9001).

include "sys.m";
	sys: Sys;
include "keyring.m";
	keyring: Keyring;
	IPint, DigestState: import keyring;
include "daytime.m";
	daytime: Daytime;
include "encoding.m";
	base64: Encoding;
include "cftls.m";

# handshake message types
HTclienthello: con 1;
HTserverhello: con 2;
HTnewsession: con 4;
HTencext: con 8;
HTcert: con 11;
HTcertreq: con 13;
HTcertverify: con 15;
HTfinished: con 20;
HTkeyupdate: con 24;

# record types
RTccs: con 20;
RTalert: con 21;
RThandshake: con 22;
RTapp: con 23;

# Hs.state
Swaitsh, Swaitee, Swaitcert, Swaitcv, Swaitfin, Sdone: con iota;

MAXREC: con 16384;

# cipher suites.  ChaCha20 is offered first: no AES instructions here, and
# in software it costs a fraction of AES-GCM (docs/tls.md).
CCPOLY: con 16r1303;	# TLS_CHACHA20_POLY1305_SHA256
AESGCM: con 16r1301;	# TLS_AES_128_GCM_SHA256

# groups
X25519: con 16r001D;
P256: con 16r0017;

# the second argument of keys(): whose labels, and so which cipher.  A key
# of CCKEY bytes is ChaCha20's, one of 16 AES-128's: Keys carries no suite,
# because the cftunnel package is linked against that adt.
Ktls, Kquic, Kccpoly: con iota;
CCKEY: con 32;

HTmsghash: con 254;	# stands for the first ClientHello after a HelloRetryRequest
HRRRANDOM := array[] of {
	byte 16rCF, byte 16r21, byte 16rAD, byte 16r74, byte 16rE5, byte 16r9A, byte 16r61, byte 16r11,
	byte 16rBE, byte 16r1D, byte 16r8C, byte 16r02, byte 16r1E, byte 16r65, byte 16rB8, byte 16r91,
	byte 16rC2, byte 16rA2, byte 16r11, byte 16r16, byte 16r7A, byte 16rBB, byte 16r8C, byte 16r5E,
	byte 16r07, byte 16r9E, byte 16r09, byte 16rE2, byte 16rC8, byte 16rA8, byte 16r33, byte 16r9C,
};

Cert: adt {
	der:	array of byte;
	tbs:	array of byte;
	sigalg:	array of byte;	# OID content
	sig:	array of byte;	# BIT STRING content, unused-bits byte dropped
	issuer:	array of byte;	# DER of the Name
	subject:	array of byte;
	spkialg:	array of byte;	# OID
	spkiparam:	array of byte;	# curve OID, or nil
	spkikey:	array of byte;	# BIT STRING content
	notafter:	int;	# seconds since the epoch; 0 if unknown
	names:	list of string;	# dNSName of subjectAltName
	isca:	int;
};

cafile: string;	# the trusted roots, PEM
roots: list of ref Cert;	# those of them met so far: see findroots

inited := 0;

init(file: string): string
{
	if(inited)
		return nil;
	sys = load Sys Sys->PATH;
	keyring = load Keyring Keyring->PATH;
	daytime = load Daytime Daytime->PATH;
	base64 = load Encoding Encoding->BASE64PATH;
	if(keyring == nil || daytime == nil || base64 == nil)
		return sys->sprint("cftls: cannot load a module: %r");
	cafile = file;
	if(cafile == nil)
		cafile = CAFILE;
	if((err := findroots(nil)) != nil)
		return err;
	inited = 1;
	return nil;
}

#
# hashes and key derivation
#

sha256(a: array of byte): array of byte
{
	d := array[Keyring->SHA256dlen] of byte;
	keyring->sha256(a, len a, d, nil);
	return d;
}

sha384(a: array of byte): array of byte
{
	d := array[Keyring->SHA384dlen] of byte;
	keyring->sha384(a, len a, d, nil);
	return d;
}

cat(a, b: array of byte): array of byte
{
	c := array[len a + len b] of byte;
	c[0:] = a;
	c[len a:] = b;
	return c;
}

hmac(key, msg: array of byte): array of byte
{
	if(len key > 64)
		key = sha256(key);
	ipad := array[64] of {* => byte 16r36};
	opad := array[64] of {* => byte 16r5C};
	for(i := 0; i < len key; i++){
		ipad[i] ^= key[i];
		opad[i] ^= key[i];
	}
	return sha256(cat(opad, sha256(cat(ipad, msg))));
}

hkdfextract(salt, ikm: array of byte): array of byte
{
	if(salt == nil)
		salt = array[32] of {* => byte 0};
	return hmac(salt, ikm);
}

hkdfexpand(prk, info: array of byte, n: int): array of byte
{
	out := array[n] of byte;
	t: array of byte;
	o := 0;
	for(i := 1; o < n; i++){
		m := array[len t + len info + 1] of byte;
		m[0:] = t;
		m[len t:] = info;
		m[len m - 1] = byte i;
		t = hmac(prk, m);
		k := len t;
		if(k > n - o)
			k = n - o;
		out[o:] = t[0:k];
		o += k;
	}
	return out;
}

hkdfexpandlabel(secret: array of byte, label: string, ctx: array of byte, n: int): array of byte
{
	l := array of byte ("tls13 " + label);
	info := array[4 + len l + len ctx] of byte;
	info[0] = byte (n>>8);
	info[1] = byte n;
	info[2] = byte len l;
	info[3:] = l;
	info[3+len l] = byte len ctx;
	info[4+len l:] = ctx;
	return hkdfexpand(secret, info, n);
}

derive(secret: array of byte, label: string, transcript: array of byte): array of byte
{
	return hkdfexpandlabel(secret, label, sha256(transcript), 32);
}

keys(secret: array of byte, kind: int): ref Keys
{
	case kind {
	Kquic =>
		return ref Keys(secret, hkdfexpandlabel(secret, "quic key", nil, 16),
			hkdfexpandlabel(secret, "quic iv", nil, 12),
			hkdfexpandlabel(secret, "quic hp", nil, 16));
	Kccpoly =>
		return ref Keys(secret, hkdfexpandlabel(secret, "key", nil, CCKEY),
			hkdfexpandlabel(secret, "iv", nil, 12), nil);
	}
	return ref Keys(secret, hkdfexpandlabel(secret, "key", nil, 16),
		hkdfexpandlabel(secret, "iv", nil, 12), nil);
}

# the kind of keys that follow k (a KeyUpdate, the application's)
kindof(k: ref Keys): int
{
	if(len k.key == CCKEY)
		return Kccpoly;
	if(k.hp != nil)
		return Kquic;
	return Ktls;
}

nonce(k: ref Keys, seq: big): array of byte
{
	n := array[12] of byte;
	n[0:] = k.iv;
	for(i := 0; i < 8; i++)
		n[11-i] ^= byte (seq >> (8*i));
	return n;
}

seal(k: ref Keys, seq: big, aad, pt: array of byte): array of byte
{
	ct, tag: array of byte;
	if(len k.key == CCKEY)
		(ct, tag) = keyring->ccpolyencrypt(k.key, nonce(k, seq), pt, aad);
	else
		(ct, tag) = keyring->aesgcmencrypt(keyring->aesgcmsetup(k.key, nonce(k, seq)), pt, aad);
	if(ct == nil && len pt > 0 || tag == nil)
		return nil;
	return cat(ct, tag);
}

open(k: ref Keys, seq: big, aad, ct: array of byte): array of byte
{
	n := len ct - 16;
	if(n < 0)
		return nil;
	if(len k.key == CCKEY)
		return keyring->ccpolydecrypt(k.key, nonce(k, seq), ct[0:n], aad, ct[n:]);
	if(n == 0){
		# an empty plaintext: the tag alone (aesgcmdecrypt wants data)
		(nil, tag) := keyring->aesgcmencrypt(keyring->aesgcmsetup(k.key, nonce(k, seq)), array[0] of byte, aad);
		if(tag == nil || !eq(tag, ct))
			return nil;
		return array[0] of byte;
	}
	return keyring->aesgcmdecrypt(keyring->aesgcmsetup(k.key, nonce(k, seq)), ct[0:n], aad, ct[n:]);
}

aesblock(key, b: array of byte): array of byte
{
	# CBC with a zero IV over one block is ECB
	s := keyring->aessetup(key, array[16] of {* => byte 0});
	o := array[16] of byte;
	o[0:] = b[0:16];
	keyring->aescbc(s, o, 16, Keyring->Encrypt);
	return o;
}

eq(a, b: array of byte): int
{
	if(len a != len b)
		return 0;
	d := 0;
	for(i := 0; i < len a; i++)
		d |= int a[i] ^ int b[i];
	return d == 0;
}

#
# building the ClientHello
#

Buf: adt {
	a:	array of byte;
	n:	int;

	new:	fn(): ref Buf;
	u8:	fn(b: self ref Buf, v: int);
	u16:	fn(b: self ref Buf, v: int);
	u24:	fn(b: self ref Buf, v: int);
	put:	fn(b: self ref Buf, d: array of byte);
	bytes:	fn(b: self ref Buf): array of byte;
	mark:	fn(b: self ref Buf, n: int): int;	# reserve an n-byte length, return its offset
	fill:	fn(b: self ref Buf, m, n: int);		# set it to the bytes since
};

Buf.new(): ref Buf
{
	return ref Buf(array[512] of byte, 0);
}

Buf.put(b: self ref Buf, d: array of byte)
{
	if(b.n + len d > len b.a){
		na := array[2*(b.n + len d)] of byte;
		na[0:] = b.a[0:b.n];
		b.a = na;
	}
	b.a[b.n:] = d;
	b.n += len d;
}

Buf.u8(b: self ref Buf, v: int)
{
	b.put(array[] of {byte v});
}

Buf.u16(b: self ref Buf, v: int)
{
	b.put(array[] of {byte (v>>8), byte v});
}

Buf.u24(b: self ref Buf, v: int)
{
	b.put(array[] of {byte (v>>16), byte (v>>8), byte v});
}

Buf.bytes(b: self ref Buf): array of byte
{
	return b.a[0:b.n];
}

Buf.mark(b: self ref Buf, n: int): int
{
	m := b.n;
	b.put(array[n] of {* => byte 0});
	return m;
}

Buf.fill(b: self ref Buf, m, n: int)
{
	v := b.n - m - n;
	for(i := 0; i < n; i++)
		b.a[m+i] = byte (v >> (8*(n-1-i)));
}

random(n: int): array of byte
{
	b := array[n] of byte;
	fd := sys->open("/dev/random", Sys->OREAD);
	if(fd == nil || sys->read(fd, b, n) != n)
		raise "fail:no /dev/random";
	return b;
}

Hs.start(name: string, alpn: list of string, tp: array of byte): (ref Hs, array of byte)
{
	quic := tp != nil;
	h := ref Hs(name, alpn, tp, quic, random(32), nil, array[4096] of byte, 0, nil, Swaitsh,
		nil, nil, nil, nil, nil, nil, nil, nil, nil, 0, nil, nil);
	b := Buf.new();
	b.u8(HTclienthello);
	m := b.mark(3);
	b.u16(16r0303);
	b.put(random(32));
	if(quic)
		b.u8(0);	# QUIC: no legacy session id (RFC 9001 8.4)
	else{
		b.u8(32);
		b.put(random(32));
	}
	if(quic){
		# the header protection of quic.b is AES's
		b.u16(2);
		b.u16(AESGCM);
	}else{
		b.u16(4);
		b.u16(CCPOLY);
		b.u16(AESGCM);
	}
	b.u8(1);
	b.u8(0);
	e := b.mark(2);

	# server_name
	b.u16(0);
	m1 := b.mark(2);
	m2 := b.mark(2);
	b.u8(0);
	nb := array of byte name;
	b.u16(len nb);
	b.put(nb);
	b.fill(m2, 2);
	b.fill(m1, 2);

	# supported_groups: x25519 first, a quarter of the work of P-256 here.
	# The tunnel edge takes what cloudflared offers (X25519MLKEM768,
	# P-256), not x25519: over QUIC, which only talks to it, P-256 leads.
	b.u16(10); b.u16(6); b.u16(4);
	if(quic){
		b.u16(P256); b.u16(X25519);
	}else{
		b.u16(X25519); b.u16(P256);
	}

	# signature_algorithms
	sa := array[] of {16r0403, 16r0503, 16r0804, 16r0805, 16r0401, 16r0501};
	b.u16(13);
	b.u16(2 + 2*len sa);
	b.u16(2*len sa);
	for(i := 0; i < len sa; i++)
		b.u16(sa[i]);

	# supported_versions: TLS 1.3
	b.u16(43); b.u16(3); b.u8(2); b.u16(16r0304);

	# key_share: x25519 alone.  A P-256 key costs four times as much to
	# make, so only a server that asks for one, with a
	# HelloRetryRequest, gets it (retry), a round trip later.  QUIC
	# sends both and never retries.
	xshare := share(X25519, keyring->x25519_base(h.priv));
	b.u16(51);
	m1 = b.mark(2);
	m2 = b.mark(2);
	if(quic)
		b.put(p256share(h));
	b.put(xshare);
	b.fill(m2, 2);
	b.fill(m1, 2);

	# ALPN
	if(alpn != nil){
		b.u16(16);
		m1 = b.mark(2);
		m2 = b.mark(2);
		for(l := alpn; l != nil; l = tl l){
			p := array of byte hd l;
			b.u8(len p);
			b.put(p);
		}
		b.fill(m2, 2);
		b.fill(m1, 2);
	}

	# QUIC transport parameters
	if(quic){
		b.u16(16r39);
		b.u16(len tp);
		b.put(tp);
	}
	b.fill(e, 2);
	b.fill(m, 3);
	ch := b.bytes();
	h.addtranscript(ch);
	return (h, ch);
}

# a KeyShareEntry
share(group: int, pub: array of byte): array of byte
{
	b := Buf.new();
	b.u16(group);
	b.u16(len pub);
	b.put(pub);
	return b.bytes();
}

p256share(h: ref Hs): array of byte
{
	(priv, pt) := keyring->p256_keygen();
	h.p256priv = priv;
	return share(P256, keyring->p256_point_bytes(pt));
}

# A HelloRetryRequest (RFC 8446 4.1.4): the server took none of our key
# shares, or sends a cookie to see again.  The answer is the first
# ClientHello with the share it asks for and that cookie.
retry(h: ref Hs, msg: array of byte): (array of byte, string)
{
	ch := h.transcript[0:h.nt];
	if(int ch[0] == HTmsghash)
		return (nil, "tls: a second HelloRetryRequest");
	(suite, exts, err) := hello(msg[4:]);
	if(err != nil)
		return (nil, err);
	if(suite != CCPOLY && suite != AESGCM)
		return (nil, sys->sprint("tls: server chose suite %04ux", suite));
	cookie: array of byte;
	group := -1;
	version := 0;
	for(; exts != nil; exts = tl exts){
		(t, d) := hd exts;
		case t {
		43 =>
			if(len d == 2)
				version = g16(d, 0);
		44 =>
			cookie = d;
		51 =>
			if(len d == 2)
				group = g16(d, 0);
		}
	}
	if(version != 16r0304)
		return (nil, "tls: server does not speak TLS 1.3");
	# x25519 was in the first one: P-256 is the only other we have.  A
	# server may also want just its cookie back, with the same shares.
	if(group != P256 && (group >= 0 || cookie == nil))
		return (nil, sys->sprint("tls: HelloRetryRequest for group %.4ux", group & 16rFFFF));

	# everything before the extensions stays: type and length, version,
	# random, session id, suites, compression
	o := 4 + 2 + 32;
	o += 1 + int ch[o];
	o += 2 + g16(ch, o);
	o += 1 + int ch[o];
	b := Buf.new();
	b.put(ch[0:o]);
	e := b.mark(2);
	for(o += 2; o < len ch; ){
		n := 4 + g16(ch, o+2);
		if(g16(ch, o) == 51 && group == P256){
			b.u16(51);
			m1 := b.mark(2);
			m2 := b.mark(2);
			b.put(p256share(h));
			b.fill(m2, 2);
			b.fill(m1, 2);
		}else
			b.put(ch[o:o+n]);
		o += n;
	}
	if(cookie != nil){
		b.u16(44);
		b.u16(len cookie);
		b.put(cookie);
	}
	b.fill(e, 2);
	nch := b.bytes();
	n := len nch - 4;
	nch[1] = byte (n>>16);
	nch[2] = byte (n>>8);
	nch[3] = byte n;

	# the first ClientHello enters the transcript as its hash (4.4.1)
	d := sha256(ch);
	h.nt = 0;
	h.addtranscript(array[] of {byte HTmsghash, byte 0, byte 0, byte len d});
	h.addtranscript(d);
	h.addtranscript(msg);
	h.addtranscript(nch);
	return (nch, nil);
}

# where the HelloRetryRequest is in the transcript after retry()
HRROFF: con 4 + Keyring->SHA256dlen;

Hs.addtranscript(h: self ref Hs, m: array of byte)
{
	if(h.nt + len m > len h.transcript){
		nt := array[2*(h.nt + len m)] of byte;
		nt[0:] = h.transcript[0:h.nt];
		h.transcript = nt;
	}
	h.transcript[h.nt:] = m;
	h.nt += len m;
}

g16(a: array of byte, o: int): int
{
	return (int a[o]<<8) | int a[o+1];
}

g24(a: array of byte, o: int): int
{
	return (int a[o]<<16) | (int a[o+1]<<8) | int a[o+2];
}

# handshake bytes from the server; returns what we must send, if anything
Hs.recv(h: self ref Hs, nil: int, data: array of byte): (array of byte, string)
{
	h.buf = cat(h.buf, data);
	out: array of byte;
	while(len h.buf >= 4){
		n := g24(h.buf, 1);
		if(n > 65536)
			return (nil, "tls: handshake message too large");
		if(len h.buf < 4+n)
			break;
		msg := h.buf[0:4+n];
		h.buf = h.buf[4+n:];
		(o, err) := h.msg(int msg[0], msg);
		if(err != nil)
			return (nil, err);
		if(o != nil)
			out = cat(out, o);
	}
	return (out, nil);
}

Hs.msg(h: self ref Hs, typ: int, msg: array of byte): (array of byte, string)
{
	body := msg[4:];
	case h.state {
	Swaitsh =>
		if(typ != HTserverhello)
			return (nil, sys->sprint("tls: expected ServerHello, got %d", typ));
		if(len body >= 34 && eq(body[2:34], HRRRANDOM)){
			if(h.quic)
				return (nil, "tls: HelloRetryRequest (the server wants another group)");
			return retry(h, msg);
		}
		err := h.serverhello(body);
		if(err != nil)
			return (nil, err);
		h.addtranscript(msg);
		ecdhe := h.priv;	# replaced in serverhello
		h.priv = nil;
		early := hkdfextract(nil, array[32] of {* => byte 0});
		der := derive(early, "derived", nil);
		h.hs = hkdfextract(der, ecdhe);
		t := h.transcript[0:h.nt];
		h.chs = derive(h.hs, "c hs traffic", t);
		h.shs = derive(h.hs, "s hs traffic", t);
		kind := Ktls;
		if(h.quic)
			kind = Kquic;
		else if(suiteof(body) == CCPOLY)
			kind = Kccpoly;
		h.hsr = keys(h.shs, kind);
		h.hsw = keys(h.chs, kind);
		h.state = Swaitee;
	Swaitee =>
		if(typ != HTencext)
			return (nil, sys->sprint("tls: expected EncryptedExtensions, got %d", typ));
		err := h.encext(body);
		if(err != nil)
			return (nil, err);
		h.addtranscript(msg);
		h.state = Swaitcert;
	Swaitcert =>
		if(typ == HTcertreq)
			return (nil, "tls: the server asks for a client certificate");
		if(typ != HTcert)
			return (nil, sys->sprint("tls: expected Certificate, got %d", typ));
		err := h.certificate(body);
		if(err != nil)
			return (nil, err);
		h.addtranscript(msg);
		h.thcert = h.transcript[0:h.nt];
		h.state = Swaitcv;
	Swaitcv =>
		if(typ != HTcertverify)
			return (nil, sys->sprint("tls: expected CertificateVerify, got %d", typ));
		err := h.certverify(body);
		if(err != nil)
			return (nil, err);
		h.addtranscript(msg);
		h.state = Swaitfin;
	Swaitfin =>
		if(typ != HTfinished)
			return (nil, sys->sprint("tls: expected Finished, got %d", typ));
		fk := hkdfexpandlabel(h.shs, "finished", nil, 32);
		if(!eq(hmac(fk, sha256(h.transcript[0:h.nt])), body))
			return (nil, "tls: bad server Finished");
		h.addtranscript(msg);
		t := h.transcript[0:h.nt];
		der := derive(h.hs, "derived", nil);
		master := hkdfextract(der, array[32] of {* => byte 0});
		h.apr = keys(derive(master, "s ap traffic", t), kindof(h.hsr));
		h.apw = keys(derive(master, "c ap traffic", t), kindof(h.hsw));
		ck := hkdfexpandlabel(h.chs, "finished", nil, 32);
		vd := hmac(ck, sha256(t));
		fin := array[4 + len vd] of byte;
		fin[0] = byte HTfinished;
		fin[1] = byte 0;
		fin[2] = byte 0;
		fin[3] = byte len vd;
		fin[4:] = vd;
		h.addtranscript(fin);
		h.state = Sdone;
		h.done = 1;
		h.hs = nil;
		return (fin, nil);
	Sdone =>
		# post-handshake: tickets are of no use to us; a KeyUpdate is
		# the record layer's
		;
	}
	return (nil, nil);
}

# the suite of a ServerHello hello() has taken
suiteof(b: array of byte): int
{
	return g16(b, 35 + int b[34]);
}

# the body of a ServerHello or HelloRetryRequest: its suite and extensions
hello(b: array of byte): (int, list of (int, array of byte), string)
{
	if(len b < 2+32+1)
		return (0, nil, "tls: short ServerHello");
	o := 35 + int b[34];
	if(o+3 > len b)
		return (0, nil, "tls: short ServerHello");
	suite := g16(b, o);
	o += 3;
	if(o+2 > len b)
		return (0, nil, "tls: ServerHello without extensions (not TLS 1.3)");
	end := o + 2 + g16(b, o);
	o += 2;
	if(end > len b)
		return (0, nil, "tls: short ServerHello");
	exts: list of (int, array of byte);
	while(o+4 <= end){
		t := g16(b, o);
		n := g16(b, o+2);
		o += 4;
		if(o+n > end)
			return (0, nil, "tls: bad extension");
		exts = (t, b[o:o+n]) :: exts;
		o += n;
	}
	return (suite, exts, nil);
}

Hs.serverhello(h: self ref Hs, b: array of byte): string
{
	(suite, exts, err) := hello(b);
	if(err != nil)
		return err;
	if(suite != AESGCM && (suite != CCPOLY || h.quic))
		return sys->sprint("tls: server chose suite %04ux", suite);
	if(int h.transcript[0] == HTmsghash && suiteof(h.transcript[HRROFF+4:h.nt]) != suite)
		return "tls: the server changed its suite after a HelloRetryRequest";
	version := 0;
	shared: array of byte;
	for(; exts != nil; exts = tl exts){
		(t, d) := hd exts;
		n := len d;
		case t {
		43 =>
			if(n == 2)
				version = g16(d, 0);
		51 =>
			if(n < 4 || g16(d, 2) != n - 4)
				return "tls: bad server key share";
			group := g16(d, 0);
			if(int h.transcript[0] == HTmsghash && h.p256priv != nil && group != P256)
				return "tls: the server changed its group after a HelloRetryRequest";
			case group {
			X25519 =>
				if(n != 36)
					return "tls: bad x25519 share";
				shared = keyring->x25519(h.priv, d[4:36]);
			P256 =>
				if(h.p256priv == nil)
					return "tls: server chose P-256, which was not offered a share";
				pt := keyring->p256_make_point(d[4:n]);
				if(pt == nil)
					return "tls: bad P-256 share";
				shared = keyring->p256_ecdh(h.p256priv, pt);
			* =>
				return sys->sprint("tls: server chose group %.4ux", group);
			}
			if(shared == nil)
				return "tls: bad key share";
		}
	}
	if(version != 16r0304)
		return "tls: server does not speak TLS 1.3";
	if(shared == nil)
		return "tls: no key share";
	h.priv = shared;
	return nil;
}

Hs.encext(h: self ref Hs, b: array of byte): string
{
	if(len b < 2)
		return "tls: short EncryptedExtensions";
	end := 2 + g16(b, 0);
	if(end > len b)
		return "tls: short EncryptedExtensions";
	for(o := 2; o+4 <= end; ){
		t := g16(b, o);
		n := g16(b, o+2);
		o += 4;
		if(o+n > end)
			return "tls: bad extension";
		d := b[o:o+n];
		o += n;
		case t {
		16 =>
			if(n >= 3 && int d[2] + 3 <= n)
				h.chosenalpn = string d[3:3+int d[2]];
		16r39 =>
			h.peertp = d;
		}
	}
	if(h.alpn != nil && h.chosenalpn == nil && h.quic)
		return "tls: no ALPN from the server";
	if(h.quic && h.peertp == nil)
		return "tls: no QUIC transport parameters from the server";
	return nil;
}

Hs.certificate(h: self ref Hs, b: array of byte): string
{
	if(len b < 4)
		return "tls: short Certificate";
	o := 1 + int b[0];
	if(o+3 > len b)
		return "tls: short Certificate";
	end := o + 3 + g24(b, o);
	o += 3;
	if(end > len b)
		return "tls: short Certificate";
	certs: list of array of byte;
	while(o+3 <= end){
		n := g24(b, o);
		o += 3;
		if(o+n+2 > end)
			return "tls: bad certificate entry";
		certs = b[o:o+n] :: certs;
		o += n;
		o += 2 + g16(b, o);
	}
	if(certs == nil)
		return "tls: no certificate";
	# back in order: the leaf first
	r: list of array of byte;
	for(; certs != nil; certs = tl certs)
		r = hd certs :: r;
	h.certs = r;
	return verifychain(r, h.name);
}

Hs.certverify(h: self ref Hs, b: array of byte): string
{
	if(len b < 4)
		return "tls: short CertificateVerify";
	alg := g16(b, 0);
	n := g16(b, 2);
	if(4+n > len b)
		return "tls: short CertificateVerify";
	sig := b[4:4+n];
	(leaf, err) := parsecert(hd h.certs);
	if(leaf == nil)
		return err;
	m := array[64 + 33 + 1 + 32] of {* => byte 16r20};
	ctx := array of byte "TLS 1.3, server CertificateVerify";
	m[64:] = ctx;
	m[64+len ctx] = byte 0;
	m[64+len ctx+1:] = sha256(h.thcert);
	m = m[0:64+len ctx+1+32];
	if(!verifyscheme(leaf, alg, m, sig))
		return sys->sprint("tls: CertificateVerify (scheme %04ux) does not verify", alg);
	return nil;
}

#
# X.509, just enough to follow a chain
#

# (tag, offset of the contents, length of the contents) of the element at o
der(a: array of byte, o: int): (int, int, int)
{
	if(o+2 > len a)
		return (-1, 0, 0);
	tag := int a[o];
	l := int a[o+1];
	o += 2;
	if(l & 16r80){
		k := l & 16r7F;
		if(k == 0 || k > 3 || o+k > len a)
			return (-1, 0, 0);
		l = 0;
		for(i := 0; i < k; i++)
			l = (l<<8) | int a[o+i];
		o += k;
	}
	if(o+l > len a)
		return (-1, 0, 0);
	return (tag, o, l);
}

# the elements of a constructed element's contents, as (tag, whole, contents)
Elem: type (int, array of byte, array of byte);

elems(a: array of byte): list of Elem
{
	r: list of Elem;
	for(o := 0; o < len a; ){
		(t, c, l) := der(a, o);
		if(t < 0)
			return nil;
		r = (t, a[o:c+l], a[c:c+l]) :: r;
		o = c + l;
	}
	e: list of Elem;
	for(; r != nil; r = tl r)
		e = hd r :: e;
	return e;
}

nth(l: list of Elem, n: int): Elem
{
	for(; l != nil && n > 0; l = tl l)
		n--;
	if(l == nil)
		return (-1, nil, nil);
	return hd l;
}

OIDecpub := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16rCE, byte 16r3D, byte 16r02, byte 16r01};
OIDp256 := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16rCE, byte 16r3D, byte 16r03, byte 16r01, byte 16r07};
OIDp384 := array[] of {byte 16r2B, byte 16r81, byte 16r04, byte 16r00, byte 16r22};
OIDrsa := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16r86, byte 16rF7, byte 16r0D, byte 16r01, byte 16r01, byte 16r01};
OIDecdsa256 := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16rCE, byte 16r3D, byte 16r04, byte 16r03, byte 16r02};
OIDecdsa384 := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16rCE, byte 16r3D, byte 16r04, byte 16r03, byte 16r03};
OIDrsa256 := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16r86, byte 16rF7, byte 16r0D, byte 16r01, byte 16r01, byte 16r0B};
OIDrsa384 := array[] of {byte 16r2A, byte 16r86, byte 16r48, byte 16r86, byte 16rF7, byte 16r0D, byte 16r01, byte 16r01, byte 16r0C};
OIDsan := array[] of {byte 16r55, byte 16r1D, byte 16r11};
OIDbc := array[] of {byte 16r55, byte 16r1D, byte 16r13};

parsecert(d: array of byte): (ref Cert, string)
{
	bad := "tls: bad certificate";
	(t, c, l) := der(d, 0);
	if(t != 16r30)
		return (nil, bad);
	top := elems(d[c:c+l]);
	(t1, tbs, tbsc) := nth(top, 0);
	(t2, nil, alg) := nth(top, 1);
	(t3, nil, sigbits) := nth(top, 2);
	if(t1 != 16r30 || t2 != 16r30 || t3 != 16r03 || len sigbits < 1)
		return (nil, bad);
	(nil, nil, sigoid) := nth(elems(alg), 0);
	f := elems(tbsc);
	i := 0;
	(tv, nil, nil) := nth(f, 0);
	if(tv == 16rA0)
		i = 1;
	(nil, issuer, nil) := nth(f, i+2);
	(nil, nil, validity) := nth(f, i+3);
	(nil, subject, nil) := nth(f, i+4);
	(ts, nil, spki) := nth(f, i+5);
	if(ts != 16r30)
		return (nil, bad);
	sp := elems(spki);
	(nil, nil, spalg) := nth(sp, 0);
	(tk, nil, keybits) := nth(sp, 1);
	if(tk != 16r03 || len keybits < 1)
		return (nil, bad);
	al := elems(spalg);
	(nil, nil, kalg) := nth(al, 0);
	(tp, nil, kparam) := nth(al, 1);
	if(tp != 16r06)
		kparam = nil;
	cert := ref Cert(d, tbs, sigoid, sigbits[1:], issuer, subject, kalg, kparam, keybits[1:], 0, nil, 0);
	(nil, na, nil) := nth(elems(validity), 1);
	cert.notafter = gettime(na);
	for(; f != nil; f = tl f){
		(te, nil, ext) := hd f;
		if(te != 16rA3)
			continue;
		(nil, nil, exts) := nth(elems(ext), 0);
		for(el := elems(exts); el != nil; el = tl el){
			(nil, nil, x) := hd el;
			xl := elems(x);
			(nil, nil, oid) := nth(xl, 0);
			(nil, nil, val) := nth(xl, len xl - 1);
			if(eq(oid, OIDsan)){
				(nil, nil, names) := nth(elems(val), 0);
				for(nl := elems(names); nl != nil; nl = tl nl){
					(tn, nil, n) := hd nl;
					if(tn == 16r82)
						cert.names = string n :: cert.names;
				}
			}else if(eq(oid, OIDbc)){
				(nil, nil, bc) := nth(elems(val), 0);
				(tb, nil, ca) := nth(elems(bc), 0);
				if(tb == 16r01 && len ca == 1 && ca[0] != byte 0)
					cert.isca = 1;
			}
		}
	}
	return (cert, nil);
}

# UTCTime (YYMMDDHHMMSSZ) or GeneralizedTime (YYYYMMDDHHMMSSZ)
gettime(e: array of byte): int
{
	(t, c, l) := der(e, 0);
	if(t < 0)
		return 0;
	s := string e[c:c+l];
	if(t == 16r17 && len s >= 12)
		s = "20" + s;
	if(len s < 14)
		return 0;
	tm := ref Daytime->Tm;
	tm.year = int s[0:4] - 1900;
	tm.mon = int s[4:6] - 1;
	tm.mday = int s[6:8];
	tm.hour = int s[8:10];
	tm.min = int s[10:12];
	tm.sec = int s[12:14];
	tm.zone = "GMT";
	tm.tzoff = 0;
	return daytime->tm2epoch(tm);
}

# the signature of child (by its algorithm) under parent's key
verifycert(child, parent: ref Cert): int
{
	if(eq(child.sigalg, OIDecdsa256))
		return verifyecdsa(parent, sha256(child.tbs), child.sig);
	if(eq(child.sigalg, OIDecdsa384))
		return verifyecdsa(parent, sha384(child.tbs), child.sig);
	if(eq(child.sigalg, OIDrsa256))
		return verifypkcs1(parent, child.tbs, child.sig, 0);
	if(eq(child.sigalg, OIDrsa384))
		return verifypkcs1(parent, child.tbs, child.sig, 1);
	return 0;
}

verifyscheme(c: ref Cert, alg: int, m, sig: array of byte): int
{
	case alg {
	16r0403 =>	return eq(c.spkiparam, OIDp256) && verifyecdsa(c, sha256(m), sig);
	16r0503 =>	return eq(c.spkiparam, OIDp384) && verifyecdsa(c, sha384(m), sig);
	16r0804 =>	return verifypss(c, m, sig, 0);
	16r0805 =>	return verifypss(c, m, sig, 1);
	}
	return 0;
}

# a DER Ecdsa-Sig-Value to r || s, each sz bytes
rs(sig: array of byte, sz: int): array of byte
{
	(t, c, l) := der(sig, 0);
	if(t != 16r30)
		return nil;
	el := elems(sig[c:c+l]);
	(tr, nil, r) := nth(el, 0);
	(tt, nil, s) := nth(el, 1);
	if(tr != 16r02 || tt != 16r02)
		return nil;
	out := array[2*sz] of {* => byte 0};
	while(len r > sz && r[0] == byte 0)
		r = r[1:];
	while(len s > sz && s[0] == byte 0)
		s = s[1:];
	if(len r > sz || len s > sz)
		return nil;
	out[sz - len r:] = r;
	out[2*sz - len s:] = s;
	return out;
}

verifyecdsa(k: ref Cert, hash, sig: array of byte): int
{
	if(!eq(k.spkialg, OIDecpub))
		return 0;
	if(eq(k.spkiparam, OIDp256)){
		p := keyring->p256_make_point(k.spkikey);
		s := rs(sig, 32);
		if(p == nil || s == nil)
			return 0;
		return keyring->p256_ecdsa_verify(p, hash, s);
	}
	if(eq(k.spkiparam, OIDp384)){
		s := rs(sig, 48);
		if(s == nil)
			return 0;
		return keyring->p384_ecdsa_verify(k.spkikey, hash, s);
	}
	return 0;
}

rsakey(k: ref Cert): (ref IPint, ref IPint, int)
{
	if(!eq(k.spkialg, OIDrsa))
		return (nil, nil, 0);
	(t, c, l) := der(k.spkikey, 0);
	if(t != 16r30)
		return (nil, nil, 0);
	el := elems(k.spkikey[c:c+l]);
	(t1, nil, n) := nth(el, 0);
	(t2, nil, e) := nth(el, 1);
	if(t1 != 2 || t2 != 2)
		return (nil, nil, 0);
	while(len n > 0 && n[0] == byte 0)
		n = n[1:];
	return (IPint.bebytestoip(n), IPint.bebytestoip(e), len n);
}

# s^e mod n as k bytes
rsapub(k: ref Cert, sig: array of byte): (array of byte, int)
{
	(n, e, nlen) := rsakey(k);
	if(n == nil || len sig != nlen)
		return (nil, 0);
	m := IPint.bebytestoip(sig).expmod(e, n).iptobebytes();
	em := array[nlen] of {* => byte 0};
	if(len m > nlen)
		return (nil, 0);
	em[nlen - len m:] = m;
	return (em, n.bits());
}

DIsha256 := array[] of {byte 16r30, byte 16r31, byte 16r30, byte 16r0d, byte 16r06, byte 16r09, byte 16r60, byte 16r86,
	byte 16r48, byte 16r01, byte 16r65, byte 16r03, byte 16r04, byte 16r02, byte 16r01, byte 16r05, byte 16r00, byte 16r04, byte 16r20};
DIsha384 := array[] of {byte 16r30, byte 16r41, byte 16r30, byte 16r0d, byte 16r06, byte 16r09, byte 16r60, byte 16r86,
	byte 16r48, byte 16r01, byte 16r65, byte 16r03, byte 16r04, byte 16r02, byte 16r02, byte 16r05, byte 16r00, byte 16r04, byte 16r30};

verifypkcs1(k: ref Cert, m, sig: array of byte, is384: int): int
{
	(em, nil) := rsapub(k, sig);
	if(em == nil)
		return 0;
	di := DIsha256;
	h := sha256(m);
	if(is384){
		di = DIsha384;
		h = sha384(m);
	}
	t := cat(di, h);
	if(len em < len t + 11 || em[0] != byte 0 || em[1] != byte 1)
		return 0;
	ps := len em - len t - 3;
	for(i := 2; i < 2 + ps; i++)
		if(em[i] != byte 16rFF)
			return 0;
	if(em[2+ps] != byte 0)
		return 0;
	return eq(em[3+ps:], t);
}

mgf1(seed: array of byte, n, is384: int): array of byte
{
	out := array[n] of byte;
	for(c := 0; c*len seed < n + len seed; c++){
		cb := array[] of {byte (c>>24), byte (c>>16), byte (c>>8), byte c};
		h: array of byte;
		if(is384)
			h = sha384(cat(seed, cb));
		else
			h = sha256(cat(seed, cb));
		o := c * len h;
		if(o >= n)
			break;
		k := len h;
		if(k > n - o)
			k = n - o;
		out[o:] = h[0:k];
	}
	return out;
}

# RSASSA-PSS, salt length = hash length (RFC 8446 4.2.3)
verifypss(k: ref Cert, m, sig: array of byte, is384: int): int
{
	(em, bits) := rsapub(k, sig);
	if(em == nil)
		return 0;
	emlen := (bits - 1 + 7)/8;
	em = em[len em - emlen:];
	mh: array of byte;
	if(is384)
		mh = sha384(m);
	else
		mh = sha256(m);
	hl := len mh;
	if(emlen < 2*hl + 2 || em[emlen-1] != byte 16rBC)
		return 0;
	db := em[0:emlen - hl - 1];
	hh := em[emlen - hl - 1:emlen - 1];
	mask := mgf1(hh, len db, is384);
	d := array[len db] of byte;
	for(i := 0; i < len db; i++)
		d[i] = db[i] ^ mask[i];
	d[0] &= byte (16rFF >> (8*emlen - (bits-1)));
	ps := len d - hl - 1;
	for(i = 0; i < ps; i++)
		if(d[i] != byte 0)
			return 0;
	if(d[ps] != byte 1)
		return 0;
	salt := d[ps+1:];
	mp := array[8 + len mh + len salt] of {* => byte 0};
	mp[8:] = mh;
	mp[8+len mh:] = salt;
	if(is384)
		return eq(sha384(mp), hh);
	return eq(sha256(mp), hh);
}

namematch(pat, name: string): int
{
	if(pat == name)
		return 1;
	if(len pat > 2 && pat[0:2] == "*."){
		for(i := 0; i < len name; i++)
			if(name[i] == '.')
				return name[i:] == pat[1:];
	}
	return 0;
}

now(): int
{
	return daytime->now();
}

verifychain(ders: list of array of byte, name: string): string
{
	chain: list of ref Cert;
	for(l := ders; l != nil; l = tl l){
		(c, err) := parsecert(hd l);
		if(c == nil)
			return err;
		chain = c :: chain;
	}
	# back in order
	r: list of ref Cert;
	for(; chain != nil; chain = tl chain)
		r = hd chain :: r;
	chain = r;
	leaf := hd chain;
	ok := 0;
	for(nl := leaf.names; nl != nil; nl = tl nl)
		if(namematch(hd nl, name))
			ok = 1;
	if(!ok)
		return "tls: the certificate is not for " + name;
	# the roots in hand, then the ones of the file that this chain names
	err: string;
	if(!hasroot(chain) && (err = findroots(chain)) != nil)
		return err;
	err = walkchain(chain);
	if(err != nil && findroots(chain) == nil)
		err = walkchain(chain);
	return err;
}

# From the leaf to a trusted root.  Each certificate must be signed by the
# next one used, which must be a CA.  The issuer is looked for in the whole
# list: servers send their own certificate twice, or the intermediates out
# of order, and RFC 8446 (4.4.2) asks clients to put up with it.
walkchain(chain: list of ref Cert): string
{
	t := now();
	clockok := t > 1735689600;	# 2025-01-01: before that the clock is not set
	cert := hd chain;
	for(n := len chain; n > 0; n--){	# no more steps than certificates: no loops
		if(clockok && cert.notafter != 0 && cert.notafter < t)
			return "tls: certificate expired";
		# signed by a root?
		for(rl := roots; rl != nil; rl = tl rl){
			root := hd rl;
			if(eq(cert.issuer, root.subject) && verifycert(cert, root))
				return nil;
			if(eq(cert.der, root.der))
				return nil;
		}
		parent: ref Cert;
		named := 0;
		notca := 0;
		for(l := chain; l != nil && parent == nil; l = tl l){
			p := hd l;
			if(eq(p.der, cert.der) || !eq(cert.issuer, p.subject))
				continue;
			named = 1;
			if(!verifycert(cert, p))
				continue;
			if(p.isca)
				parent = p;
			else
				notca = 1;
		}
		if(parent == nil){
			if(notca)
				return "tls: an intermediate certificate is not a CA";
			if(named)
				return "tls: broken certificate chain";
			break;
		}
		cert = parent;
	}
	return "tls: the certificate chain does not end at a trusted root";
}

hasroot(chain: list of ref Cert): int
{
	for(rl := roots; rl != nil; rl = tl rl)
		if(wanted(hd rl, chain))
			return 1;
	return 0;
}

wanted(root: ref Cert, chain: list of ref Cert): int
{
	for(; chain != nil; chain = tl chain)
		if(eq((hd chain).issuer, root.subject) || eq((hd chain).der, root.der))
			return 1;
	return 0;
}

# Put in `roots' the certificates of the file that the chain names (with no
# chain: only see that there is one).  A browser's set is over a hundred
# roots, some 400 KB once parsed, and a program meets a few of them: the
# file is read a piece at a time and the rest forgotten.
findroots(chain: list of ref Cert): string
{
	fd := sys->open(cafile, Sys->OREAD);
	if(fd == nil)
		return sys->sprint("cftls: %s: %r", cafile);
	BEGIN: con "-----BEGIN CERTIFICATE-----";
	END: con "-----END CERTIFICATE-----";
	b := array[16*1024] of byte;	# more than one certificate
	n := 0;
	some := 0;
	for(;;){
		k := sys->read(fd, b[n:], len b - n);
		if(k > 0)
			n += k;
		o := 0;
		for(;;){
			s := find(b, n, o, BEGIN);
			if(s < 0){
				# perhaps the start of one at the end
				if(n - o > len BEGIN)
					o = n - len BEGIN;
				break;
			}
			o = s;
			s += len BEGIN;
			e := find(b, n, s, END);
			if(e < 0)
				break;
			o = e + len END;
			b64 := array[e-s] of byte;
			m := 0;
			for(i := s; i < e; i++)
				if(b[i] != byte '\n' && b[i] != byte '\r' && b[i] != byte ' ')
					b64[m++] = b[i];
			(c, err) := parsecert(base64->dec(string b64[0:m]));
			if(c == nil)
				return cafile + ": " + err;
			some = 1;
			if(chain == nil)
				return nil;
			if(wanted(c, chain) && !isroot(c))
				roots = c :: roots;
		}
		if(k <= 0)
			break;
		if(o == 0 && n == len b)
			return "cftls: a certificate too long in " + cafile;
		b[0:] = b[o:n];
		n -= o;
	}
	if(!some)
		return "cftls: no certificate in " + cafile;
	return nil;
}

isroot(c: ref Cert): int
{
	for(rl := roots; rl != nil; rl = tl rl)
		if(eq((hd rl).der, c.der))
			return 1;
	return 0;
}

# offset of the first sep in b[o:n], -1 if none
find(b: array of byte, n, o: int, sep: string): int
{
	c := byte sep[0];
	for(i := o; i + len sep <= n; i++){
		if(b[i] != c)
			continue;
		for(j := 1; j < len sep; j++)
			if(b[i+j] != byte sep[j])
				break;
		if(j == len sep)
			return i;
	}
	return -1;
}

#
# TLS over a connection: records
#

Conn: adt {
	fd:	ref Sys->FD;
	r, w:	ref Keys;
	rseq, wseq:	big;
	buf:	array of byte;
	nbuf:	int;
	wlock:	chan of int;
	hello:	int;	# the first ClientHello has gone

	get:	fn(c: self ref Conn): (int, array of byte, string);
	put:	fn(c: self ref Conn, typ: int, p: array of byte): int;
};

readn(fd: ref Sys->FD, a: array of byte, n: int): int
{
	o := 0;
	while(o < n){
		k := sys->read(fd, a[o:], n - o);
		if(k <= 0)
			break;
		o += k;
	}
	return o;
}

# one record: (type, plaintext) after decryption
Conn.get(c: self ref Conn): (int, array of byte, string)
{
	h := array[5] of byte;
	if(readn(c.fd, h, 5) != 5)
		return (-1, nil, "tls: connection closed");
	n := g16(h, 3);
	if(n > MAXREC + 256)
		return (-1, nil, "tls: record too large");
	p := array[n] of byte;
	if(readn(c.fd, p, n) != n)
		return (-1, nil, "tls: connection closed");
	typ := int h[0];
	if(typ == RTccs)
		return (RTccs, p, nil);
	if(c.r == nil || typ != RTapp)
		return (typ, p, nil);
	pt := open(c.r, c.rseq++, h, p);
	if(pt == nil)
		return (-1, nil, "tls: bad record MAC");
	# inner type: the last non-zero byte
	k := len pt - 1;
	while(k >= 0 && pt[k] == byte 0)
		k--;
	if(k < 0)
		return (-1, nil, "tls: record without a type");
	return (int pt[k], pt[0:k], nil);
}

Conn.put(c: self ref Conn, typ: int, p: array of byte): int
{
	if(c.w == nil){
		r := array[5 + len p] of byte;
		r[0] = byte typ;
		r[1] = byte 3;
		# 3.1 for old middleboxes, in the first ClientHello alone
		# (RFC 8446 5.1): Go refuses it in the second
		r[2] = byte 1;
		if(c.hello)
			r[2] = byte 3;
		c.hello = 1;
		r[3] = byte (len p >> 8);
		r[4] = byte len p;
		r[5:] = p;
		return sys->write(c.fd, r, len r) == len r;
	}
	for(o := 0; o < len p || o == 0; ){
		n := len p - o;
		if(n > MAXREC)
			n = MAXREC;
		inner := array[n+1] of byte;
		inner[0:] = p[o:o+n];
		inner[n] = byte typ;
		h := array[] of {byte RTapp, byte 3, byte 3, byte ((n+1+16)>>8), byte (n+1+16)};
		ct := seal(c.w, c.wseq++, h, inner);
		r := cat(h, ct);
		if(sys->write(c.fd, r, len r) != len r)
			return 0;
		o += n;
		if(o == 0)
			break;
	}
	return 1;
}

client(fd: ref Sys->FD, name: string, alpn: list of string): (ref Sys->FD, string)
{
	c := ref Conn(fd, nil, nil, big 0, big 0, nil, 0, chan[1] of int, 0);
	(h, ch) := Hs.start(name, alpn, nil);
	if(!c.put(RThandshake, ch))
		return (nil, sys->sprint("tls: write: %r"));
	while(!h.done){
		(typ, p, err) := c.get();
		if(err != nil)
			return (nil, err);
		case typ {
		RTccs =>
			continue;
		RTalert =>
			if(len p >= 2)
				return (nil, sys->sprint("tls: alert %d from the server", int p[1]));
			return (nil, "tls: alert");
		RThandshake =>
			out: array of byte;
			(out, err) = h.recv(0, p);
			if(err != nil){
				c.put(RTalert, array[] of {byte 2, byte 40});
				return (nil, err);
			}
			if(h.hsr != nil && c.r == nil){
				c.r = h.hsr;
				c.rseq = big 0;
			}
			if(out != nil){
				# in the clear after a HelloRetryRequest: no keys yet
				c.w = h.hsw;
				c.wseq = big 0;
				if(!c.put(RThandshake, out))
					return (nil, sys->sprint("tls: write: %r"));
			}
		* =>
			return (nil, sys->sprint("tls: unexpected record %d", typ));
		}
	}
	c.r = h.apr;
	c.w = h.apw;
	c.rseq = big 0;
	c.wseq = big 0;
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0)
		return (nil, sys->sprint("tls: pipe: %r"));
	pidc := chan of int;
	spawn writer(c, p[1], pidc);
	wpid := <-pidc;
	spawn reader(c, h, p[1], wpid);
	return (p[0], nil);
}

reader(c: ref Conn, h: ref Hs, p: ref Sys->FD, wpid: int)
{
loop:
	for(;;){
		(typ, d, err) := c.get();
		if(err != nil)
			break;
		case typ {
		RTapp =>
			if(len d > 0 && sys->write(p, d, len d) != len d)
				break loop;
		RTalert =>
			break loop;
		RThandshake =>
			# KeyUpdate: new read keys; when asked, new write keys too
			for(o := 0; o+4 <= len d; ){
				n := g24(d, o+1);
				if(int d[o] == HTkeyupdate && n == 1){
					c.r = keys(hkdfexpandlabel(c.r.secret, "traffic upd", nil, 32), kindof(c.r));
					c.rseq = big 0;
					if(d[o+4] == byte 1){
						c.wlock <-= 1;
						c.put(RThandshake, array[] of {byte HTkeyupdate, byte 0, byte 0, byte 1, byte 0});
						c.w = keys(hkdfexpandlabel(c.w.secret, "traffic upd", nil, 32), kindof(c.w));
						c.wseq = big 0;
						<-c.wlock;
					}
				}
				o += 4 + n;
			}
		}
	}
	# the connection is gone: the writer goes too, and with the last
	# reference to our end of the pipe the reader of the other end
	# sees end of file
	h = nil;
	kfd := sys->open(sys->sprint("/prog/%d/ctl", wpid), Sys->OWRITE);
	if(kfd != nil)
		sys->fprint(kfd, "kill");
}

writer(c: ref Conn, p: ref Sys->FD, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	b := array[MAXREC] of byte;
	for(;;){
		n := sys->read(p, b, len b);
		if(n <= 0)
			break;
		c.wlock <-= 1;
		ok := c.put(RTapp, b[0:n]);
		<-c.wlock;
		if(!ok)
			break;
	}
	c.wlock <-= 1;
	c.put(RTalert, array[] of {byte 1, byte 0});	# close_notify
	<-c.wlock;
}
