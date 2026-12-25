implement Vmfree;

#
# vmfree -- the curves of Keyring run with the Dis VM released: other
# programs go on, and nothing they do meanwhile changes a result.
#
#	vmfree		known answers, arguments changed meanwhile, many
#			at once, killed in the middle
#	vmfree -p	how long the others wait; for a clock that counts
#			instructions (ICOUNT=2)
#	vmfree -b	the last part of -p: beside a program that never sleeps
#
# Only for the image of scripts/tlstest/build.sh; run.py runs both first.
# Prints a line per check, then "vmfree: passed" or "vmfree: failed".
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "keyring.m";
	kr: Keyring;
	ECpoint: import kr;

Vmfree: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

Node: adt {
	next:	cyclic ref Node;
	a:	array of byte;
};

failed := 0;
gap := 0;
stop := 0;
collected := 0;

# set and dropped by another thread while a curve runs
gpub: ref ECpoint;
gout: array of byte;

# the keys and the signatures of "sample" in RFC 6979, A.2.5 and A.2.6
P2X: con "60FED4BA255A9D31C961EB74C6356D68C049B8923B61FA6CE669622E60F29FB6";
P2Y: con "7903FE1008B8BC99A41AE9E95628BC64F2F1B20C2D7E9F5177A3C294D4462299";
P2R: con "EFD48B2AACB6A8FD1140DD9CD45E81D69D2C877B56AAF991C34D0EA84EAF3716";
P2S: con "F7CB1C942D657C41D436C7A1B6E29F65F3E900DBB9AFF4064DC4AB2F843ACDA8";
P3X: con "EC3A4E415B4E19A4568618029F427FA5DA9A8BC4AE92E02E06AAE5286B300C64" +
	"DEF8F0EA9055866064A254515480BC13";
P3Y: con "8015D9B72D7D57244EA8EF9AC0C621896708A59367F9DFB9F54CA84B3F1C9DB1" +
	"288B231C3AE0D4FE7344FD2533264720";
P3R: con "94EDBB92A5ECB8AAD4736E56C691916B3F88140666CE9FA73D64C4EA95AD133C" +
	"81A648152E44ACF96E36DD1E80FABE46";
P3S: con "99EF4AEB15F178CEA1FE40DB2603138F130E740A19624526203B6351D0A3A94F" +
	"A329C145786E679E7B82C71A38628AC8";

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	kr = load Keyring Keyring->PATH;
	if(kr == nil){
		sys->print("vmfree: failed: %r\n");
		return;
	}
	if(tl argv != nil){
		if(hd tl argv != "-b")
			pauses();
		busy();
	}else{
		vectors();
		changed();
		together();
		killed();
	}
	if(failed)
		sys->print("vmfree: failed\n");
	else
		sys->print("vmfree: passed\n");
}

check(what: string, ok: int)
{
	s := "ok  ";
	if(!ok){
		s = "FAIL";
		failed++;
	}
	sys->print("vmfree: %s %s\n", s, what);
}

hex(s: string): array of byte
{
	a := array[len s/2] of byte;
	for(i := 0; i < len a; i++)
		a[i] = byte (nib(s[2*i])<<4 | nib(s[2*i+1]));
	return a;
}

nib(c: int): int
{
	if(c >= 'A')
		return c - 'A' + 10;
	return c - '0';
}

