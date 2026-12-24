implement Tlsbench;

#
# tlsbench -- what the TLS client (lib/cftls) costs on this machine.
#
#	tlsbench			the ciphers, hashes and key exchanges
#	tlsbench host [path]		opening a TLS connection, and with a
#					path the rate of an HTTP GET
#	-C file		roots (default /lib/tls/ca.pem)
#	-p port		(default 443)
#	-n count	connections to open (default 3)
#	-a addr		dial this address instead of tcp!host!port
#
# Each row runs for about a second, so the 10 ms clock is good to 1%.
# "others wait" is the longest time a second process, which sleeps 10 ms at
# a time, went without running: 10 to 30 ms when nothing holds the Dis VM.
# It begins with the test vectors of the RFCs and stops if one fails.
# docs/tls.md has the results.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "keyring.m";
	keyring: Keyring;
include "cftls.m";
	cftls: Cftls;

Tlsbench: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

RUNMS: con 1000;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	keyring = load Keyring Keyring->PATH;
	arg := load Arg Arg->PATH;
	if(keyring == nil || arg == nil)
		fatal(sys->sprint("cannot load a module: %r"));
	arg->init(argv);
	arg->setusage("tlsbench [-C roots] [-p port] [-n count] [-a addr] [host [path]]");
	ca := "/lib/tls/ca.pem";
	port := "443";
	addr: string;
	count := 3;
	while((o := arg->opt()) != 0)
		case o {
		'C' =>	ca = arg->earg();
		'p' =>	port = arg->earg();
		'a' =>	addr = arg->earg();
		'n' =>	count = int arg->earg();
		* =>	arg->usage();
		}
	argv = arg->argv();
	arg = nil;

	selftest();
	power();
	if(argv == nil){
		ciphers();
		exchanges();
		return;
	}
	path: string;
	if(tl argv != nil)
		path = hd tl argv;
	if(addr == nil)
		addr = "tcp!" + hd argv + "!" + port;
	connect(hd argv, addr, path, ca, count);
}

fatal(s: string)
{
	sys->fprint(sys->fildes(2), "tlsbench: %s\n", s);
	raise "fail:" + s;
}

# the CPU clock, where there is a file that tells it
power()
{
	fd := sys->open("/dev/power", Sys->OREAD);
	if(fd == nil)
		return;
	b := array[256] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return;
	(nil, l) := sys->tokenize(string b[0:n], "\n");
	if(l != nil)
		sys->print("tlsbench: %s\n", hd l);
}

#
# test vectors
#

hex(s: string): array of byte
{
	a := array[len s/2] of byte;
	for(i := 0; i < len a; i++)
		a[i] = byte (nib(s[2*i])<<4 | nib(s[2*i+1]));
	return a;
}

nib(c: int): int
{
	if(c >= 'a')
		return c - 'a' + 10;
	return c - '0';
}

