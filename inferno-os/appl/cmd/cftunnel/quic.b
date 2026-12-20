implement Transport;

# QUIC v1 (RFC 9000, 9001, 9002), the client side cloudflared needs: one
# connection to the edge over UDP, TLS 1.3 from cftls carried in CRYPTO
# frames, bidirectional streams, flow control, acknowledgements, loss
# recovery with a simple NewReno window.  The client opens stream 0 (the
# control stream); the edge opens the rest (1, 5, 9, ...).
#
# Every packet carries a 4-byte packet number; datagrams are at most
# MAXDG bytes.  No migration, no 0-RTT, no DATAGRAM frames.

include "sys.m";
	sys: Sys;
include "cftunnel.m";
include "cftls.m";
	cftls: Cftls;
	Hs, Keys: import cftls;

VERSION: con 1;
MAXDG: con 1200;
PNLEN: con 4;
ALPN: con "argotunnel";
SNI: con "quic.cftunnel.com";

# what we let the edge send
RXSTREAMWIN: con 128*1024;	# per stream; small: the Sticky has 8 MB of PSRAM for all
RXCONNWIN: con 512*1024;
MAXSTREAMS: con 100;
IDLE: con 30000;	# ms; cloudflared's MaxIdleTimeout is 5 s past its pings
PINGEVERY: con 5000;
ACKDELAY: con 20;	# ms
TICK: con 20;

# packet number spaces = cftls levels
Sinit, Shs, Sapp: con iota;

Sent: adt {
	pn:	big;
	t:	int;
	size:	int;
	elicit:	int;
	frames:	list of array of byte;	# what to send again if lost
};

Space: adt {
	tx, rx:	ref Keys;
	nextpn:	big;
	largest:	big;	# largest received, -1 none
	ranges:	list of (big, big);	# received pns, (lo, hi), highest first
	ackneeded:	int;
	ackat:	int;	# when an ACK is due
	elicited:	int;	# ack-eliciting packets since our last ACK
	sent:	list of ref Sent;	# newest first
	largestacked:	big;
	q:	list of array of byte;	# frames to send, in order
	crypto:	ref Rx;	# CRYPTO reassembly
	cryptooff:	big;	# CRYPTO offset we send next
};

# reassembly of a byte stream
Rx: adt {
	off:	big;	# delivered up to
	segs:	list of (big, array of byte);
	fin:	big;	# -1 unknown

	add:	fn(r: self ref Rx, off: big, d: array of byte): array of byte;	# returns what is now in order
};

Pend: adt {
	a:	array of byte;
	o:	int;
	rep:	chan of int;
};

St: adt {
	id:	big;
	t:	ref Tstream;
	rx:	ref Rx;
	inq:	chan of array of byte;
	rclosed:	int;
	txoff:	big;	# next offset to send
	txmax:	big;	# the peer's limit for us
	rxmax:	big;	# our limit for the peer
	consumed:	big;
	pend:	list of ref Pend;
	fin:	int;	# FIN sent
	finq:	int;	# FIN asked for
};

fd: ref Sys->FD;
incoming: chan of ref Tstream;
dgc: chan of array of byte;
tickc: chan of int;
datac: chan of (big, array of byte, chan of int);
usedc: chan of (big, int);
abortc: chan of big;
ctlc: chan of (ref Tstream, string);
connpid := -1;

sp: array of ref Space;
hs: ref Hs;
dcid, scid, odcid: array of byte;
token: array of byte;
hsdone := 0;	# handshake confirmed
established := 0;
closing := 0;
tab := array[64] of list of ref St;
ctl: ref St;
txmaxdata := big 0;	# the peer's connection limit
txdata := big 0;
rxmaxdata := big RXCONNWIN;
rxconsumed := big 0;
peerstreammax := big 0;	# initial_max_stream_data_bidi_local of the peer (for edge-opened streams)
peerctlmax := big 0;	# ..._bidi_remote (for ours)
maxstreamsrx := big MAXSTREAMS;	# edge-opened bidi streams we allow
streamsopened := big 0;
lastrx := 0;
lastping := 0;
# recovery (RFC 9002)
srtt := 0;
rttvar := 0;
minrtt := 0;
cwnd := 12000;
inflight := 0;
ssthresh := 1 << 30;
recoverystart := 0;
ptocount := 0;
lastelicit := 0;
peerackdelay := 25;
idletimeout := IDLE;
keyphase := 0;
nextapr: ref Keys;

start(nfd: ref Sys->FD, nil: string, inc: chan of ref Tstream, opt: list of string): (ref Tstream, string)
{
	sys = load Sys Sys->PATH;
	cafile: string;
	for(; opt != nil; opt = tl opt)
		if(len hd opt > 3 && (hd opt)[0:3] == "ca=")
			cafile = (hd opt)[3:];
		else if(hd opt == "debug")
			debug = 1;
	cftls = load Cftls Cftls->PATH;
	if(cftls == nil)
		return (nil, sys->sprint("quic: load %s: %r", Cftls->PATH));
	dbg("init tls");
	err := cftls->init(cafile);
	if(err != nil)
		return (nil, err);
	dbg("tls ready");
	fd = nfd;
	incoming = inc;
	dgc = chan of array of byte;
	tickc = chan of int;
	datac = chan of (big, array of byte, chan of int);
	usedc = chan of (big, int);
	abortc = chan of big;
	ctlc = chan[1] of (ref Tstream, string);
	sp = array[3] of ref Space;
	for(i := 0; i < 3; i++)
		sp[i] = ref Space(nil, nil, big 0, big -1, nil, 0, 0, 0, nil, big -1, nil, ref Rx(big 0, nil, big -1), big 0);
	dcid = random(8);
	odcid = dcid;
	scid = random(8);
	initialkeys();

	ch: array of byte;
	(hs, ch) = Hs.start(SNI, ALPN :: nil, transportparams());
	dbg(sys->sprint("client hello %d bytes", len ch));
	sendcrypto(Sinit, ch);

	owner = sys->pctl(0, nil);
	pidc := chan of int;
	spawn conn(pidc);
	connpid = <-pidc;
	(c, e) := <-ctlc;
	if(c == nil){
		stop();
		return (nil, e);
	}
	return (c, nil);
}

