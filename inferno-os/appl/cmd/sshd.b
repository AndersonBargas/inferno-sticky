implement Sshd;

# sshd: an SSH-2 server for Inferno (RFC 4253, 4252, 4254).
#
# One suite, what the kernel's Keyring already does: key exchange
# curve25519-sha256 (RFC 8731), host key ecdsa-sha2-nistp256 (RFC 5656),
# cipher aes128-gcm@openssh.com (RFC 5647).  Users log in with the
# password in /data/ssh/password or a key in /data/ssh/authorized_keys
# (ecdsa-sha2-nistp256); any user name is taken.  A session runs the
# Inferno sh: `shell' gives sh -i, `exec' sh -c.  With a pty the server
# does the line editing (echo, erase, ^U, ^C, ^D), since Inferno has no
# terminal line discipline on a pipe.
#
#	sshd [-v] [-a addr] [-d dir]
#
# addr defaults to tcp!*!22, dir to /data/ssh (hostkey, password,
# authorized_keys).  Behind a Cloudflare Tunnel: a route to ssh://localhost:22.

include "sys.m";
	sys: Sys;
	FD: import sys;
include "draw.m";
include "arg.m";
include "keyring.m";
	keyring: Keyring;
include "encoding.m";
	base64: Encoding;
include "string.m";
	str: String;
include "sh.m";

Sshd: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

VERSION: con "SSH-2.0-InfernoSSH_1.0";

# message numbers
DISCONNECT: con 1;
IGNORE: con 2;
UNIMPLEMENTED: con 3;
DEBUG: con 4;
SERVICE_REQUEST: con 5;
SERVICE_ACCEPT: con 6;
KEXINIT: con 20;
NEWKEYS: con 21;
KEX_ECDH_INIT: con 30;
KEX_ECDH_REPLY: con 31;
USERAUTH_REQUEST: con 50;
USERAUTH_FAILURE: con 51;
USERAUTH_SUCCESS: con 52;
USERAUTH_BANNER: con 53;
USERAUTH_PK_OK: con 60;
GLOBAL_REQUEST: con 80;
REQUEST_FAILURE: con 82;
CHANNEL_OPEN: con 90;
CHANNEL_OPEN_CONFIRMATION: con 91;
CHANNEL_OPEN_FAILURE: con 92;
CHANNEL_WINDOW_ADJUST: con 93;
CHANNEL_DATA: con 94;
CHANNEL_EXTENDED_DATA: con 95;
CHANNEL_EOF: con 96;
CHANNEL_CLOSE: con 97;
CHANNEL_REQUEST: con 98;
CHANNEL_SUCCESS: con 99;
CHANNEL_FAILURE: con 100;

KEXALG: con "curve25519-sha256,curve25519-sha256@libssh.org";
HOSTALG: con "ecdsa-sha2-nistp256";
CIPHER: con "aes128-gcm@openssh.com";
MAC: con "hmac-sha2-256";	# not used with GCM, but it has to be agreed

MAXPACKET: con 35000;
WINDOW: con 64*1024;
CHANPACKET: con 16*1024;

stderr: ref FD;
verbose := 0;
dir := "/data/ssh";
hostpriv, hostpub: array of byte;	# P-256: 32 bytes, 65 bytes
fails := 0;
failock: chan of int;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);
	keyring = load Keyring Keyring->PATH;
	base64 = load Encoding Encoding->BASE64PATH;
	str = load String String->PATH;
	arg := load Arg Arg->PATH;
	if(keyring == nil || base64 == nil || str == nil || arg == nil)
		fatal(sys->sprint("cannot load a module: %r"));
	addr := "tcp!*!22";
	arg->init(argv);
	arg->setusage("sshd [-v] [-a addr] [-d dir]");
	while((o := arg->opt()) != 0)
		case o {
		'v' =>	verbose++;
		'a' =>	addr = arg->earg();
		'd' =>	dir = arg->earg();
		* =>	arg->usage();
		}
	failock = chan[1] of int;
	err := loadhostkey();
	if(err != nil)
		fatal(err);
	if(readpass() == nil && readkeys() == nil)
		log(sys->sprint("no password (%s/password, 8 characters or more) and no authorized_keys: nobody can log in", dir));
	(ok, c) := sys->announce(addr);
	if(ok < 0)
		fatal(sys->sprint("announce %s: %r", addr));
	log(sys->sprint("listening on %s, host key %s", addr, fingerprint(hostblob())));
	sys->pctl(Sys->NEWPGRP, nil);
	for(;;){
		(lok, nc) := sys->listen(c);
		if(lok < 0)
			fatal(sys->sprint("listen: %r"));
		dfd := sys->open(nc.dir + "/data", Sys->ORDWR);
		if(dfd == nil){
			log(sys->sprint("open %s/data: %r", nc.dir));
			continue;
		}
		spawn conn(dfd, remote(nc.dir));
	}
}

remote(d: string): string
{
	fd := sys->open(d + "/remote", Sys->OREAD);
	if(fd == nil)
		return "?";
	b := array[64] of byte;
	n := sys->read(fd, b, len b);
	if(n <= 0)
		return "?";
	s := string b[0:n];
	while(len s > 0 && (s[len s-1] == '\n' || s[len s-1] == ' '))
		s = s[0:len s-1];
	return s;
}

