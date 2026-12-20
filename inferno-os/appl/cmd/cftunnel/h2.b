implement Transport;

# HTTP/2 (RFC 9113) as cloudflared speaks it to the edge: we dial and do
# TLS, then play the *server*: the edge sends the client preface and opens
# every stream.  The first stream it opens carries the header
# Cf-Cloudflared-Proxy-Connection-Upgrade: control-stream (the Cap'n Proto
# RPC); start() returns it.

include "sys.m";
	sys: Sys;
include "cftunnel.m";
include "hpack.m";
	hpack: Hpack;
	Decoder: import hpack;

DATA, HEADERS, PRIORITY, RST, SETTINGS, PUSH, PING, GOAWAY, WINUPD, CONT: con iota;
Fend: con 16r1;	# END_STREAM; ACK on SETTINGS and PING
Fendh: con 16r4;
Fpad: con 16r8;
Fprio: con 16r20;

Eproto: con 1;
Einternal: con 2;
Eflow: con 3;
Ecancel: con 8;

DEFWIN: con 65535;
CONNWIN: con 512*1024;	# our connection receive window (memory is short)
MAXHDR: con 64*1024;	# a header block larger than this is refused
PREFACE: con "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

Frame: type (int, int, int, array of byte);	# type, flags, stream, payload

Pend: adt {
	a:	array of byte;
	o:	int;
	rep:	chan of int;
};

St: adt {
	sid:	int;
	t:	ref Tstream;
	win:	int;	# what we may still send
	pend:	list of ref Pend;	# in order
	inq:	chan of array of byte;
	ended:	int;	# we sent END_STREAM
	hdrsent:	int;
	rclosed:	int;	# the receiver has been given its nil
};

fd: ref Sys->FD;
framec: chan of Frame;
datac: chan of (int, array of byte, chan of int);
hdrc: chan of (int, list of Hdr);
usedc: chan of (int, int);
abortc: chan of int;
ctlc: chan of ref Tstream;
incoming: chan of ref Tstream;
tab := array[64] of list of ref St;
connwin := DEFWIN;
initwin := DEFWIN;
maxframe := 16384;
connrecv := 0;	# bytes received on the connection since the last update
dec: ref Decoder;
connpid := -1;
haveCtl := 0;
lastsid := 0;
dying := 0;

start(nfd: ref Sys->FD, nil: string, inc: chan of ref Tstream, nil: list of string): (ref Tstream, string)
{
	sys = load Sys Sys->PATH;
	hpack = load Hpack Hpack->PATH;
	if(hpack == nil)
		return (nil, sys->sprint("h2: load %s: %r", Hpack->PATH));
	hpack->init();
	dec = Decoder.new(4096);
	fd = nfd;
	incoming = inc;
	framec = chan of Frame;
	datac = chan of (int, array of byte, chan of int);
	hdrc = chan of (int, list of Hdr);
	usedc = chan[16] of (int, int);
	abortc = chan of int;
	ctlc = chan[1] of ref Tstream;

	# server preface: our SETTINGS first (MAX_CONCURRENT_STREAMS 100,
	# ENABLE_PUSH 0), then the connection window grows to CONNWIN
	s := array[12] of byte;
	put16(s, 0, 3); put32(s, 2, 100);
	put16(s, 6, 2); put32(s, 8, 0);
	if(writeframe(SETTINGS, 0, 0, s) < 0)
		return (nil, sys->sprint("h2: write: %r"));
	w := array[4] of byte;
	put32(w, 0, CONNWIN - DEFWIN);
	writeframe(WINUPD, 0, 0, w);

	p := array[len PREFACE] of byte;
	if(readn(fd, p, len p) != len p || string p != PREFACE)
		return (nil, "h2: no client preface from the edge");

	owner = sys->pctl(0, nil);
	pidc := chan of int;
	spawn conn(pidc);
	connpid = <-pidc;
	t := chan of int;
	spawn timer(t, 20000);
	alt {
	c := <-ctlc =>
		return (c, nil);
	<-t =>
		stop();
		return (nil, "h2: no control stream from the edge");
	}
}