same(a, b: array of byte): int
{
	if(a == nil || len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

check(name: string, ok: int)
{
	if(!ok)
		fatal("self test: " + name);
}

selftest()
{
	# RFC 8439 2.8.2
	key := array[32] of byte;
	for(i := 0; i < 32; i++)
		key[i] = byte (16r80 + i);
	nonce := hex("070000004041424344454647");
	aad := hex("50515253c0c1c2c3c4c5c6c7");
	pt := array of byte ("Ladies and Gentlemen of the class of '99: " +
		"If I could offer you only one tip for the future, sunscreen would be it.");
	want := hex("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6" +
		"3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36" +
		"92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc" +
		"3ff4def08e4b7a9de576d26586cec64b6116");
	wtag := hex("1ae10b594f09e26a7e902ecbd0600691");
	(ct, tag) := keyring->ccpolyencrypt(key, nonce, pt, aad);
	check("ChaCha20-Poly1305 encrypt", same(ct, want) && same(tag, wtag));
	check("ChaCha20-Poly1305 decrypt", same(keyring->ccpolydecrypt(key, nonce, ct, aad, tag), pt));
	tag[15] ^= byte 1;
	check("ChaCha20-Poly1305 bad tag", keyring->ccpolydecrypt(key, nonce, ct, aad, tag) == nil);
	tag[15] ^= byte 1;
	ct[0] ^= byte 1;
	check("ChaCha20-Poly1305 bad text", keyring->ccpolydecrypt(key, nonce, ct, aad, tag) == nil);
	# no text, and text at an odd address
	(ct, tag) = keyring->ccpolyencrypt(key, nonce, array[0] of byte, aad);
	pt = keyring->ccpolydecrypt(key, nonce, array[0] of byte, aad, tag);
	check("ChaCha20-Poly1305 empty", len ct == 0 && pt != nil && len pt == 0);
	buf := array[201] of {* => byte 7};
	(ct, tag) = keyring->ccpolyencrypt(key, nonce, buf[1:], buf[3:8]);
	check("ChaCha20-Poly1305 unaligned", same(keyring->ccpolydecrypt(key, nonce, ct, buf[4:9], tag), buf[1:]));

	# the GCM specification's test case 2
	z := array[16] of {* => byte 0};
	(ct, tag) = keyring->aesgcmencrypt(keyring->aesgcmsetup(z, z[0:12]), z, nil);
	check("AES-GCM", same(ct, hex("0388dace60b6a392f328c2b971b2fe78")) &&
		same(tag, hex("ab6e47d42cec13bdf53a67b21257bddf")));

	# RFC 7748 6.1
	a := hex("77076d0a7318a57d3c16c17251b26645" + "df4c2f87ebc0992ab177fba51db92c2a");
	bpub := hex("de9edb7d7b7dc1b4d35b61c2ece43537" + "3f8343c85b78674dadfc7e146f882b4f");
	check("X25519", same(keyring->x25519(a, bpub),
		hex("4a5d9d5ba4ce2de1728e3bf480350f25" + "e07e21c947d19e3376f09b3c1e161742")));
	sys->print("tlsbench: test vectors ok\n");
}

#
# rows
#

# KB/s for n runs over size bytes in ms
rate(n, size, ms: int): int
{
	return int (big n * big size * big 1000 / big 1024 / big ms);
}

ciphers()
{
	key := array[32] of {* => byte 1};
	nonce := array[12] of {* => byte 2};
	aad := array[5] of {* => byte 3};
	sizes := array[] of {64, 1360, 16384};
	sys->print("%-24s %8s %8s %8s   KB/s, by record size\n", "decrypting", "64", "1360", "16384");
	r := array[len sizes] of int;
	for(i := 0; i < len sizes; i++){
		(ct, tag) := keyring->aesgcmencrypt(keyring->aesgcmsetup(key[0:16], nonce), array[sizes[i]] of {* => byte 0}, aad);
		t0 := sys->millisec();
		for(n := 0; (t := sys->millisec() - t0) < RUNMS; n++)
			keyring->aesgcmdecrypt(keyring->aesgcmsetup(key[0:16], nonce), ct, aad, tag);
		r[i] = rate(n, sizes[i], t);
	}
	row("AES-128-GCM", r);
	for(i = 0; i < len sizes; i++){
		(ct, tag) := keyring->ccpolyencrypt(key, nonce, array[sizes[i]] of {* => byte 0}, aad);
		t0 := sys->millisec();
		for(n := 0; (t := sys->millisec() - t0) < RUNMS; n++)
			keyring->ccpolydecrypt(key, nonce, ct, aad, tag);
		r[i] = rate(n, sizes[i], t);
	}
	row("ChaCha20-Poly1305", r);
	for(i = 0; i < len sizes; i++){
		b := array[sizes[i]] of {* => byte 0};
		d := array[Keyring->SHA256dlen] of byte;
		t0 := sys->millisec();
		for(n := 0; (t := sys->millisec() - t0) < RUNMS; n++)
			keyring->sha256(b, len b, d, nil);
		r[i] = rate(n, sizes[i], t);
	}
	row("SHA-256 (hash)", r);
}

row(name: string, r: array of int)
{
	sys->print("%-24s %8d %8d %8d\n", name, r[0], r[1], r[2]);
}

exchanges()
{
	(priv, pub) := keyring->p256_keygen();
	scalar := array[32] of {* => byte 9};
	xpub := keyring->x25519_base(scalar);
	hash := array[48] of {* => byte 5};
	sig := keyring->p256_ecdsa_sign(priv, hash[0:32]);
	(priv3, pub3) := keyring->p384_keygen();
	sig3 := keyring->p384_ecdsa_sign(priv3, hash);
	names := array[] of {"X25519 key", "X25519 shared secret", "P-256 key",
		"P-256 shared secret", "P-256 verify", "P-384 verify"};
	pidc := chan of int;
	spawn watch(pidc);
	watcher := <-pidc;
	sys->print("%-24s %8s %12s\n", "handshake", "ms each", "others wait");
	for(i := 0; i < len names; i++){
		ok := 1;
		sys->sleep(20);
		gap = 0;
		t0 := sys->millisec();
		for(n := 0; (t := sys->millisec() - t0) < RUNMS; n++)
			case i {
			0 =>	keyring->x25519_base(scalar);
			1 =>	keyring->x25519(scalar, xpub);
			2 =>	keyring->p256_keygen();
			3 =>	keyring->p256_ecdh(priv, pub);
			4 =>	ok = keyring->p256_ecdsa_verify(pub, hash[0:32], sig);
			5 =>	ok = keyring->p384_ecdsa_verify(pub3, hash, sig3);
			}
		sys->sleep(20);	# the watcher sees the last one
		if(!ok){
			kill(watcher);
			fatal(names[i] + " failed");
		}
		sys->print("%-24s %6d.%d %12d\n", names[i], t/n, (t*10/n)%10, gap);
	}
	kill(watcher);
}

gap: int;	# the longest wait watch has seen, in ms

watch(pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	last := sys->millisec();
	for(;;){
		sys->sleep(10);
		now := sys->millisec();
		if(now - last > gap)
			gap = now - last;
		last = now;
	}
}

kill(pid: int)
{
	fd := sys->open("/prog/" + string pid + "/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}

connect(host, addr, path, ca: string, count: int)
{
	cftls = load Cftls Cftls->PATH;
	if(cftls == nil)
		fatal(sys->sprint("load %s: %r", Cftls->PATH));
	err := cftls->init(ca);
	if(err != nil)
		fatal(err);
	for(i := 0; i < count; i++){
		t0 := sys->millisec();
		(ok, c) := sys->dial(addr, nil);
		if(ok < 0)
			fatal(sys->sprint("dial %s: %r", addr));
		t1 := sys->millisec();
		(fd, e) := cftls->client(c.dfd, host, "http/1.1" :: nil);
		if(fd == nil)
			fatal(e);
		t2 := sys->millisec();
		sys->print("%s: tcp %d ms, tls %d ms", host, t1-t0, t2-t1);
		if(path != nil)
			get(fd, host, path, t2);
		sys->print("\n");
		fd = nil;
		c.dfd = nil;
	}
}

get(fd: ref Sys->FD, host, path: string, t0: int)
{
	req := array of byte ("GET " + path + " HTTP/1.1\r\nHost: " + host +
		"\r\nUser-Agent: tlsbench\r\nAccept: */*\r\nConnection: close\r\n\r\n");
	if(sys->write(fd, req, len req) != len req)
		fatal(sys->sprint("write: %r"));
	b := array[16384] of byte;
	status := "";
	n := 0;
	first := 0;
	while((k := sys->read(fd, b, len b)) > 0){
		if(n == 0){
			first = sys->millisec();
			for(j := 0; j < k && int b[j] != '\r'; j++)
				;
			status = string b[0:j];
		}
		n += k;
	}
	ms := sys->millisec() - first;
	if(n == 0){
		sys->print(", no answer");
		return;
	}
	sys->print(", first byte %d ms, %d bytes in %d ms", first-t0, n, ms);
	if(ms > 0)
		sys->print(" (%d KB/s)", rate(1, n, ms));
	sys->print(", %s", status);
}