owner := 0;

# The connection is a process group of its own, so stop() ends it in one
# go; killing cftunnel's group (a service being stopped) does not reach
# it.  This watches the process that started the connection and ends the
# group when that one is gone.
guard(owner: int)
{
	for(;;){
		sys->sleep(3000);
		(ok, nil) := sys->stat(sys->sprint("/prog/%d/status", owner));
		if(ok < 0){
			f := sys->open(sys->sprint("/prog/%d/ctl", sys->pctl(0, nil)), Sys->OWRITE);
			if(f != nil)
				sys->fprint(f, "killgrp");
			return;
		}
	}
}

stop()
{
	if(connpid < 0)
		return;
	f := sys->open(sys->sprint("/prog/%d/ctl", connpid), Sys->OWRITE);
	if(f != nil)
		sys->fprint(f, "killgrp");
	connpid = -1;
}

random(n: int): array of byte
{
	b := array[n] of byte;
	f := sys->open("/dev/random", Sys->OREAD);
	if(f == nil || sys->read(f, b, n) != n)
		raise "fail:no /dev/random";
	return b;
}

INITSALT := array[] of {
	byte 16r38, byte 16r76, byte 16r2c, byte 16rf7, byte 16rf5, byte 16r59, byte 16r34, byte 16rb3,
	byte 16r4d, byte 16r17, byte 16r9a, byte 16re6, byte 16ra4, byte 16rc8, byte 16r0c, byte 16rad,
	byte 16rcc, byte 16rbb, byte 16r7f, byte 16r0a,
};

initialkeys()
{
	is := cftls->hkdfextract(INITSALT, dcid);
	sp[Sinit].tx = cftls->keys(cftls->hkdfexpandlabel(is, "client in", nil, 32), 1);
	sp[Sinit].rx = cftls->keys(cftls->hkdfexpandlabel(is, "server in", nil, 32), 1);
}

#
# varints and buffers
#

varlen(v: big): int
{
	if(v < big 64)
		return 1;
	if(v < big 16384)
		return 2;
	if(v < big 1073741824)
		return 4;
	return 8;
}

putvar(a: array of byte, o: int, v: big): int
{
	n := varlen(v);
	for(i := n-1; i >= 0; i--){
		a[o+i] = byte v;
		v >>= 8;
	}
	case n {
	2 =>	a[o] |= byte 16r40;
	4 =>	a[o] |= byte 16r80;
	8 =>	a[o] |= byte 16rC0;
	}
	return o + n;
}

getvar(a: array of byte, o: int): (big, int)
{
	if(o >= len a)
		return (big -1, o);
	n := 1 << (int a[o] >> 6);
	if(o+n > len a)
		return (big -1, o);
	v := big (int a[o] & 16r3F);
	for(i := 1; i < n; i++)
		v = (v << 8) | big a[o+i];
	return (v, o+n);
}

Frame: adt {
	a:	array of byte;
	n:	int;

	new:	fn(): ref Frame;
	u8:	fn(f: self ref Frame, v: int);
	var:	fn(f: self ref Frame, v: big);
	put:	fn(f: self ref Frame, d: array of byte);
	bytes:	fn(f: self ref Frame): array of byte;
};

Frame.new(): ref Frame
{
	return ref Frame(array[64] of byte, 0);
}

Frame.put(f: self ref Frame, d: array of byte)
{
	if(f.n + len d > len f.a){
		na := array[2*(f.n + len d)] of byte;
		na[0:] = f.a[0:f.n];
		f.a = na;
	}
	f.a[f.n:] = d;
	f.n += len d;
}

Frame.u8(f: self ref Frame, v: int)
{
	f.put(array[] of {byte v});
}

Frame.var(f: self ref Frame, v: big)
{
	b := array[8] of byte;
	n := putvar(b, 0, v);
	f.put(b[0:n]);
}

Frame.bytes(f: self ref Frame): array of byte
{
	return f.a[0:f.n];
}

tparam(f: ref Frame, id: int, v: big)
{
	f.var(big id);
	f.var(big varlen(v));
	f.var(v);
}

transportparams(): array of byte
{
	f := Frame.new();
	tparam(f, 16r01, big IDLE);	# max_idle_timeout
	tparam(f, 16r03, big 1452);	# max_udp_payload_size
	tparam(f, 16r04, big RXCONNWIN);	# initial_max_data
	tparam(f, 16r05, big RXSTREAMWIN);	# initial_max_stream_data_bidi_local
	tparam(f, 16r06, big RXSTREAMWIN);	# initial_max_stream_data_bidi_remote
	tparam(f, 16r07, big 0);	# initial_max_stream_data_uni
	tparam(f, 16r08, big MAXSTREAMS);	# initial_max_streams_bidi
	tparam(f, 16r09, big 0);	# initial_max_streams_uni
	tparam(f, 16r0e, big 2);	# active_connection_id_limit
	f.var(big 16r0c);	# disable_active_migration
	f.var(big 0);
	f.var(big 16r0f);	# initial_source_connection_id
	f.var(big len scid);
	f.put(scid);
	return f.bytes();
}

peerparams(tp: array of byte): string
{
	gotodcid := 0;
	for(o := 0; o < len tp; ){
		id, n: big;
		(id, o) = getvar(tp, o);
		(n, o) = getvar(tp, o);
		if(id < big 0 || n < big 0 || o + int n > len tp)
			return "quic: bad transport parameters";
		d := tp[o:o+int n];
		o += int n;
		(v, nil) := getvar(d, 0);
		case int id {
		16r00 =>
			if(!eq(d, odcid))
				return "quic: original_destination_connection_id does not match";
			gotodcid = 1;
		16r01 =>
			if(v > big 0 && int v < idletimeout)
				idletimeout = int v;
		16r04 =>	txmaxdata = v;
		16r05 =>	peerstreammax = v;	# streams the edge opens: their sender is local to the edge
		16r06 =>	peerctlmax = v;
		16r0b =>	peerackdelay = int v;
		}
	}
	if(!gotodcid)
		return "quic: no original_destination_connection_id";
	return nil;
}

