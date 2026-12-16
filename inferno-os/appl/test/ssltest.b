implement Ssltest;

#
# ssltest [-a alg] [-n bytes] [keyfile]
#
# With no keyfile it makes its own: a 512-bit signer and a certificate
# signed by it, in memory.
#
# Both ends of an authenticated, encrypted connection over a pipe, in
# one process: auth->server on one end and auth->client on the other
# (the same certificate both sides), then the client sends n bytes,
# the server sends them back, and the client compares.  Prints the
# time and the rate, and the first bytes as they crossed the pipe, to
# show they are not the clear text.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "keyring.m";
	kr: Keyring;
	IPint: import kr;
include "security.m";
	auth: Auth;

Ssltest: module
{
	init: fn(nil: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	kr = load Keyring Keyring->PATH;
	auth = load Auth Auth->PATH;
	if(auth == nil)
		fail(sys->sprint("can't load %s: %r", Auth->PATH));
	auth->init();
	sys->pctl(Sys->NEWPGRP, nil);

	alg := "aes_256_gcm";
	n := 40000;
	keyfile := "";
	argv = tl argv;
	while(argv != nil && len hd argv > 1 && (hd argv)[0] == '-'){
		case hd argv {
		"-a" =>
			argv = tl argv;
			alg = hd argv;
		"-n" =>
			argv = tl argv;
			n = int hd argv;
		* =>
			fail("usage: ssltest [-a alg] [-n bytes] [keyfile]");
		}
		argv = tl argv;
	}
	if(argv != nil)
		keyfile = hd argv;
	ai: ref Keyring->Authinfo;
	if(keyfile != nil){
		ai = kr->readauthinfo(keyfile);
		if(ai == nil)
			fail(sys->sprint("can't read %s: %r", keyfile));
	}else
		ai = genai();

	# a tap in the middle: client <-> tap <-> server, to see the wire
	cp := array[2] of ref Sys->FD;
	sp := array[2] of ref Sys->FD;
	if(sys->pipe(cp) < 0 || sys->pipe(sp) < 0)
		fail(sys->sprint("pipe: %r"));
	wire := chan[1] of array of byte;
	spawn tap(cp[1], sp[1], wire);
	spawn tap(sp[1], cp[1], nil);

	done := chan of string;
	spawn server(alg, ai, sp[0], done);
	(c, err) := auth->client(alg, ai, cp[0]);
	if(c == nil){
		e := <-done;
		if(e != nil)
			err += "; " + e;
		fail("client: " + err);
	}
	sys->print("ssltest: %s, authenticated as %s\n", alg, err);

	msg := array[n] of byte;
	for(i := 0; i < n; i++)
		msg[i] = byte (i*7 + i/251);
	t0 := sys->millisec();
	# write from another process: the echo comes back while the rest is
	# still going out, and the pipes hold only so much
	spawn writer(c, msg);
	back := array[n] of byte;
	got := 0;
	while(got < n){
		r := sys->read(c, back[got:], n-got);
		if(r <= 0)
			fail(sys->sprint("client read: %r (%d of %d)", got, n));
		got += r;
	}
	t := sys->millisec() - t0;
	for(i = 0; i < n; i++)
		if(back[i] != msg[i])
			fail(sys->sprint("byte %d differs", i));
	if(t <= 0)
		t = 1;
	sys->print("ssltest: %d bytes there and back in %d ms (%d KB/s each way)\n", n, t, 2*n/t);
	same := 0;
	alt {
	w := <-wire =>
		for(i = 0; i < len w && i < n; i++)
			if(w[i] == msg[i])
				same++;
		sys->print("ssltest: on the wire %s ... (%d of %d bytes equal to the clear text)\n", hex(w[0:16]), same, len w);
	* =>
		;
	}
	sys->print("ssltest: ok\n");
	killgrp();
}

killgrp()
{
	fd := sys->open("/prog/"+string sys->pctl(0, nil)+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "killgrp");
}

writer(c: ref Sys->FD, msg: array of byte)
{
	if(sys->write(c, msg, len msg) != len msg)
		fail(sys->sprint("client write: %r"));
}

server(alg: string, ai: ref Keyring->Authinfo, fd: ref Sys->FD, done: chan of string)
{
	(c, err) := auth->server(alg :: nil, ai, fd, 0);
	if(c == nil){
		done <-= "server: " + err;
		return;
	}
	buf := array[8192] of byte;
	while((r := sys->read(c, buf, len buf)) > 0)
		if(sys->write(c, buf, r) != r)
			break;
	done <-= nil;
}

# copy from one pipe to the other; the first data record after the
# handshake goes on wire
tap(src, dst: ref Sys->FD, wire: chan of array of byte)
{
	buf := array[Sys->ATOMICIO] of byte;
	while((r := sys->read(src, buf, len buf)) > 0){
		if(wire != nil && r > 1000){
			cp := array[r] of byte;
			cp[0:] = buf[0:r];
			alt { wire <-= cp => ; * => ; }
			wire = nil;
		}
		if(sys->write(dst, buf, r) != r)
			break;
	}
}

# a signer and a user certified by it, as createsignerkey and
# mkauthinfo make them
genai(): ref Keyring->Authinfo
{
	t0 := sys->millisec();
	# RSA, whose primes are quick to find; the Diffie-Hellman group is
	# RFC 2409's second (1024 bits, generator 2), so no safe prime has
	# to be searched for here
	signer := kr->genSK("rsa", "signer", 512);
	if(signer == nil)
		fail(sys->sprint("genSK: %r"));
	ai := ref Keyring->Authinfo;
	ai.alpha = IPint.inttoip(2);
	ai.p = IPint.strtoip(
		"FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"+
		"29024E088A67CC74020BBEA63B139B22514A08798E3404DD"+
		"EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"+
		"E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"+
		"EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE65381"+
		"FFFFFFFFFFFFFFFF", 16);
	ai.spk = kr->sktopk(signer);
	ai.mysk = kr->genSKfromPK(ai.spk, "inferno");
	ai.mypk = kr->sktopk(ai.mysk);
	pkbuf := array of byte kr->pktostr(ai.mypk);
	state := kr->sha1(pkbuf, len pkbuf, nil, nil);
	ai.cert = kr->sign(signer, 0, state, "sha1");
	sys->print("ssltest: keys made in %d ms\n", sys->millisec()-t0);
	return ai;
}

hex(b: array of byte): string
{
	s := "";
	for(i := 0; i < len b; i++)
		s += sys->sprint("%.2ux", int b[i]);
	return s;
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "ssltest: %s\n", s);
	killgrp();
	raise "fail:ssltest";
}