fatal(s: string)
{
	sys->fprint(stderr, "sshd: %s\n", s);
	raise "fail:error";
}

log(s: string)
{
	sys->fprint(stderr, "sshd: %s\n", s);
}

dbg(s: string)
{
	if(verbose)
		log(s);
}

#
# keys and secrets on /data
#

loadhostkey(): string
{
	f := dir + "/hostkey";
	fd := sys->open(f, Sys->OREAD);
	if(fd != nil){
		b := array[97+1] of byte;
		n := sys->read(fd, b, len b);
		if(n == 97 && b[32] == byte 4){
			hostpriv = b[0:32];
			hostpub = b[32:97];
			return nil;
		}
		return f + ": not a host key (32-byte P-256 key and its 65-byte point)";
	}
	# the first run makes one
	mkdir(dir);
	(priv, pt) := keyring->p256_keygen();
	pub := keyring->p256_point_bytes(pt);
	if(priv == nil || pub == nil || len pub != 65)
		return "cannot make a P-256 key";
	fd = sys->create(f, Sys->OWRITE, 8r600);
	if(fd == nil)
		return sys->sprint("create %s: %r", f);
	b := array[97] of byte;
	b[0:] = priv;
	b[32:] = pub;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("write %s: %r", f);
	hostpriv = priv;
	hostpub = pub;
	log("made a new host key in " + f);
	return nil;
}

mkdir(d: string)
{
	(ok, nil) := sys->stat(d);
	if(ok >= 0)
		return;
	fd := sys->create(d, Sys->OREAD, Sys->DMDIR | 8r700);
	fd = nil;
}

readfile(f: string, max: int): array of byte
{
	fd := sys->open(f, Sys->OREAD);
	if(fd == nil)
		return nil;
	b := array[max] of byte;
	o := 0;
	while(o < len b){
		n := sys->read(fd, b[o:], len b - o);
		if(n <= 0)
			break;
		o += n;
	}
	return b[0:o];
}

readpass(): string
{
	b := readfile(dir + "/password", 256);
	if(b == nil)
		return nil;
	s := string b;
	while(len s > 0 && (s[len s-1] == '\n' || s[len s-1] == '\r' || s[len s-1] == ' '))
		s = s[0:len s-1];
	if(len s < 8)
		return nil;
	return s;
}

# authorized_keys: lines "alg base64 [comment]"; key blobs
readkeys(): list of array of byte
{
	b := readfile(dir + "/authorized_keys", 64*1024);
	if(b == nil)
		return nil;
	keys: list of array of byte;
	(nil, lines) := sys->tokenize(string b, "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " \t\r");
		if(n < 2 || (hd f)[0] == '#')
			continue;
		k := base64->dec(hd tl f);
		if(k != nil)
			keys = k :: keys;
	}
	return keys;
}

#
# wire encoding
#

Buf: adt {
	a:	array of byte;
	n:	int;

	new:	fn(): ref Buf;
	grow:	fn(b: self ref Buf, n: int);
	byte_:	fn(b: self ref Buf, v: int);
	u32:	fn(b: self ref Buf, v: int);
	bytes:	fn(b: self ref Buf, a: array of byte);
	str:	fn(b: self ref Buf, a: array of byte);
	sstr:	fn(b: self ref Buf, s: string);
	mpint:	fn(b: self ref Buf, a: array of byte);
	data:	fn(b: self ref Buf): array of byte;
};

Buf.new(): ref Buf
{
	return ref Buf(array[256] of byte, 0);
}

Buf.grow(b: self ref Buf, n: int)
{
	if(b.n + n <= len b.a)
		return;
	m := 2*len b.a;
	while(m < b.n + n)
		m *= 2;
	na := array[m] of byte;
	na[0:] = b.a[0:b.n];
	b.a = na;
}

Buf.byte_(b: self ref Buf, v: int)
{
	b.grow(1);
	b.a[b.n++] = byte v;
}

Buf.u32(b: self ref Buf, v: int)
{
	b.grow(4);
	b.a[b.n] = byte (v>>24);
	b.a[b.n+1] = byte (v>>16);
	b.a[b.n+2] = byte (v>>8);
	b.a[b.n+3] = byte v;
	b.n += 4;
}

Buf.bytes(b: self ref Buf, a: array of byte)
{
	b.grow(len a);
	b.a[b.n:] = a;
	b.n += len a;
}

Buf.str(b: self ref Buf, a: array of byte)
{
	b.u32(len a);
	b.bytes(a);
}

Buf.sstr(b: self ref Buf, s: string)
{
	b.str(array of byte s);
}

# an unsigned big-endian number as mpint
Buf.mpint(b: self ref Buf, a: array of byte)
{
	i := 0;
	while(i < len a && a[i] == byte 0)
		i++;
	a = a[i:];
	if(len a > 0 && int a[0] & 16r80){
		b.u32(len a + 1);
		b.byte_(0);
		b.bytes(a);
	}else
		b.str(a);
}

Buf.data(b: self ref Buf): array of byte
{
	return b.a[0:b.n];
}