eq(a, b: array of byte): int
{
	if(len a != len b)
		return 0;
	for(i := 0; i < len a; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

#
# reassembly
#

Rx.add(r: self ref Rx, off: big, d: array of byte): array of byte
{
	end := off + big len d;
	if(end <= r.off)
		return nil;
	if(off < r.off){
		d = d[int (r.off - off):];
		off = r.off;
	}
	if(off > r.off){
		# keep for later, in offset order, without duplicates
		for(l := r.segs; l != nil; l = tl l){
			(o, nil) := hd l;
			if(o == off)
				return nil;
		}
		if(len r.segs < 256)
			r.segs = (off, d) :: r.segs;
		return nil;
	}
	out := d;
	r.off = end;
	for(progress := 1; progress; ){
		progress = 0;
		rest: list of (big, array of byte);
		for(l := r.segs; l != nil; l = tl l){
			(o, s) := hd l;
			e := o + big len s;
			if(e <= r.off)
				continue;
			if(o <= r.off){
				s = s[int (r.off - o):];
				nb := array[len out + len s] of byte;
				nb[0:] = out;
				nb[len out:] = s;
				out = nb;
				r.off = e;
				progress = 1;
				continue;
			}
			rest = (o, s) :: rest;
		}
		r.segs = rest;
	}
	return out;
}

#
# sending
#

queue(s: int, f: array of byte)
{
	# in order: appended at the end
	r: list of array of byte;
	for(l := sp[s].q; l != nil; l = tl l)
		r = hd l :: r;
	r = f :: r;
	q: list of array of byte;
	for(; r != nil; r = tl r)
		q = hd r :: q;
	sp[s].q = q;
}

sendcrypto(s: int, d: array of byte)
{
	for(o := 0; o < len d; ){
		n := len d - o;
		if(n > 1000)
			n = 1000;
		f := Frame.new();
		f.u8(16r06);
		f.var(sp[s].cryptooff);
		f.var(big n);
		f.put(d[o:o+n]);
		queue(s, f.bytes());
		sp[s].cryptooff += big n;
		o += n;
	}
}

ackframe(s: ref Space, now: int): array of byte
{
	if(s.ranges == nil)
		return nil;
	f := Frame.new();
	f.u8(16r02);
	(lo, hi) := hd s.ranges;
	f.var(hi);
	f.var(big 0);	# ack delay
	n := len s.ranges - 1;
	if(n > 16)
		n = 16;
	f.var(big n);
	f.var(hi - lo);
	prev := lo;
	l := tl s.ranges;
	for(i := 0; i < n; i++){
		(l2, h2) := hd l;
		f.var(prev - h2 - big 2);
		f.var(h2 - l2);
		prev = l2;
		l = tl l;
	}
	s.ackneeded = 0;
	s.elicited = 0;
	now = 0;
	b := f.bytes();
	if(debug){
		t := "";
		for(l = s.ranges; l != nil; l = tl l){
			(a, z) := hd l;
			t += sys->sprint(" %bd-%bd", a, z);
		}
		dbg("ack" + t + " =" + hex(b));
	}
	return b;
}

# build and send one datagram's worth of packets; returns 0 if nothing went
flushout(now: int, probe: int): int
{
	dg := array[MAXDG] of byte;
	n := 0;
	hasinit := 0;
	for(s := Sinit; s <= Sapp; s++){
		space := sp[s];
		if(space.tx == nil)
			continue;
		if(s == Sapp && !established)
			continue;
		frames: list of array of byte;
		sizes := 0;
		room := MAXDG - n - 60 - len dcid - len scid - len token;
		if(room < 40)
			break;
		ack: array of byte;
		if(space.ackneeded && (space.ackat <= now || space.q != nil || probe || s != Sapp))
			ack = ackframe(space, now);
		if(ack != nil)
			sizes += len ack;
		elicit := 0;
		while(space.q != nil && sizes + len hd space.q <= room && (inflight + n + sizes < cwnd || probe)){
			frames = hd space.q :: frames;
			sizes += len hd space.q;
			space.q = tl space.q;
			elicit = 1;
		}
		if(s == Sapp && !probe)
			(frames, sizes, elicit) = streamframes(frames, sizes, room, elicit, n);
		if(probe && !elicit && sizes + 1 <= room){
			frames = array[] of {byte 16r01} :: frames;	# PING
			sizes++;
			elicit = 1;
		}
		if(ack == nil && frames == nil)
			continue;
		# in order
		r: list of array of byte;
		for(; frames != nil; frames = tl frames)
			r = hd frames :: r;
		frames = r;
		# QUIC wants 4 bytes after the packet number for the HP sample;
		# an Initial in the datagram makes it MAXDG bytes long
		minpay := 4;
		if(s == Sinit){
			hasinit = 1;
			minpay = room - 16;
		}
		psz := sizes + 32;
		if(psz < minpay)
			psz = minpay;
		payload := array[psz] of byte;
		o := 0;
		if(ack != nil){
			payload[o:] = ack;
			o += len ack;
		}
		for(l := frames; l != nil; l = tl l){
			payload[o:] = hd l;
			o += len hd l;
		}
		while(o < minpay)
			payload[o++] = byte 0;	# PADDING
		pkt := protect(s, payload[0:o]);
		if(n + len pkt > MAXDG){
			# no room after all: the frames wait for the next datagram
			# (the packet number is simply skipped)
			r = nil;
			for(l = frames; l != nil; l = tl l)
				r = hd l :: r;
			for(; r != nil; r = tl r)
				requeueframe(s, hd r);
			break;
		}
		dg[n:] = pkt;
		n += len pkt;
		sent := ref Sent(space.nextpn - big 1, now, len pkt, elicit, frames);
		space.sent = sent :: space.sent;
		if(elicit){
			inflight += len pkt;
			lastelicit = now;
		}
	}
	if(n == 0)
		return 0;
	dbg(sys->sprint("send %d bytes, inflight %d cwnd %d", n, inflight, cwnd));
	if(hasinit && n < MAXDG){
		# pad the datagram (zeros after the packets are ignored)
		n = MAXDG;
	}
	sys->write(fd, dg[0:n], n);
	return 1;
}

# STREAM frames for streams with data and credit
streamframes(frames: list of array of byte, sizes, room, elicit, n: int): (list of array of byte, int, int)
{
	for(k := 0; k < len tab; k++){
		for(l := tab[k]; l != nil; l = tl l){
			st := hd l;
			while(st.pend != nil && sizes + 24 < room && inflight + n + sizes < cwnd){
				p := hd st.pend;
				if(p.a == nil){
					if(!st.fin){
						f := Frame.new();
						f.u8(16r08 | 16r04 | 16r02 | 16r01);
						f.var(st.id);
						f.var(st.txoff);
						f.var(big 0);
						frames = f.bytes() :: frames;
						sizes += f.n;
						elicit = 1;
						st.fin = 1;
						if(st.rclosed)
							drop(st.id);
					}
					p.rep <-= 0;
					st.pend = tl st.pend;
					continue;
				}
				can := len p.a - p.o;
				if(big can > st.txmax - st.txoff)
					can = int (st.txmax - st.txoff);
				if(big can > txmaxdata - txdata)
					can = int (txmaxdata - txdata);
				if(can > room - sizes - 24)
					can = room - sizes - 24;
				if(can <= 0)
					break;
				f := Frame.new();
				f.u8(16r08 | 16r04 | 16r02);
				f.var(st.id);
				f.var(st.txoff);
				f.var(big can);
				f.put(p.a[p.o:p.o+can]);
				frames = f.bytes() :: frames;
				sizes += f.n;
				elicit = 1;
				st.txoff += big can;
				txdata += big can;
				p.o += can;
				if(p.o == len p.a){
					p.rep <-= 0;
					st.pend = tl st.pend;
				}
			}
		}
	}
	return (frames, sizes, elicit);
}

hpmask(k: ref Keys, pkt: array of byte, pnoff: int): array of byte
{
	return cftls->aesblock(k.hp, pkt[pnoff+4:pnoff+4+16]);
}

protect(s: int, payload: array of byte): array of byte
{
	space := sp[s];
	pn := space.nextpn++;
	h := array[64 + len token] of byte;
	o := 0;
	if(s == Sapp){
		h[o++] = byte (16r40 | (keyphase<<2) | (PNLEN-1));
		h[o:] = dcid;
		o += len dcid;
	}else{
		typ := 0;	# Initial
		if(s == Shs)
			typ = 2;
		h[o++] = byte (16rC0 | (typ<<4) | (PNLEN-1));
		h[o++] = byte (VERSION>>24);
		h[o++] = byte (VERSION>>16);
		h[o++] = byte (VERSION>>8);
		h[o++] = byte VERSION;
		h[o++] = byte len dcid;
		h[o:] = dcid;
		o += len dcid;
		h[o++] = byte len scid;
		h[o:] = scid;
		o += len scid;
		if(s == Sinit){
			o = putvar(h, o, big len token);
			h[o:] = token;
			o += len token;
		}
		# Length: packet number + payload + tag, as a 2-byte varint
		ln := PNLEN + len payload + 16;
		h[o++] = byte (16r40 | (ln>>8));
		h[o++] = byte ln;
	}
	pnoff := o;
	for(i := 0; i < PNLEN; i++)
		h[o++] = byte (pn >> (8*(PNLEN-1-i)));
	hdr := h[0:o];
	ct := cftls->seal(space.tx, pn, hdr, payload);
	pkt := array[o + len ct] of byte;
	pkt[0:] = hdr;
	pkt[o:] = ct;
	m := hpmask(space.tx, pkt, pnoff);
	if(s == Sapp)
		pkt[0] ^= m[0] & byte 16r1F;
	else
		pkt[0] ^= m[0] & byte 16r0F;
	for(i = 0; i < PNLEN; i++)
		pkt[pnoff+i] ^= m[1+i];
	return pkt;
}

#
# receiving
#

reader()
{
	b := array[2048] of byte;
	for(;;){
		n := sys->read(fd, b, len b);
		if(n < 0)
			break;
		d := array[n] of byte;
		d[0:] = b[0:n];
		dgc <-= d;
	}
	dgc <-= nil;
}

ticker()
{
	for(;;){
		sys->sleep(TICK);
		tickc <-= 1;
	}
}

decodepn(largest: big, trunc: big, nbits: int): big
{
	expected := largest + big 1;
	win := big 1 << nbits;
	hwin := win / big 2;
	mask := win - big 1;
	cand := (expected & ~mask) | trunc;
	if(cand <= expected - hwin && cand < (big 1 << 62) - win)
		return cand + win;
	if(cand > expected + hwin && cand >= win)
		return cand - win;
	return cand;
}

# a datagram: one or more packets
datagram(d: array of byte, now: int): string
{
	while(len d > 0){
		first := int d[0];
		if(first & 16r80){
			if(len d < 7)
				return nil;
			ver := (int d[1]<<24) | (int d[2]<<16) | (int d[3]<<8) | int d[4];
			if(ver == 0)
				return nil;	# version negotiation: we speak only v1
			o := 5;
			dl := int d[o++];
			o += dl;
			if(o >= len d)
				return nil;
			sl := int d[o++];
			if(o+sl > len d)
				return nil;
			pscid := d[o:o+sl];
			o += sl;
			typ := (first >> 4) & 3;
			if(typ == 3){	# Retry
				if(token != nil || established)
					return nil;
				token = d[o:len d - 16];
				dcid = pscid;
				initialkeys();
				# everything sent so far goes again, under the new keys
				requeue(Sinit);
				sp[Sinit].sent = nil;
				return nil;
			}
			if(typ == 0){
				tl0: big;
				(tl0, o) = getvar(d, o);
				if(tl0 < big 0)
					return nil;
				o += int tl0;
			}
			ln: big;
			(ln, o) = getvar(d, o);
			if(ln < big 0 || o + int ln > len d)
				return nil;
			s := Sinit;
			if(typ == 2)
				s = Shs;
			else if(typ != 0){
				d = d[o+int ln:];	# 0-RTT: not ours
				continue;
			}
			if(s == Sinit && !eq(pscid, dcid) && !established)
				dcid = pscid;	# the server's choice of connection id
			pkt := d[0:o+int ln];
			d = d[o+int ln:];
			err := packet(s, pkt, o, now);
			if(err != nil)
				return err;
		}else{
			# short header: the rest of the datagram
			err := packet(Sapp, d, 1 + len scid, now);
			if(err != nil)
				return err;
			return nil;
		}
	}
	return nil;
}

packet(s: int, pkt: array of byte, pnoff, now: int): string
{
	space := sp[s];
	if(space.rx == nil || pnoff + 4 + 16 > len pkt){
		dbg(sys->sprint("space %d: %d bytes dropped (keys %d)", s, len pkt, space.rx != nil));
		return nil;	# keys gone or not yet here: dropped
	}
	m := hpmask(space.rx, pkt, pnoff);
	p := array[len pkt] of byte;
	p[0:] = pkt;
	if(s == Sapp)
		p[0] ^= m[0] & byte 16r1F;
	else
		p[0] ^= m[0] & byte 16r0F;
	pnl := (int p[0] & 3) + 1;
	trunc := big 0;
	for(i := 0; i < pnl; i++){
		p[pnoff+i] ^= m[1+i];
		trunc = (trunc << 8) | big p[pnoff+i];
	}
	pn := decodepn(space.largest, trunc, 8*pnl);
	hdr := p[0:pnoff+pnl];
	k := space.rx;
	if(s == Sapp && ((int p[0] >> 2) & 1) != keyphase){
		# the edge updated its keys (RFC 9001 6)
		if(nextapr == nil)
			nextapr = nextkeys(space.rx);
		k = nextapr;
	}
	pt := cftls->open(k, pn, hdr, p[pnoff+pnl:]);
	if(pt == nil){
		dbg(sys->sprint("space %d pn %bd: does not decrypt", s, pn));
		return nil;	# not authentic: dropped
	}
	dbg(sys->sprint("space %d pn %bd: %d bytes", s, pn, len pt));
	if(k != space.rx){
		space.rx = k;
		nextapr = nil;
		space.tx = nextkeys(space.tx);
		keyphase ^= 1;
	}
	lastrx = now;
	if(s == Shs && sp[Sinit].tx != nil){
		# the server has our Initial: those keys go (RFC 9001 4.9.1)
		dropspace(Sinit);
	}
	if(pn > space.largest)
		space.largest = pn;
	recordpn(space, pn);
	(elicit, err) := frames(s, pt, now);
	if(err != nil)
		return err;
	if(elicit){
		space.ackneeded = 1;
		space.elicited++;
		if(s != Sapp || space.elicited >= 2)
			space.ackat = now;
		else if(space.ackat <= now - 1000)
			space.ackat = now + ACKDELAY;
	}
	return nil;
}

nextkeys(k: ref Keys): ref Keys
{
	sec := cftls->hkdfexpandlabel(k.secret, "quic ku", nil, 32);
	n := cftls->keys(sec, 1);
	n.hp = k.hp;	# header protection keys do not change
	return n;
}

dropspace(s: int)
{
	space := sp[s];
	for(l := space.sent; l != nil; l = tl l)
		if((hd l).elicit)
			inflight -= (hd l).size;
	space.sent = nil;
	space.tx = nil;
	space.rx = nil;
	space.q = nil;
	space.ackneeded = 0;
}

recordpn(s: ref Space, pn: big)
{
	# merge pn into the ranges (highest first)
	r: list of (big, big);
	done := 0;
	for(l := s.ranges; l != nil; l = tl l){
		(lo, hi) := hd l;
		if(!done){
			if(pn >= lo && pn <= hi)
				return;
			if(pn == hi + big 1){
				hi = pn;
				done = 1;
			}else if(pn == lo - big 1){
				lo = pn;
				done = 1;
			}else if(pn > hi){
				r = (pn, pn) :: r;
				done = 1;
			}
		}
		r = (lo, hi) :: r;
	}
	if(!done)
		r = (pn, pn) :: r;
	# back in order, joining neighbours
	out: list of (big, big);
	for(; r != nil; r = tl r){
		(lo, hi) := hd r;
		if(out != nil){
			(plo, phi) := hd out;
			if(phi + big 1 >= lo && plo <= hi + big 1){
				if(lo < plo)
					plo = lo;
				if(hi > phi)
					phi = hi;
				out = (plo, phi) :: tl out;
				continue;
			}
		}
		out = (lo, hi) :: out;
	}
	# out is highest first; keep the 32 newest ranges
	l2: list of (big, big);
	n := 0;
	for(; out != nil && n < 32; out = tl out){
		l2 = hd out :: l2;
		n++;
	}
	res: list of (big, big);
	for(; l2 != nil; l2 = tl l2)
		res = hd l2 :: res;
	s.ranges = res;
}

frames(s: int, p: array of byte, now: int): (int, string)
{
	elicit := 0;
	o := 0;
	while(o < len p){
		t: big;
		(t, o) = getvar(p, o);
		typ := int t;
		if(typ != 0)
			dbg(sys->sprint("  frame %ux", typ));
		if(typ != 0 && typ != 2 && typ != 3 && typ != 16r1c && typ != 16r1d)
			elicit = 1;
		case typ {
		16r00 =>	;	# PADDING
		16r01 =>	;	# PING
		16r02 or 16r03 =>
			o = ack(s, p, o, typ == 3, now);
			if(o < 0)
				return (0, "quic: bad ACK");
		16r04 =>	# RESET_STREAM
			id, nil0, nil1: big;
			(id, o) = getvar(p, o);
			(nil0, o) = getvar(p, o);
			(nil1, o) = getvar(p, o);
			st := look(id);
			if(st != nil)
				rclose(st);
		16r05 =>	# STOP_SENDING
			id, nil0: big;
			(id, o) = getvar(p, o);
			(nil0, o) = getvar(p, o);
			st := look(id);
			if(st != nil){
				failpend(st);
				st.fin = 1;
			}
		16r06 =>	# CRYPTO
			off, ln: big;
			(off, o) = getvar(p, o);
			(ln, o) = getvar(p, o);
			if(ln < big 0 || o + int ln > len p)
				return (0, "quic: bad CRYPTO");
			d := sp[s].crypto.add(off, p[o:o+int ln]);
			o += int ln;
			if(d != nil){
				err := cryptodata(s, d);
				if(err != nil)
					return (0, err);
			}
		16r07 =>	# NEW_TOKEN
			ln: big;
			(ln, o) = getvar(p, o);
			o += int ln;
		16r08 to 16r0f =>
			o = streamframe(typ, p, o);
			if(o < 0)
				return (0, "quic: bad STREAM");
		16r10 =>
			v: big;
			(v, o) = getvar(p, o);
			if(v > txmaxdata)
				txmaxdata = v;
		16r11 =>
			id, v: big;
			(id, o) = getvar(p, o);
			(v, o) = getvar(p, o);
			st := look(id);
			if(st != nil && v > st.txmax)
				st.txmax = v;
		16r12 or 16r13 or 16r14 or 16r16 or 16r17 =>
			nil0: big;
			(nil0, o) = getvar(p, o);
		16r15 =>
			nil0, nil1: big;
			(nil0, o) = getvar(p, o);
			(nil1, o) = getvar(p, o);
		16r18 =>	# NEW_CONNECTION_ID: we stay on the first one
			nil0, nil1: big;
			(nil0, o) = getvar(p, o);
			(nil1, o) = getvar(p, o);
			if(o >= len p)
				return (0, "quic: bad NEW_CONNECTION_ID");
			o += 1 + int p[o] + 16;
		16r19 =>
			nil0: big;
			(nil0, o) = getvar(p, o);
		16r1a =>	# PATH_CHALLENGE
			if(o + 8 > len p)
				return (0, "quic: bad PATH_CHALLENGE");
			r := array[9] of byte;
			r[0] = byte 16r1b;
			r[1:] = p[o:o+8];
			queue(s, r);
			o += 8;
		16r1b =>
			o += 8;
		16r1c or 16r1d =>	# CONNECTION_CLOSE
			code, nil0, ln: big;
			(code, o) = getvar(p, o);
			if(typ == 16r1c)
				(nil0, o) = getvar(p, o);
			(ln, o) = getvar(p, o);
			why := "";
			if(ln > big 0 && o + int ln <= len p)
				why = string p[o:o+int ln];
			return (0, sys->sprint("quic: the edge closed the connection (%bd) %s", code, why));
		16r1e =>	# HANDSHAKE_DONE
			hsdone = 1;
			if(sp[Shs].tx != nil)
				dropspace(Shs);
		16r30 or 16r31 =>	# DATAGRAM (not asked for)
			if(typ == 16r31){
				ln: big;
				(ln, o) = getvar(p, o);
				o += int ln;
			}else
				o = len p;
		* =>
			return (0, sys->sprint("quic: unknown frame %ux", typ));
		}
		if(o < 0 || o > len p)
			return (0, "quic: truncated frame");
	}
	return (elicit, nil);
}

cryptodata(s: int, d: array of byte): string
{
	(out, err) := hs.recv(s, d);
	if(err != nil)
		return err;
	# once: after HANDSHAKE_DONE the space is gone for good (a
	# NewSessionTicket in 1-RTT must not bring it back)
	if(hs.hsr != nil && sp[Shs].rx == nil && !hsdone && !established){
		sp[Shs].rx = hs.hsr;
		sp[Shs].tx = hs.hsw;
	}
	if(out != nil)
		sendcrypto(Shs, out);
	if(hs.done && !established){
		sp[Sapp].rx = hs.apr;
		sp[Sapp].tx = hs.apw;
		err = peerparams(hs.peertp);
		if(err != nil)
			return err;
		if(hs.chosenalpn != ALPN)
			return "quic: the edge chose ALPN " + hs.chosenalpn;
		established = 1;
		# our control stream: 0
		ctl = newstream(big 0);
		ctl.txmax = peerctlmax;
		ctlc <-= (ctl.t, nil);
	}
	return nil;
}

ack(s: int, p: array of byte, o: int, ecn: int, now: int): int
{
	largest, delay, count, first: big;
	(largest, o) = getvar(p, o);
	(delay, o) = getvar(p, o);
	(count, o) = getvar(p, o);
	(first, o) = getvar(p, o);
	if(largest < big 0 || count < big 0 || first < big 0 || count > big 256)
		return -1;
	ranges := (largest - first, largest) :: nil;
	lo := largest - first;
	for(i := 0; i < int count; i++){
		gap, ln: big;
		(gap, o) = getvar(p, o);
		(ln, o) = getvar(p, o);
		if(gap < big 0 || ln < big 0)
			return -1;
		hi := lo - gap - big 2;
		lo = hi - ln;
		ranges = (lo, hi) :: ranges;
	}
	if(ecn){
		for(i = 0; i < 3; i++)
			(nil, o) = getvar(p, o);
	}
	space := sp[s];
	newlargest := 0;
	if(largest > space.largestacked){
		space.largestacked = largest;
		newlargest = 1;
	}
	keep: list of ref Sent;
	acked := 0;
	for(l := space.sent; l != nil; l = tl l){
		x := hd l;
		in := 0;
		for(r := ranges; r != nil; r = tl r){
			(a, b) := hd r;
			if(x.pn >= a && x.pn <= b){
				in = 1;
				break;
			}
		}
		if(!in){
			keep = x :: keep;
			continue;
		}
		if(x.pn == largest && newlargest && x.elicit)
			rttsample(now - x.t, int (delay >> 3) / 1000);
		if(x.elicit){
			inflight -= x.size;
			acked = 1;
			if(x.t > recoverystart){
				if(cwnd < ssthresh)
					cwnd += x.size;
				else
					cwnd += 1200 * x.size / cwnd;
			}
		}
	}
	# keep was reversed: back to newest first
	space.sent = nil;
	for(; keep != nil; keep = tl keep)
		space.sent = hd keep :: space.sent;
	if(acked)
		ptocount = 0;
	detectloss(s, now);
	return o;
}

rttsample(r, delay: int)
{
	if(minrtt == 0 || r < minrtt)
		minrtt = r;
	if(delay > peerackdelay)
		delay = peerackdelay;
	if(r - delay >= minrtt)
		r -= delay;
	if(srtt == 0){
		srtt = r;
		rttvar = r/2;
	}else{
		d := srtt - r;
		if(d < 0)
			d = -d;
		rttvar = (3*rttvar + d)/4;
		srtt = (7*srtt + r)/8;
	}
}

# packets older than 3 behind the largest acked, or sent long before it
detectloss(s: int, now: int)
{
	space := sp[s];
	if(space.largestacked < big 0)
		return;
	rtt := srtt;
	if(rtt == 0)
		rtt = 333;
	lim := now - (9*rtt)/8;
	keep: list of ref Sent;
	lost := 0;
	for(l := space.sent; l != nil; l = tl l){
		x := hd l;
		if(x.pn < space.largestacked && (x.pn <= space.largestacked - big 3 || x.t <= lim)){
			if(x.elicit){
				inflight -= x.size;
				lost = 1;
				for(f := x.frames; f != nil; f = tl f)
					requeueframe(s, hd f);
			}
			continue;
		}
		keep = x :: keep;
	}
	space.sent = nil;
	for(; keep != nil; keep = tl keep)
		space.sent = hd keep :: space.sent;
	if(lost && now > recoverystart){
		recoverystart = now;
		cwnd /= 2;
		if(cwnd < 2400)
			cwnd = 2400;
		ssthresh = cwnd;
	}
}

# lost frames go first in the queue; a PING is not worth resending
requeueframe(s: int, f: array of byte)
{
	if(len f == 1 && f[0] == byte 16r01)
		return;
	sp[s].q = f :: sp[s].q;
}

requeue(s: int)
{
	space := sp[s];
	for(l := space.sent; l != nil; l = tl l){
		x := hd l;
		if(x.elicit)
			inflight -= x.size;
		for(f := x.frames; f != nil; f = tl f)
			requeueframe(s, hd f);
	}
	space.sent = nil;
}

pto(): int
{
	rtt := srtt;
	if(rtt == 0)
		return 1000 << ptocount;
	v := 4*rttvar;
	if(v < 1)
		v = 1;
	return (rtt + v + peerackdelay) << ptocount;
}

#
# streams
#

look(id: big): ref St
{
	for(l := tab[int (id % big len tab)]; l != nil; l = tl l)
		if((hd l).id == id)
			return hd l;
	return nil;
}

drop(id: big)
{
	i := int (id % big len tab);
	r: list of ref St;
	for(l := tab[i]; l != nil; l = tl l)
		if((hd l).id != id)
			r = hd l :: r;
	tab[i] = r;
}

newstream(id: big): ref St
{
	t := ref Tstream(id, nil, chan of array of byte, chan of array of byte, nil, chan[1] of int);
	st := ref St(id, t, ref Rx(big 0, nil, big -1), chan of array of byte, 0,
		big 0, peerstreammax, big RXSTREAMWIN, big 0, nil, 0, 0);
	i := int (id % big len tab);
	tab[i] = st :: tab[i];
	spawn receiver(st);
	spawn sender(st);
	return st;
}

streamframe(typ: int, p: array of byte, o: int): int
{
	id, off, ln: big;
	(id, o) = getvar(p, o);
	off = big 0;
	if(typ & 4)
		(off, o) = getvar(p, o);
	if(typ & 2)
		(ln, o) = getvar(p, o);
	else
		ln = big (len p - o);
	if(id < big 0 || off < big 0 || ln < big 0 || o + int ln > len p)
		return -1;
	d := p[o:o+int ln];
	o += int ln;
	st := look(id);
	if(st == nil){
		# a new stream from the edge: server-initiated bidirectional
		if((id & big 3) != big 1 || id < streamsopened*big 4)
			return o;	# old or not ours to take
		if(id >= maxstreamsrx*big 4)
			return -1;
		streamsopened = id/big 4 + big 1;
		st = newstream(id);
		incoming <-= st.t;
	}
	if(st.rclosed)
		return o;
	if(off + ln > st.rxmax)
		return -1;	# flow control violation
	if(typ & 1)
		st.rx.fin = off + ln;
	in := st.rx.add(off, d);
	if(in != nil && len in > 0)
		st.inq <-= in;
	if(st.rx.fin >= big 0 && st.rx.off >= st.rx.fin)
		rclose(st);
	return o;
}

rclose(st: ref St)
{
	if(st.rclosed)
		return;
	st.rclosed = 1;
	st.inq <-= nil;
	if(st.fin)
		drop(st.id);
}

failpend(st: ref St)
{
	for(l := st.pend; l != nil; l = tl l)
		(hd l).rep <-= -1;
	st.pend = nil;
}

appendp(l: list of ref Pend, p: ref Pend): list of ref Pend
{
	r: list of ref Pend;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	r = p :: r;
	for(; r != nil; r = tl r)
		l = hd r :: l;
	return l;
}

# give the edge more credit as the application reads
credit(st: ref St, n: int)
{
	st.consumed += big n;
	rxconsumed += big n;
	if(st.rxmax - st.consumed < big (RXSTREAMWIN/2) && !st.rclosed){
		st.rxmax = st.consumed + big RXSTREAMWIN;
		f := Frame.new();
		f.u8(16r11);
		f.var(st.id);
		f.var(st.rxmax);
		queue(Sapp, f.bytes());
	}
	if(rxmaxdata - rxconsumed < big (RXCONNWIN/2)){
		rxmaxdata = rxconsumed + big RXCONNWIN;
		f := Frame.new();
		f.u8(16r10);
		f.var(rxmaxdata);
		queue(Sapp, f.bytes());
	}
	# streams the edge has finished free a slot for another
	if(streamsopened + big (MAXSTREAMS/2) > maxstreamsrx){
		maxstreamsrx = streamsopened + big MAXSTREAMS;
		f := Frame.new();
		f.u8(16r12);
		f.var(maxstreamsrx);
		queue(Sapp, f.bytes());
	}
}

receiver(s: ref St)
{
	q, qt: list of array of byte;
	eof := 0;
	t := s.t;
	for(;;){
		if(q == nil && qt != nil){
			for(; qt != nil; qt = tl qt)
				q = hd qt :: q;
		}
		if(q == nil && !eof){
			alt {
			a := <-s.inq =>
				if(a == nil)
					eof = 1;
				else
					qt = a :: qt;
			<-t.abort =>
				abort(s);
				return;
			}
			continue;
		}
		out: array of byte;
		if(q != nil)
			out = hd q;
		alt {
		a := <-s.inq =>
			if(a == nil)
				eof = 1;
			else
				qt = a :: qt;
		t.rd <-= out =>
			if(out == nil)
				return;
			q = tl q;
			used := len out;
			while(used > 0) alt {
			usedc <-= (s.id, used) =>
				used = 0;
			a := <-s.inq =>
				if(a == nil)
					eof = 1;
				else
					qt = a :: qt;
			}
		<-t.abort =>
			abort(s);
			return;
		}
	}
}

abort(s: ref St)
{
	for(;;) alt {
	<-s.inq =>
		;
	abortc <-= s.id =>
		return;
	}
}

sender(s: ref St)
{
	t := s.t;
	rep := chan of int;
	failed := 0;
	for(;;){
		a := <-t.wr;
		if(!failed){
			datac <-= (s.id, a, rep);
			if(<-rep < 0)
				failed = 1;
		}
		if(a == nil)
			return;
	}
}

#
# the connection
#

conn(pidc: chan of int)
{
	sys->pctl(Sys->NEWPGRP, nil);
	pidc <-= sys->pctl(0, nil);
	spawn guard(owner);
	{
		conn1();
	}exception e{
	"*" =>
		fail("quic: internal error: " + e);
	}
}

debug := 0;

dbg(s: string)
{
	if(debug)
		sys->fprint(sys->fildes(2), "quic: %s\n", s);
}

conn1()
{
	spawn reader();
	spawn ticker();
	now := sys->millisec();
	lastrx = now;
	lastping = now;
	started := now;
	flushout(now, 0);
	for(;;){
		alt {
		d := <-dgc =>
			now = sys->millisec();
			if(d == nil){
				fail("quic: the network went away");
				return;
			}
			dbg(sys->sprint("recv %d bytes", len d));
			err := datagram(d, now);
			if(err != nil){
				fail(err);
				return;
			}
		<-tickc =>
			now = sys->millisec();
			if(!established && now - started > 15000){
				fail("quic: handshake timed out");
				return;
			}
			if(now - lastrx > idletimeout){
				fail("quic: the edge went silent");
				return;
			}
			if(established && now - lastping > PINGEVERY){
				queue(Sapp, array[] of {byte 16r01});
				lastping = now;
			}
			# probe timeout
			if(inflight > 0 && now - lastelicit > pto()){
				ptocount++;
				probe(now);
			}
		(id, a, rep) := <-datac =>
			now = sys->millisec();
			st := look(id);
			if(st == nil || st.fin){
				rep <-= -1;
				break;
			}
			st.pend = appendp(st.pend, ref Pend(a, 0, rep));
		(id, n) := <-usedc =>
			now = sys->millisec();
			st := look(id);
			if(st != nil)
				credit(st, n);
		id := <-abortc =>
			now = sys->millisec();
			st := look(id);
			if(st != nil){
				drop(id);
				failpend(st);
				f := Frame.new();
				f.u8(16r05);	# STOP_SENDING
				f.var(id);
				f.var(big 0);
				queue(Sapp, f.bytes());
				if(!st.fin){
					f = Frame.new();
					f.u8(16r04);	# RESET_STREAM
					f.var(id);
					f.var(big 0);
					f.var(st.txoff);
					queue(Sapp, f.bytes());
				}
			}
		}
		# send what there is to send
		for(k := 0; k < 16; k++)
			if(!flushout(now, 0))
				break;
	}
}

# PTO: the oldest ack-eliciting packet of the most urgent space goes again
probe(now: int)
{
	for(s := Sinit; s <= Sapp; s++){
		space := sp[s];
		if(space.tx == nil)
			continue;
		oldest: ref Sent;
		for(l := space.sent; l != nil; l = tl l)
			if((hd l).elicit)
				oldest = hd l;
		if(oldest == nil)
			continue;
		for(f := oldest.frames; f != nil; f = tl f)
			requeueframe(s, hd f);
		flushout(now, 1);
		lastelicit = now;
		return;
	}
	flushout(now, 1);
	lastelicit = now;
}

fail(why: string)
{
	if(!closing && (established || sp[Sinit].tx != nil)){
		closing = 1;
		# CONNECTION_CLOSE, application error 0
		f := Frame.new();
		if(established){
			f.u8(16r1d);
			f.var(big 0);
		}else{
			f.u8(16r1c);
			f.var(big 0);
			f.var(big 0);
		}
		f.var(big 0);
		s := Sinit;
		if(established)
			s = Sapp;
		else if(sp[Shs].tx != nil)
			s = Shs;
		if(sp[s].tx != nil){
			sp[s].q = f.bytes() :: nil;
			{
				flushout(sys->millisec(), 1);
			}exception{
			"*" =>
				;
			}
		}
	}
	if(!established)
		ctlc <-= (nil, why);
	else
		sys->fprint(sys->fildes(2), "cftunnel: %s\n", why);
	for(k := 0; k < len tab; k++){
		for(l := tab[k]; l != nil; l = tl l){
			st := hd l;
			failpend(st);
			rclose(st);
		}
		tab[k] = nil;
	}
	# keep answering until the group is killed
	for(;;) alt {
	incoming <-= nil =>
		;
	(nil, nil, rep) := <-datac =>
		rep <-= -1;
	<-usedc =>
		;
	<-abortc =>
		;
	<-dgc =>
		;
	<-tickc =>
		;
	}
}

hex(b: array of byte): string
{
	s := "";
	for(i := 0; i < len b; i++)
		s += sys->sprint("%.2ux", int b[i]);
	return s;
}