timer(c: chan of int, ms: int)
{
	sys->sleep(ms);
	alt { c <-= 1 => ; * => ; }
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
	g := array[8] of byte;
	put32(g, 0, lastsid);
	put32(g, 4, 0);
	writeframe(GOAWAY, 0, 0, g);
	f := sys->open(sys->sprint("/prog/%d/ctl", connpid), Sys->OWRITE);
	if(f != nil)
		sys->fprint(f, "killgrp");
	connpid = -1;
}

put16(a: array of byte, o, v: int)
{
	a[o] = byte (v>>8);
	a[o+1] = byte v;
}

put32(a: array of byte, o, v: int)
{
	a[o] = byte (v>>24);
	a[o+1] = byte (v>>16);
	a[o+2] = byte (v>>8);
	a[o+3] = byte v;
}

get32(a: array of byte, o: int): int
{
	return (int a[o]<<24) | (int a[o+1]<<16) | (int a[o+2]<<8) | int a[o+3];
}

readn(fd: ref Sys->FD, a: array of byte, n: int): int
{
	o := 0;
	while(o < n){
		r := sys->read(fd, a[o:], n-o);
		if(r <= 0)
			break;
		o += r;
	}
	return o;
}

writeframe(typ, flags, sid: int, p: array of byte): int
{
	n := len p;
	f := array[9+n] of byte;
	f[0] = byte (n>>16);
	f[1] = byte (n>>8);
	f[2] = byte n;
	f[3] = byte typ;
	f[4] = byte flags;
	put32(f, 5, sid & 16r7FFFFFFF);
	f[9:] = p;
	if(sys->write(fd, f, len f) != len f)
		return -1;
	return 0;
}

rst(sid, code: int)
{
	e := array[4] of byte;
	put32(e, 0, code);
	writeframe(RST, 0, sid, e);
}

reader()
{
	h := array[9] of byte;
	for(;;){
		if(readn(fd, h, 9) != 9)
			break;
		n := (int h[0]<<16) | (int h[1]<<8) | int h[2];
		if(n > 16384+256)	# our SETTINGS_MAX_FRAME_SIZE is the default
			break;
		p := array[n] of byte;
		if(readn(fd, p, n) != n)
			break;
		framec <-= (int h[3], int h[4], get32(h, 5) & 16r7FFFFFFF, p);
	}
	framec <-= (-1, 0, 0, nil);
}

look(sid: int): ref St
{
	for(l := tab[sid%len tab]; l != nil; l = tl l)
		if((hd l).sid == sid)
			return hd l;
	return nil;
}

drop(sid: int)
{
	i := sid%len tab;
	r: list of ref St;
	for(l := tab[i]; l != nil; l = tl l)
		if((hd l).sid != sid)
			r = hd l :: r;
	tab[i] = r;
}