# reading a message
Rd: adt {
	a:	array of byte;
	o:	int;
	bad:	int;

	byte_:	fn(r: self ref Rd): int;
	u32:	fn(r: self ref Rd): int;
	bool:	fn(r: self ref Rd): int;
	str:	fn(r: self ref Rd): array of byte;
	sstr:	fn(r: self ref Rd): string;
};

Rd.byte_(r: self ref Rd): int
{
	if(r.o >= len r.a){
		r.bad = 1;
		return 0;
	}
	return int r.a[r.o++];
}

Rd.bool(r: self ref Rd): int
{
	return r.byte_() != 0;
}

Rd.u32(r: self ref Rd): int
{
	if(r.o + 4 > len r.a){
		r.bad = 1;
		return 0;
	}
	v := (int r.a[r.o]<<24) | (int r.a[r.o+1]<<16) | (int r.a[r.o+2]<<8) | int r.a[r.o+3];
	r.o += 4;
	return v;
}

Rd.str(r: self ref Rd): array of byte
{
	n := r.u32();
	if(r.bad || n < 0 || r.o + n > len r.a){
		r.bad = 1;
		return array[0] of byte;
	}
	s := r.a[r.o:r.o+n];
	r.o += n;
	return s;
}

Rd.sstr(r: self ref Rd): string
{
	return string r.str();
}

g32(a: array of byte, o: int): int
{
	return (int a[o]<<24) | (int a[o+1]<<16) | (int a[o+2]<<8) | int a[o+3];
}

sha256(parts: list of array of byte): array of byte
{
	st: ref Keyring->DigestState;
	for(; parts != nil; parts = tl parts)
		st = keyring->sha256(hd parts, len hd parts, nil, st);
	d := array[Keyring->SHA256dlen] of byte;
	keyring->sha256(array[0] of byte, 0, d, st);
	return d;
}

random(n: int): array of byte
{
	b := array[n] of byte;
	fd := sys->open("/dev/random", Sys->OREAD);
	if(fd == nil || sys->read(fd, b, n) != n)
		raise "fail:no /dev/random";
	return b;
}

hostblob(): array of byte
{
	b := Buf.new();
	b.sstr("ecdsa-sha2-nistp256");
	b.sstr("nistp256");
	b.str(hostpub);
	return b.data();
}

fingerprint(blob: array of byte): string
{
	s := base64->enc(sha256(blob :: nil));
	while(len s > 0 && s[len s-1] == '=')
		s = s[0:len s-1];
	return "SHA256:" + s;
}

#
# the binary packet protocol, with aes128-gcm@openssh.com once keyed
#

Dir: adt {
	key:	array of byte;	# nil: no encryption yet
	salt:	array of byte;	# 4 bytes of the IV
	ctr:	big;	# the invocation counter, the IV's other 8 bytes
	seq:	int;
};

nonce(d: ref Dir): array of byte
{
	iv := array[12] of byte;
	iv[0:] = d.salt;
	c := d.ctr;
	for(i := 11; i >= 4; i--){
		iv[i] = byte c;
		c >>= 8;
	}
	return iv;
}

Conn: adt {
	fd:	ref FD;
	tx:	ref Dir;
	rx:	ref Dir;
	wlock:	chan of int;
};

sendpkt(c: ref Conn, payload: array of byte): int
{
	c.wlock <-= 1;
	r := sendpkt0(c, payload);
	<-c.wlock;
	return r;
}

sendpkt0(c: ref Conn, payload: array of byte): int
{
	d := c.tx;
	bs := 8;
	hdr := 5;	# length and padding length
	if(d.key != nil){
		bs = 16;
		hdr = 1;	# the length is not encrypted (it is the AAD)
	}
	pad := bs - (hdr + len payload) % bs;
	if(pad < 4)
		pad += bs;
	plen := 1 + len payload + pad;
	p := array[4 + plen] of byte;
	p[0] = byte (plen>>24);
	p[1] = byte (plen>>16);
	p[2] = byte (plen>>8);
	p[3] = byte plen;
	p[4] = byte pad;
	p[5:] = payload;
	p[5+len payload:] = random(pad);
	out: array of byte;
	if(d.key == nil)
		out = p;
	else{
		(ct, tag) := keyring->aesgcmencrypt(keyring->aesgcmsetup(d.key, nonce(d)), p[4:], p[0:4]);
		d.ctr++;
		out = array[4 + len ct + len tag] of byte;
		out[0:] = p[0:4];
		out[4:] = ct;
		out[4+len ct:] = tag;
	}
	d.seq++;
	if(sys->write(c.fd, out, len out) != len out)
		return -1;
	return 0;
}

# buffered reads from the connection
In: adt {
	fd:	ref FD;
	buf:	array of byte;
	o, n:	int;
};

readn(in: ref In, n: int): array of byte
{
	r := array[n] of byte;
	got := 0;
	while(got < n){
		if(in.o == in.n){
			in.o = 0;
			in.n = sys->read(in.fd, in.buf, len in.buf);
			if(in.n <= 0){
				in.n = 0;
				return nil;
			}
		}
		k := in.n - in.o;
		if(k > n - got)
			k = n - got;
		r[got:] = in.buf[in.o:in.o+k];
		in.o += k;
		got += k;
	}
	return r;
}