same(a, b: array of byte): int
{
	if(a == nil || b == nil || len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

copy(a: array of byte): array of byte
{
	b := array[len a] of byte;
	b[0:] = a;
	return b;
}

sample256(): array of byte
{
	b := array of byte "sample";
	d := array[Keyring->SHA256dlen] of byte;
	kr->sha256(b, len b, d, nil);
	return d;
}

sample384(): array of byte
{
	b := array of byte "sample";
	d := array[Keyring->SHA384dlen] of byte;
	kr->sha384(b, len b, d, nil);
	return d;
}

vectors()
{
	h2 := sample256();
	p2 := kr->p256_make_point(hex("04" + P2X + P2Y));
	s2 := hex(P2R + P2S);
	check("P-256 RFC 6979 signature", kr->p256_ecdsa_verify(p2, h2, s2) == 1);
	long := array[70] of {* => byte 9};
	long[0:] = h2;
	check("P-256 digest longer than the order", kr->p256_ecdsa_verify(p2, long, s2) == 1);
	check("P-256 short digest refused", kr->p256_ecdsa_verify(p2, h2[0:31], s2) == 0);
	s2[40] ^= byte 1;
	check("P-256 altered signature refused", kr->p256_ecdsa_verify(p2, h2, s2) == 0);

	h3 := sample384();
	p3 := hex("04" + P3X + P3Y);
	s3 := hex(P3R + P3S);
	check("P-384 RFC 6979 signature", kr->p384_ecdsa_verify(p3, h3, s3) == 1);
	long[0:] = h3;
	check("P-384 digest longer than the order", kr->p384_ecdsa_verify(p3, long, s3) == 1);
	h3[5] ^= byte 1;
	check("P-384 altered digest refused", kr->p384_ecdsa_verify(p3, h3, s3) == 0);

	(da, qa) := kr->p256_keygen();
	(db, qb) := kr->p256_keygen();
	check("P-256 exchange", same(kr->p256_ecdh(da, qb), kr->p256_ecdh(db, qa)));
	for(n := 1; n <= 64; n += 21){		# digests of 1, 22, 43 and 64 bytes
		check("P-256 sign, digest of " + string n,
			kr->p256_ecdsa_verify(qa, long[0:n], kr->p256_ecdsa_sign(da, long[0:n])) == 1);
	}
	(dc, qc) := kr->p384_keygen();
	(dd, qd) := kr->p384_keygen();
	check("P-384 exchange", same(kr->p384_ecdh(dc, qd), kr->p384_ecdh(dd, qc)));
	check("P-384 sign", kr->p384_ecdsa_verify(qc, long, kr->p384_ecdsa_sign(dc, long)) == 1);

	bad := copy(qd);
	bad[96] ^= byte 1;
	e := "";
	{
		kr->p384_ecdh(dc, bad);
	} exception x {
	"*" =>	e = x;
	}
	check("P-384 point off the curve raises: " + e, e != "");
	off := kr->p256_make_point(hex("04" + P2X + P2X));
	check("P-256 point off the curve is nil", kr->p256_ecdh(da, off) == nil);
	check("X25519 low order point is nil",
		kr->x25519(da, array[32] of {* => byte 0}) == nil);
}

watch(done: chan of int)
{
	last := sys->millisec();
	while(!stop){
		sys->sleep(10);
		now := sys->millisec();
		if(now - last > gap)
			gap = now - last;
		last = now;
	}
	done <-= 0;
}

pauses()
{
	h2 := sample256();
	p2 := kr->p256_make_point(hex("04" + P2X + P2Y));
	s2 := hex(P2R + P2S);
	h3 := sample384();
	p3 := hex("04" + P3X + P3Y);
	s3 := hex(P3R + P3S);
	(d2, nil) := kr->p256_keygen();
	(d3, nil) := kr->p384_keygen();
	names := array[] of {"X25519 key", "X25519 secret", "P-256 key", "P-256 secret", "P-256 sign",
		"P-256 verify", "P-384 key", "P-384 secret", "P-384 sign", "P-384 verify"};
	done := chan of int;
	stop = 0;
	spawn watch(done);
	again := 0;
	for(i := 0; i < len names; i++){
		sys->sleep(50);
		gap = 0;
		t := sys->millisec();
		case i {
		0 =>	kr->x25519_base(d2);
		1 =>	kr->x25519(d2, d2);
		2 =>	kr->p256_keygen();
		3 =>	kr->p256_ecdh(d2, p2);
		4 =>	kr->p256_ecdsa_sign(d2, h2);
		5 =>	kr->p256_ecdsa_verify(p2, h2, s2);
		6 =>	kr->p384_keygen();
		7 =>	kr->p384_ecdh(d3, p3);
		8 =>	kr->p384_ecdsa_sign(d3, h3);
		9 =>	kr->p384_ecdsa_verify(p3, h3, s3);
		}
		t = sys->millisec() - t;
		sys->sleep(50);
		# the touch driver holds the CPU for tens of ms every 5 s
		# without a touch: a second try does not meet it again
		if(gap > 30 && !again){
			again = 1;
			i--;
			continue;
		}
		again = 0;
		check(sys->sprint("%s: %d ms, others wait %d ms", names[i], t, gap), gap <= 30);
	}
	stop = 1;
	<-done;
}

#
# a program that never sleeps and a curve both get on
#
busy()
{
	h3 := sample384();
	p3 := hex("04" + P3X + P3Y);
	s3 := hex(P3R + P3S);
	c := chan[1] of int;
	done := chan of int;
	t := sys->millisec();
	kr->p384_ecdsa_verify(p3, h3, s3);
	alone := sys->millisec() - t;
	stop = 0;
	spawn spin(done);
	t = sys->millisec();
	spawn verify3(p3, h3, s3, c);
	ok := <-c;
	t = sys->millisec() - t;
	stop = 1;
	n := <-done;
	check(sys->sprint("P-384 verify: %d ms alone, %d ms beside a busy program, which made %d loops",
		alone, t, n), ok == 1 && t < 4*alone && n > 1);
}

spin(done: chan of int)
{
	x := 1;
	for(n := 0; !stop && n < 1000; n++)
		for(i := 0; i < 20000; i++)
			x = x*3 + i;
	done <-= n;
}

#
# the arguments change while the curve runs
#
changed()
{
	h := sample256();
	raw := hex("04" + P2X + P2Y);
	s := hex(P2R + P2S);
	c := chan[1] of int;
	gpub = kr->p256_make_point(raw);
	spawn verify2(h, s, c);
	sys->sleep(30);
	early := 0;
	alt {
	<-c =>	early = 1;
	* =>	;
	}
	check("P-256 still running after 30 ms", !early);
	if(early)
		return;
	gpub = nil;			# the frame has the last reference
	s[40] ^= byte 1;
	h[0] ^= byte 1;
	churn(300);
	check("P-256 with the arguments changed under it", <-c == 1);

	h3 := sample384();
	p3 := hex("04" + P3X + P3Y);
	s3 := hex(P3R + P3S);
	spawn verify3(p3, h3, s3, c);
	sys->sleep(30);
	p3[9] ^= byte 1;
	h3[9] ^= byte 1;
	s3[9] ^= byte 1;
	check("P-384 with the arguments changed under it", <-c == 1);

	# a global result, set by this thread while the other computes it
	(d, nil) := kr->p384_keygen();
	(nil, q) := kr->p384_keygen();
	want := kr->p384_ecdh(d, q);
	ok := 1;
	m0 := 0;
	for(i := 0; i < 25; i++){
		if(i == 5)
			m0 = heapsize();
		gout = nil;
		spawn setglobal(d, q, c);
		sys->sleep(10);
		gout = array[20000] of byte;
		<-c;
		ok &= same(gout, want);
	}
	gout = nil;
	m1 := heapsize();
	check("a global result set twice", ok);
	check(sys->sprint("no memory lost with it: %d, then %d bytes", m0, m1), m1 - m0 < 100000);
}

verify2(h, s: array of byte, c: chan of int)
{
	c <-= kr->p256_ecdsa_verify(gpub, h, s);
}

verify3(p, h, s: array of byte, c: chan of int)
{
	c <-= kr->p384_ecdsa_verify(p, h, s);
}

setglobal(d, q: array of byte, c: chan of int)
{
	gout = kr->p384_ecdh(d, q);
	c <-= 0;
}

# work for the collector: rings, which reference counts do not free
churn(ms: int)
{
	t := sys->millisec();
	while(sys->millisec() - t < ms){
		for(i := 0; i < 20; i++){
			a := ref Node(nil, array[100] of {* => byte 16rAA});
			a.next = ref Node(a, array[33] of {* => byte 16r55});
			collected += 2;
		}
		sys->sleep(0);
	}
}

churner(done: chan of int)
{
	while(!stop)
		churn(50);
	done <-= 0;
}

#
# every curve at once, with the collector busy
#
together()
{
	done := chan of int;
	res := chan of int;
	stop = 0;
	spawn churner(done);
	for(i := 0; i < 4; i++)
		spawn worker(i, res);
	bad := 0;
	for(i = 0; i < 4; i++)
		bad += <-res;
	stop = 1;
	<-done;
	check(sys->sprint("4 at once, %d ring nodes made meanwhile: %d wrong", collected, bad), bad == 0);
}

worker(id: int, res: chan of int)
{
	bad := 0;
	for(n := 0; n < 5; n++){
		h := array[32] of {* => byte (id*16 + n)};
		(d, q) := kr->p256_keygen();
		(e, r) := kr->p256_keygen();
		s := kr->p256_ecdsa_sign(d, h);
		if(kr->p256_ecdsa_verify(q, h, s) != 1)
			bad++;
		if(kr->p256_ecdsa_verify(r, h, s) != 0)
			bad++;
		if(!same(kr->p256_ecdh(d, r), kr->p256_ecdh(e, q)))
			bad++;
		if(!same(kr->x25519(d, kr->x25519_base(e)), kr->x25519(e, kr->x25519_base(d))))
			bad++;
		(d3, q3) := kr->p384_keygen();
		if(kr->p384_ecdsa_verify(q3, h, kr->p384_ecdsa_sign(d3, h)) != 1)
			bad++;
	}
	res <-= bad;
}

#
# killed in the middle of each curve
#
killed()
{
	m0 := m1 := 0;
	left := 0;
	for(n := 0; n < 40; n++){
		if(n == 10)
			m0 = heapsize();
		pidc := chan of int;
		spawn victim(n%5, pidc);
		pid := <-pidc;
		sys->sleep(10 + n%3*10);
		fd := sys->open("/prog/" + string pid + "/ctl", Sys->OWRITE);
		if(fd != nil)
			sys->fprint(fd, "kill");
		fd = nil;
		for(i := 0; i < 300 && alive(pid); i++)
			sys->sleep(10);
		if(i == 300)
			left++;
	}
	m1 = heapsize();
	check(sys->sprint("40 killed in the middle, %d left", left), left == 0);
	check(sys->sprint("no memory lost with them: %d, then %d bytes", m0, m1), m1 - m0 < 50000);
}

alive(pid: int): int
{
	(ok, nil) := sys->stat("/prog/" + string pid);
	return ok >= 0;
}

victim(what: int, pidc: chan of int)
{
	junk := array[10000] of byte;
	(d, q) := kr->p256_keygen();
	h := array[48] of {* => byte 3};
	s := kr->p256_ecdsa_sign(d, h);
	(d3, q3) := kr->p384_keygen();
	pidc <-= sys->pctl(0, nil);
	for(;;)
		case what {
		0 =>	kr->p256_ecdsa_verify(q, h, s);
		1 =>	(d, q) = kr->p256_keygen();
		2 =>	h = kr->p384_ecdh(d3, q3);
		3 =>	d = kr->x25519_base(d);
		4 =>	s = kr->p256_ecdsa_sign(d, h);
		}
	junk = nil;
}

# bytes in use in the heap pool, once the collector has been round
heapsize(): int
{
	sys->sleep(1500);
	fd := sys->open("/dev/memory", Sys->OREAD);
	if(fd == nil)
		return -1;
	b := array[1024] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return -1;
	(nil, l) := sys->tokenize(string b[0:n], "\n");
	for(; l != nil; l = tl l){
		(nil, f) := sys->tokenize(hd l, " ");
		if(f != nil && lastof(f) == "heap")
			return int hd f;
	}
	return -1;
}

lastof(l: list of string): string
{
	while(tl l != nil)
		l = tl l;
	return hd l;
}