# the connection: every frame in and out goes through here
conn(pidc: chan of int)
{
	sys->pctl(Sys->NEWPGRP, nil);
	pidc <-= sys->pctl(0, nil);
	spawn guard(owner);
	spawn reader();
	hblock: array of byte;	# a header block being collected
	hsid := 0;
	hflags := 0;
	for(;;) alt {
	(typ, flags, sid, p) := <-framec =>
		if(typ < 0){
			shutdown();
			return;
		}
		if(hblock != nil && typ != CONT){
			goaway(Eproto);
			return;
		}
		case typ {
		DATA =>
			(d, err) := unpad(flags, p);
			if(err != nil){
				goaway(Eproto);
				return;
			}
			connrecv += len p;
			s := look(sid);
			if(s == nil){
				# a closed stream: give the window back at once
				if(len p > 0)
					winupdate(0, len p);
				connrecv -= len p;
				continue;
			}
			if(len p > len d){	# padding counts against the window
				winupdate(0, len p - len d);
				winupdate(sid, len p - len d);
			}
			if(s.rclosed)
				continue;
			if(len d > 0)
				s.inq <-= d;
			if(flags & Fend)
				rclose(s);
		HEADERS =>
			(d, err) := unpad(flags, p);
			if(err == nil && (flags & Fprio)){
				if(len d < 5)
					err = "short";
				else
					d = d[5:];
			}
			if(err != nil){
				goaway(Eproto);
				return;
			}
			hsid = sid;
			hflags = flags;
			hblock = d;
			if(flags & Fendh){
				if(headers(hsid, hflags, hblock) < 0)
					return;
				hblock = nil;
			}
		CONT =>
			if(hblock == nil || sid != hsid || len hblock + len p > MAXHDR){
				goaway(Eproto);
				return;
			}
			nb := array[len hblock + len p] of byte;
			nb[0:] = hblock;
			nb[len hblock:] = p;
			hblock = nb;
			if(flags & Fendh){
				if(headers(hsid, hflags, hblock) < 0)
					return;
				hblock = nil;
			}
		RST =>
			s := look(sid);
			if(s != nil){
				drop(sid);
				failpend(s);
				rclose(s);
			}
		SETTINGS =>
			if(flags & Fend)
				continue;
			for(i := 0; i+6 <= len p; i += 6){
				id := (int p[i]<<8) | int p[i+1];
				v := get32(p, i+2);
				case id {
				4 =>
					if(v < 0){
						goaway(Eflow);
						return;
					}
					delta := v - initwin;
					initwin = v;
					for(k := 0; k < len tab; k++)
						for(l := tab[k]; l != nil; l = tl l)
							(hd l).win += delta;
				5 =>
					if(v >= 16384 && v <= 16777215)
						maxframe = v;
				1 =>
					;	# HEADER_TABLE_SIZE: our encoder keeps no table
				}
			}
			writeframe(SETTINGS, Fend, 0, nil);
			flushall();
		PING =>
			if((flags & Fend) == 0)
				writeframe(PING, Fend, 0, p);
		GOAWAY =>
			shutdown();
			return;
		WINUPD =>
			if(len p != 4)
				continue;
			inc := get32(p, 0) & 16r7FFFFFFF;
			if(sid == 0){
				connwin += inc;
				flushall();
			}else{
				s := look(sid);
				if(s != nil){
					s.win += inc;
					flush(s);
				}
			}
		* =>
			;	# PRIORITY, PUSH_PROMISE (never sent to a server), unknown
		}
	(sid, a, rep) := <-datac =>
		s := look(sid);
		if(s == nil || dying){
			rep <-= -1;
			continue;
		}
		if(!s.hdrsent){
			sendheaders(s, (":status", "200") :: nil);
		}
		if(a == nil){
			if(s.pend == nil){
				endstream(s);
				rep <-= 0;
			}else
				s.pend = appendp(s.pend, ref Pend(nil, 0, rep));
			continue;
		}
		s.pend = appendp(s.pend, ref Pend(a, 0, rep));
		flush(s);
	(sid, h) := <-hdrc =>
		s := look(sid);
		if(s != nil && !s.hdrsent)
			sendheaders(s, h);
	(sid, n) := <-usedc =>
		connrecv -= n;
		winupdate(0, n);
		if(look(sid) != nil)
			winupdate(sid, n);
	sid := <-abortc =>
		s := look(sid);
		if(s != nil){
			drop(sid);
			failpend(s);
			rst(sid, Ecancel);
		}
	}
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

unpad(flags: int, p: array of byte): (array of byte, string)
{
	if((flags & Fpad) == 0)
		return (p, nil);
	if(len p < 1 || int p[0] >= len p)
		return (nil, "bad padding");
	return (p[1:len p - int p[0]], nil);
}

winupdate(sid, n: int)
{
	if(n <= 0)
		return;
	w := array[4] of byte;
	put32(w, 0, n);
	writeframe(WINUPD, 0, sid, w);
}

goaway(code: int)
{
	g := array[8] of byte;
	put32(g, 0, lastsid);
	put32(g, 4, code);
	writeframe(GOAWAY, 0, 0, g);
	shutdown();
}

# the connection is over: every stream ends, the application learns it
shutdown()
{
	dying = 1;
	for(k := 0; k < len tab; k++){
		for(l := tab[k]; l != nil; l = tl l){
			s := hd l;
			failpend(s);
			rclose(s);
		}
		tab[k] = nil;
	}
	if(!haveCtl)
		ctlc <-= nil;
	# keep answering the stream procs until the group is killed
	for(;;) alt {
	incoming <-= nil =>
		;
	(nil, nil, rep) := <-datac =>
		rep <-= -1;
	<-hdrc =>
		;
	<-usedc =>
		;
	<-abortc =>
		;
	<-framec =>
		;
	}
}

failpend(s: ref St)
{
	for(l := s.pend; l != nil; l = tl l)
		(hd l).rep <-= -1;
	s.pend = nil;
}

headers(sid, flags: int, block: array of byte): int
{
	(h, err) := dec.decode(block);
	if(err != nil){
		goaway(9);	# COMPRESSION_ERROR
		return -1;
	}
	s := look(sid);
	if(s != nil){
		# trailers: only END_STREAM matters
		if(flags & Fend)
			rclose(s);
		return 0;
	}
	if(sid <= lastsid || (sid & 1) == 0){
		rst(sid, Eproto);
		return 0;
	}
	lastsid = sid;
	t := ref Tstream(big sid, h, chan of array of byte, chan of array of byte,
		chan[1] of list of Hdr, chan[1] of int);
	s = ref St(sid, t, initwin, nil, chan of array of byte, 0, 0, 0);
	tab[sid%len tab] = s :: tab[sid%len tab];
	spawn receiver(s);
	spawn sender(s);
	if(flags & Fend)
		rclose(s);
	if(!haveCtl && hval(h, "cf-cloudflared-proxy-connection-upgrade") == "control-stream"){
		haveCtl = 1;
		ctlc <-= t;
	}else
		incoming <-= t;
	return 0;
}

hval(h: list of Hdr, k: string): string
{
	for(; h != nil; h = tl h){
		(n, v) := hd h;
		if(n == k)
			return v;
	}
	return nil;
}

sendheaders(s: ref St, h: list of Hdr)
{
	s.hdrsent = 1;
	b := hpack->encode(h);
	flags := Fendh;
	if(len b > maxframe)
		flags = 0;
	n := len b;
	if(n > maxframe)
		n = maxframe;
	writeframe(HEADERS, flags, s.sid, b[0:n]);
	for(b = b[n:]; len b > 0; b = b[n:]){
		n = len b;
		flags = Fendh;
		if(n > maxframe){
			n = maxframe;
			flags = 0;
		}
		writeframe(CONT, flags, s.sid, b[0:n]);
	}
}

endstream(s: ref St)
{
	if(s.ended)
		return;
	s.ended = 1;
	writeframe(DATA, Fend, s.sid, nil);
	if(s.rclosed)
		drop(s.sid);
}

rclose(s: ref St)
{
	if(s.rclosed)
		return;
	s.rclosed = 1;
	s.inq <-= nil;
	if(s.ended)
		drop(s.sid);
}

flushall()
{
	for(k := 0; k < len tab; k++)
		for(l := tab[k]; l != nil; l = tl l)
			flush(hd l);
}

flush(s: ref St)
{
	while(s.pend != nil){
		p := hd s.pend;
		if(p.a == nil){
			endstream(s);
			p.rep <-= 0;
			s.pend = tl s.pend;
			continue;
		}
		n := len p.a - p.o;
		if(n > maxframe)
			n = maxframe;
		if(n > s.win)
			n = s.win;
		if(n > connwin)
			n = connwin;
		if(n <= 0)
			return;
		if(writeframe(DATA, 0, s.sid, p.a[p.o:p.o+n]) < 0){
			failpend(s);
			return;
		}
		s.win -= n;
		connwin -= n;
		p.o += n;
		if(p.o == len p.a){
			p.rep <-= 0;
			s.pend = tl s.pend;
		}
	}
}

# what the edge sends, queued for the application; consumed bytes give
# the window back
receiver(s: ref St)
{
	q, qt: list of array of byte;	# q in order; qt reversed tail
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
			# give the window back, still taking what comes in
			used := len out;
			while(used > 0) alt {
			usedc <-= (s.sid, used) =>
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

# stop reading: the connection forgets the stream; until it has, keep
# taking what it sends
abort(s: ref St)
{
	for(;;) alt {
	<-s.inq =>
		;
	abortc <-= s.sid =>
		return;
	}
}

sender(s: ref St)
{
	t := s.t;
	rep := chan of int;
	failed := 0;
	for(;;) alt {
	h := <-t.resp =>
		if(!failed)
			hdrc <-= (s.sid, h);
	a := <-t.wr =>
		if(!failed){
			datac <-= (s.sid, a, rep);
			if(<-rep < 0)
				failed = 1;
		}
		if(a == nil)
			return;
	}
}