readline(in: ref In): string
{
	s := "";
	for(;;){
		b := readn(in, 1);
		if(b == nil)
			return nil;
		if(b[0] == byte '\n')
			break;
		if(len s > 255)
			return nil;
		s[len s] = int b[0];
	}
	if(len s > 0 && s[len s-1] == '\r')
		s = s[0:len s-1];
	return s;
}

recvpkt(in: ref In, d: ref Dir): (array of byte, string)
{
	l := readn(in, 4);
	if(l == nil)
		return (nil, "connection closed");
	plen := g32(l, 0);
	if(plen < 5 || plen > MAXPACKET)
		return (nil, sys->sprint("bad packet length %d", plen));
	p: array of byte;
	if(d.key == nil){
		p = readn(in, plen);
		if(p == nil)
			return (nil, "connection closed");
	}else{
		if(plen % 16)
			return (nil, "bad packet length");
		ct := readn(in, plen + 16);
		if(ct == nil)
			return (nil, "connection closed");
		p = keyring->aesgcmdecrypt(keyring->aesgcmsetup(d.key, nonce(d)), ct[0:plen], l, ct[plen:]);
		if(p == nil)
			return (nil, "bad packet tag");
		d.ctr++;
	}
	d.seq++;
	pad := int p[0];
	if(pad < 4 || 1 + pad > len p)
		return (nil, "bad padding");
	return (p[1:len p - pad], nil);
}

#
# a connection
#

Kex: adt {
	vc, vs:	array of byte;
	ic, is:	array of byte;
	sessionid:	array of byte;
	ntx, nrx:	ref Dir;	# keys waiting for NEWKEYS
};

Chan: adt {
	id:	int;	# the client's number for it
	rwin:	int;	# what the client lets us send
	rmax:	int;
	lwin:	int;	# what we let it send, not yet given back
	pty:	int;
	started:	int;
	stdin:	ref FD;	# to sh
	ctl:	ref FD;	# /prog/n/ctl of sh's group
	line:	array of byte;	# the line being edited (pty)
	pend:	list of array of byte;	# output waiting for window
	eof, closed:	int;
};

Ev: adt {
	pick {
	Pkt =>
		p:	array of byte;
		err:	string;
	Out =>
		a:	array of byte;	# nil: sh is gone
	}
};

conn(fd: ref FD, who: string)
{
	c := ref Conn(fd, ref Dir(nil, nil, big 0, 0), ref Dir(nil, nil, big 0, 0), chan[1] of int);
	in := ref In(fd, array[8192] of byte, 0, 0);
	{
		conn1(c, in, who);
	}exception e{
	"*" =>
		log(who + ": " + e);
	}
}

conn1(c: ref Conn, in: ref In, who: string)
{
	vs := array of byte VERSION;
	b := array of byte (VERSION + "\r\n");
	sys->write(c.fd, b, len b);
	vc: string;
	for(i := 0; i < 20; i++){
		vc = readline(in);
		if(vc == nil)
			return;
		if(str->prefix("SSH-", vc))
			break;
	}
	if(!str->prefix("SSH-2.0-", vc) && !str->prefix("SSH-1.99-", vc)){
		log(who + ": not SSH-2: " + vc);
		return;
	}
	dbg(who + ": " + vc);
	kx := ref Kex(array of byte vc, vs, nil, nil, nil, nil, nil);

	evc := chan of ref Ev;
	rxkeys := chan of ref Dir;
	spawn reader(in, c.rx, evc, rxkeys);

	kx.is = kexinit();
	sendpkt(c, kx.is);

	authed := 0;
	user := "";
	ch: ref Chan;
	outc := chan of ref Ev;
	for(;;){
		ev: ref Ev;
		alt {
		ev = <-evc =>	;
		ev = <-outc =>	;
		}
		pick e := ev {
		Out =>
			if(ch == nil)
				continue;
			if(e.a == nil){
				closechan(c, ch, 0);
				continue;
			}
			a := e.a;
			if(ch.pty)
				a = crlf(a);
			ch.pend = append(ch.pend, a);
			flushchan(c, ch);
			continue;
		Pkt =>
			if(e.err != nil){
				dbg(who + ": " + e.err);
				if(ch != nil && ch.ctl != nil)
					sys->fprint(ch.ctl, "killgrp");
				return;
			}
			p := e.p;
			if(len p == 0)
				continue;
			r := ref Rd(p, 1, 0);
			case int p[0] {
			KEXINIT =>
				kx.ic = p;
				err := kex(c, kx, evc, rxkeys);
				if(err != nil){
					disconnect(c, 3, err);
					log(who + ": key exchange: " + err);
					return;
				}
			SERVICE_REQUEST =>
				s := r.sstr();
				if(s != "ssh-userauth" && s != "ssh-connection" || s == "ssh-connection" && !authed){
					disconnect(c, 7, "no such service");
					return;
				}
				o := Buf.new();
				o.byte_(SERVICE_ACCEPT);
				o.sstr(s);
				sendpkt(c, o.data());
			USERAUTH_REQUEST =>
				if(authed)
					continue;	# RFC 4252: ignored after success
				(ok, u) := userauth(c, r, kx.sessionid, who);
				if(ok){
					authed = 1;
					user = u;
					log(sys->sprint("%s: %s logged in", who, user));
				}
			GLOBAL_REQUEST =>
				r.sstr();
				if(r.bool()){
					o := Buf.new();
					o.byte_(REQUEST_FAILURE);
					sendpkt(c, o.data());
				}
			CHANNEL_OPEN =>
				typ := r.sstr();
				sender := r.u32();
				win := r.u32();
				max := r.u32();
				if(!authed || typ != "session" || ch != nil){
					o := Buf.new();
					o.byte_(CHANNEL_OPEN_FAILURE);
					o.u32(sender);
					o.u32(1);	# administratively prohibited
					o.sstr("one session channel only");
					o.sstr("");
					sendpkt(c, o.data());
					continue;
				}
				if(max > CHANPACKET || max <= 0)
					max = CHANPACKET;
				ch = ref Chan(sender, win, max, WINDOW, 0, 0, nil, nil, array[0] of byte, nil, 0, 0);
				o := Buf.new();
				o.byte_(CHANNEL_OPEN_CONFIRMATION);
				o.u32(sender);
				o.u32(0);
				o.u32(WINDOW);
				o.u32(CHANPACKET);
				sendpkt(c, o.data());
			CHANNEL_REQUEST =>
				r.u32();
				typ := r.sstr();
				want := r.bool();
				ok := 0;
				if(ch != nil && !ch.closed)
				case typ {
				"pty-req" =>
					ch.pty = 1;
					ok = 1;
				"env" or "window-change" or "x11-req" or "auth-agent-req@openssh.com" =>
					ok = typ == "env" || typ == "window-change";
				"shell" or "exec" =>
					if(!ch.started){
						cmd: string;
						if(typ == "exec")
							cmd = r.sstr();
						ok = startsh(ch, cmd, outc, who);
					}
				}
				if(want){
					o := Buf.new();
					if(ok)
						o.byte_(CHANNEL_SUCCESS);
					else
						o.byte_(CHANNEL_FAILURE);
					o.u32(ch.id);
					sendpkt(c, o.data());
				}
			CHANNEL_DATA =>
				r.u32();
				d := r.str();
				if(ch == nil || r.bad)
					continue;
				ch.lwin -= len d;
				input(c, ch, d);
				# give the window back as it is used: sh takes lines quickly
				if(ch.lwin < WINDOW/2){
					o := Buf.new();
					o.byte_(CHANNEL_WINDOW_ADJUST);
					o.u32(ch.id);
					o.u32(WINDOW - ch.lwin);
					ch.lwin = WINDOW;
					sendpkt(c, o.data());
				}
			CHANNEL_WINDOW_ADJUST =>
				r.u32();
				n := r.u32();
				if(ch != nil){
					ch.rwin += n;
					flushchan(c, ch);
				}
			CHANNEL_EOF =>
				if(ch != nil)
					ch.stdin = nil;	# sh reads EOF
			CHANNEL_CLOSE =>
				if(ch != nil){
					if(ch.ctl != nil)
						sys->fprint(ch.ctl, "killgrp");
					if(!ch.closed){
						o := Buf.new();
						o.byte_(CHANNEL_CLOSE);
						o.u32(ch.id);
						sendpkt(c, o.data());
					}
					ch = nil;
				}
			DISCONNECT =>
				if(ch != nil && ch.ctl != nil)
					sys->fprint(ch.ctl, "killgrp");
				dbg(who + ": disconnected");
				return;
			IGNORE or DEBUG or UNIMPLEMENTED or
			CHANNEL_EXTENDED_DATA or CHANNEL_SUCCESS or CHANNEL_FAILURE =>
				;
			* =>
				o := Buf.new();
				o.byte_(UNIMPLEMENTED);
				o.u32(c.rx.seq - 1);
				sendpkt(c, o.data());
			}
		}
	}
}

reader(in: ref In, d: ref Dir, evc: chan of ref Ev, rxkeys: chan of ref Dir)
{
	for(;;){
		(p, err) := recvpkt(in, d);
		evc <-= ref Ev.Pkt(p, err);
		if(err != nil)
			return;
		if(len p > 0 && int p[0] == NEWKEYS){
			# what follows comes under the new keys
			nd := <-rxkeys;
			d.key = nd.key;
			d.salt = nd.salt;
			d.ctr = nd.ctr;
		}
	}
}

append(l: list of array of byte, a: array of byte): list of array of byte
{
	if(l == nil)
		return a :: nil;
	return hd l :: append(tl l, a);
}

disconnect(c: ref Conn, code: int, why: string)
{
	o := Buf.new();
	o.byte_(DISCONNECT);
	o.u32(code);
	o.sstr(why);
	o.sstr("");
	sendpkt(c, o.data());
}

#
# key exchange: curve25519-sha256, ecdsa-sha2-nistp256, aes128-gcm
#

kexinit(): array of byte
{
	o := Buf.new();
	o.byte_(KEXINIT);
	o.bytes(random(16));
	o.sstr(KEXALG);
	o.sstr(HOSTALG);
	o.sstr(CIPHER);
	o.sstr(CIPHER);
	o.sstr(MAC);
	o.sstr(MAC);
	o.sstr("none");
	o.sstr("none");
	o.sstr("");
	o.sstr("");
	o.byte_(0);
	o.u32(0);
	return o.data();
}

# the first of the client's names we also speak
agree(client: string, ours: string): string
{
	(nil, cl) := sys->tokenize(client, ",");
	(nil, ol) := sys->tokenize(ours, ",");
	for(; cl != nil; cl = tl cl)
		for(l := ol; l != nil; l = tl l)
			if(hd l == hd cl)
				return hd cl;
	return nil;
}

kex(c: ref Conn, kx: ref Kex, evc: chan of ref Ev, rxkeys: chan of ref Dir): string
{
	r := ref Rd(kx.ic, 17, 0);
	kexalg := agree(r.sstr(), KEXALG);
	hostalg := agree(r.sstr(), HOSTALG);
	c1 := agree(r.sstr(), CIPHER);
	c2 := agree(r.sstr(), CIPHER);
	m1 := agree(r.sstr(), MAC);
	m2 := agree(r.sstr(), MAC);
	z1 := agree(r.sstr(), "none");
	z2 := agree(r.sstr(), "none");
	r.sstr();
	r.sstr();
	follows := r.bool();
	if(r.bad)
		return "bad KEXINIT";
	if(kexalg == nil || hostalg == nil || c1 == nil || c2 == nil || z1 == nil || z2 == nil)
		return "no common algorithms (this server speaks " + KEXALG + ", " + HOSTALG + ", " + CIPHER + ")";
	m1 = m2 = nil;
	if(kx.is == nil){
		# a rekey the client started: our KEXINIT goes now
		kx.is = kexinit();
		sendpkt(c, kx.is);
	}

	# KEX_ECDH_INIT
	p: array of byte;
	for(;;){
		ev := <-evc;
		pick e := ev {
		Pkt =>
			if(e.err != nil)
				return e.err;
			p = e.p;
		Out =>
			continue;	# cannot happen during the first exchange
		}
		if(len p > 0 && int p[0] == KEX_ECDH_INIT && follows){
			follows = 0;	# a guessed packet: our algorithms are the only ones, so it is right
		}
		if(len p > 0 && int p[0] == KEX_ECDH_INIT)
			break;
		if(len p > 0 && (int p[0] == IGNORE || int p[0] == DEBUG))
			continue;
		return sys->sprint("expected KEX_ECDH_INIT, got message %d", int p[0]);
	}
	r = ref Rd(p, 1, 0);
	qc := r.str();
	if(r.bad || len qc != 32)
		return "bad client key";
	priv := random(32);
	qs := keyring->x25519_base(priv);
	k := keyring->x25519(priv, qc);
	if(k == nil)
		return "bad shared secret";
	ks := hostblob();
	h := Buf.new();
	h.str(kx.vc);
	h.str(kx.vs);
	h.str(kx.ic);
	h.str(kx.is);
	h.str(ks);
	h.str(qc);
	h.str(qs);
	h.mpint(k);
	hh := sha256(h.data() :: nil);
	if(kx.sessionid == nil)
		kx.sessionid = hh;

	sig := keyring->p256_ecdsa_sign(hostpriv, sha256(hh :: nil));
	if(sig == nil || len sig != 64)
		return "cannot sign";
	rs := Buf.new();
	rs.mpint(sig[0:32]);
	rs.mpint(sig[32:64]);
	sb := Buf.new();
	sb.sstr("ecdsa-sha2-nistp256");
	sb.str(rs.data());

	o := Buf.new();
	o.byte_(KEX_ECDH_REPLY);
	o.str(ks);
	o.str(qs);
	o.str(sb.data());
	sendpkt(c, o.data());

	# keys: HASH(K || H || letter || session_id)
	kb := Buf.new();
	kb.mpint(k);
	km := kb.data();
	derive := array[4] of array of byte;
	for(i := 0; i < 4; i++)
		derive[i] = sha256(km :: hh :: array[] of {byte ('A'+i)} :: kx.sessionid :: nil);
	# A: IV c->s, B: IV s->c, C: key c->s, D: key s->c
	nrx := ref Dir(derive[2][0:16], derive[0][0:4], big 0, 0);
	nrx.ctr = getbig(derive[0][4:12]);
	ntx := ref Dir(derive[3][0:16], derive[1][0:4], big 0, 0);
	ntx.ctr = getbig(derive[1][4:12]);

	o = Buf.new();
	o.byte_(NEWKEYS);
	c.wlock <-= 1;
	sendpkt0(c, o.data());
	c.tx.key = ntx.key;
	c.tx.salt = ntx.salt;
	c.tx.ctr = ntx.ctr;
	<-c.wlock;

	# the client's NEWKEYS; the reader then waits for the keys
	for(;;){
		ev := <-evc;
		pick e := ev {
		Pkt =>
			if(e.err != nil)
				return e.err;
			p = e.p;
		Out =>
			continue;
		}
		if(len p > 0 && int p[0] == NEWKEYS)
			break;
		if(len p > 0 && (int p[0] == IGNORE || int p[0] == DEBUG))
			continue;
		return sys->sprint("expected NEWKEYS, got message %d", int p[0]);
	}
	rxkeys <-= nrx;
	kx.is = nil;	# the next KEXINIT is the client's
	return nil;
}

getbig(a: array of byte): big
{
	v := big 0;
	for(i := 0; i < len a; i++)
		v = (v << 8) | big a[i];
	return v;
}

#
# user authentication: password or ecdsa-sha2-nistp256 key
#

userauth(c: ref Conn, r: ref Rd, sid: array of byte, who: string): (int, string)
{
	user := r.sstr();
	service := r.sstr();
	method := r.sstr();
	if(r.bad)
		return (0, nil);
	case method {
	"password" =>
		r.bool();
		pw := r.str();
		want := readpass();
		if(want != nil && !r.bad && ctcmp(pw, array of byte want)){
			success(c);
			return (1, user);
		}
		failed(c, who, user);
	"publickey" =>
		hassig := r.bool();
		alg := r.sstr();
		blob := r.str();
		if(r.bad || alg != "ecdsa-sha2-nistp256" || !authorized(blob)){
			authfail(c);
			return (0, nil);
		}
		if(!hassig){
			o := Buf.new();
			o.byte_(USERAUTH_PK_OK);
			o.sstr(alg);
			o.str(blob);
			sendpkt(c, o.data());
			return (0, nil);
		}
		sig := r.str();
		m := Buf.new();
		m.str(sid);
		m.byte_(USERAUTH_REQUEST);
		m.sstr(user);
		m.sstr(service);
		m.sstr("publickey");
		m.byte_(1);
		m.sstr(alg);
		m.str(blob);
		if(!r.bad && verifyecdsa(blob, sig, m.data())){
			success(c);
			return (1, user);
		}
		failed(c, who, user);
	* =>
		authfail(c);
	}
	return (0, nil);
}

success(c: ref Conn)
{
	o := Buf.new();
	o.byte_(USERAUTH_SUCCESS);
	sendpkt(c, o.data());
	failock <-= 1;
	fails = 0;
	<-failock;
}

# a wrong password or signature: slower each time
failed(c: ref Conn, who, user: string)
{
	failock <-= 1;
	f := ++fails;
	<-failock;
	log(sys->sprint("%s: %s failed to log in", who, user));
	d := 2000;
	if(f > 5)
		d = 30000;
	sys->sleep(d);
	authfail(c);
}

authfail(c: ref Conn)
{
	o := Buf.new();
	o.byte_(USERAUTH_FAILURE);
	m := "";
	if(readkeys() != nil)
		m = "publickey";
	if(readpass() != nil){
		if(m != nil)
			m += ",";
		m += "password";
	}
	if(m == nil)
		m = "publickey";
	o.sstr(m);
	o.byte_(0);
	sendpkt(c, o.data());
}

authorized(blob: array of byte): int
{
	for(l := readkeys(); l != nil; l = tl l)
		if(len hd l == len blob && ctcmp(hd l, blob))
			return 1;
	return 0;
}

verifyecdsa(blob, sig, msg: array of byte): int
{
	kr := ref Rd(blob, 0, 0);
	if(kr.sstr() != "ecdsa-sha2-nistp256" || kr.sstr() != "nistp256")
		return 0;
	q := kr.str();
	if(kr.bad || len q != 65)
		return 0;
	sr := ref Rd(sig, 0, 0);
	if(sr.sstr() != "ecdsa-sha2-nistp256")
		return 0;
	rs := ref Rd(sr.str(), 0, 0);
	ra := rs.str();
	sa := rs.str();
	if(sr.bad || rs.bad)
		return 0;
	rsig := array[64] of {* => byte 0};
	if(!put32(rsig, 0, ra) || !put32(rsig, 32, sa))
		return 0;
	pt := keyring->p256_make_point(q);
	if(pt == nil)
		return 0;
	return keyring->p256_ecdsa_verify(pt, sha256(msg :: nil), rsig) == 1;
}

# an mpint into 32 bytes, right-aligned
put32(dst: array of byte, o: int, a: array of byte): int
{
	while(len a > 0 && a[0] == byte 0)
		a = a[1:];
	if(len a > 32)
		return 0;
	dst[o+32-len a:] = a;
	return 1;
}

ctcmp(a, b: array of byte): int
{
	d := len a ^ len b;
	for(i := 0; i < len b; i++){
		x := 0;
		if(i < len a)
			x = int a[i];
		d |= x ^ int b[i];
	}
	return d == 0;
}

#
# the session: Inferno's sh on pipes
#

startsh(ch: ref Chan, cmd: string, outc: chan of ref Ev, who: string): int
{
	inp := array[2] of ref FD;
	outp := array[2] of ref FD;
	if(sys->pipe(inp) < 0 || sys->pipe(outp) < 0)
		return 0;
	pidc := chan of int;
	spawn runsh(inp[1], outp[1], cmd, pidc);
	inp[1] = nil;
	outp[1] = nil;
	pid := <-pidc;
	if(pid < 0)
		return 0;
	ch.ctl = sys->open(sys->sprint("/prog/%d/ctl", pid), Sys->OWRITE);
	ch.stdin = inp[0];
	ch.started = 1;
	spawn shreader(outp[0], outc);
	if(cmd == nil)
		dbg(who + ": shell");
	else
		dbg(who + ": exec " + cmd);
	return 1;
}

runsh(in, out: ref FD, cmd: string, pidc: chan of int)
{
	sys->pctl(Sys->NEWPGRP|Sys->FORKNS|Sys->FORKENV, nil);
	sh := load Command "/dis/sh.dis";
	if(sh == nil){
		pidc <-= -1;
		return;
	}
	pidc <-= sys->pctl(0, nil);
	sys->pctl(Sys->NEWFD, in.fd :: out.fd :: nil);
	sys->dup(in.fd, 0);
	sys->dup(out.fd, 1);
	sys->dup(out.fd, 2);
	in = out = nil;
	sys->pctl(Sys->NEWFD, 0 :: 1 :: 2 :: nil);
	if(cmd == nil)
		sh->init(nil, "sh" :: "-i" :: nil);
	else
		sh->init(nil, "sh" :: "-c" :: cmd :: nil);
}

shreader(fd: ref FD, outc: chan of ref Ev)
{
	b := array[4096] of byte;
	for(;;){
		n := sys->read(fd, b, len b);
		if(n <= 0)
			break;
		a := array[n] of byte;
		a[0:] = b[0:n];
		outc <-= ref Ev.Out(a);
	}
	outc <-= ref Ev.Out(nil);
}

# \n to \r\n for a terminal
crlf(a: array of byte): array of byte
{
	n := 0;
	for(i := 0; i < len a; i++)
		if(a[i] == byte '\n')
			n++;
	if(n == 0)
		return a;
	r := array[len a + n] of byte;
	j := 0;
	for(i = 0; i < len a; i++){
		if(a[i] == byte '\n')
			r[j++] = byte '\r';
		r[j++] = a[i];
	}
	return r;
}

# send what the window allows
flushchan(c: ref Conn, ch: ref Chan)
{
	while(ch.pend != nil && ch.rwin > 0 && !ch.closed){
		a := hd ch.pend;
		n := len a;
		if(n > ch.rwin)
			n = ch.rwin;
		if(n > ch.rmax)
			n = ch.rmax;
		o := Buf.new();
		o.byte_(CHANNEL_DATA);
		o.u32(ch.id);
		o.str(a[0:n]);
		sendpkt(c, o.data());
		ch.rwin -= n;
		if(n == len a)
			ch.pend = tl ch.pend;
		else
			ch.pend = a[n:] :: tl ch.pend;
	}
	if(ch.eof && ch.pend == nil && !ch.closed)
		closechan(c, ch, 1);
}

# sh is gone: exit-status, EOF, CLOSE once the output is out
closechan(c: ref Conn, ch: ref Chan, now: int)
{
	ch.eof = 1;
	if(ch.pend != nil && !now)
		return;
	if(ch.closed)
		return;
	ch.closed = 1;
	o := Buf.new();
	o.byte_(CHANNEL_REQUEST);
	o.u32(ch.id);
	o.sstr("exit-status");
	o.byte_(0);
	o.u32(0);
	sendpkt(c, o.data());
	o = Buf.new();
	o.byte_(CHANNEL_EOF);
	o.u32(ch.id);
	sendpkt(c, o.data());
	o = Buf.new();
	o.byte_(CHANNEL_CLOSE);
	o.u32(ch.id);
	sendpkt(c, o.data());
}

echo(c: ref Conn, ch: ref Chan, s: array of byte)
{
	ch.pend = append(ch.pend, s);
	flushchan(c, ch);
}

# keystrokes: without a pty they go to sh as they are; with one, the
# line is edited here and sent on Enter
input(c: ref Conn, ch: ref Chan, d: array of byte)
{
	if(!ch.pty){
		if(ch.stdin != nil)
			sys->write(ch.stdin, d, len d);
		return;
	}
	for(i := 0; i < len d; i++){
		b := int d[i];
		case b {
		'\r' or '\n' =>
			if(b == '\n' && i > 0 && d[i-1] == byte '\r')
				continue;
			echo(c, ch, array of byte "\r\n");
			l := array[len ch.line + 1] of byte;
			l[0:] = ch.line;
			l[len ch.line] = byte '\n';
			ch.line = array[0] of byte;
			if(ch.stdin != nil)
				sys->write(ch.stdin, l, len l);
		16r7F or 16r08 =>
			n := len ch.line;
			if(n == 0)
				continue;
			n--;
			while(n > 0 && (int ch.line[n] & 16rC0) == 16r80)
				n--;
			ch.line = ch.line[0:n];
			echo(c, ch, array of byte "\b \b");
		16r15 =>	# ^U
			for(k := len string ch.line; k > 0; k--)
				echo(c, ch, array of byte "\b \b");
			ch.line = array[0] of byte;
		16r03 =>	# ^C: the line goes away
			ch.line = array[0] of byte;
			echo(c, ch, array of byte "^C\r\n; ");
		16r04 =>	# ^D on an empty line: end of input
			if(len ch.line == 0)
				ch.stdin = nil;
		16r1B =>	# an escape sequence (arrows, ...): skipped
			i++;
			if(i < len d && (d[i] == byte '[' || d[i] == byte 'O')){
				i++;
				while(i < len d && (int d[i] < 16r40 || int d[i] > 16r7E))
					i++;
			}
		* =>
			if(b < 16r20 && b != '\t')
				continue;
			l := array[len ch.line + 1] of byte;
			l[0:] = ch.line;
			l[len ch.line] = byte b;
			ch.line = l;
			echo(c, ch, array[] of {byte b});
		}
	}
}
