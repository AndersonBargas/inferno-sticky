implement Aan;

#
# Always-available network link, after Plan 9's aan(8): see module/aan.m.
#
# Wire format.  A connection starts with a hello from the client:
#
#	"aan1" flag[1] id[16] rcvd[4]
#
# flag 0 opens a new session, 1 resumes session `id'; rcvd is how many
# data blocks the client has received in that session.  The server
# answers
#
#	"aan1" status[1] rcvd[4]
#
# status 0 is ok, 1 unknown session, 2 too many sessions.  Then both
# ends send frames
#
#	len[4] seq[4] ack[4] data[len]
#
# seq numbers data blocks from 1; ack is how many blocks the sender has
# received.  A frame with len 0 only carries the ack (the keepalive);
# with len 0 and seq 0xFFFFFFFF it says the sender is closing the
# session.  Integers are big-endian.
#
# The bytes are not authenticated here: mount -C / styxlisten -k push
# SSL over the stream, so a forged frame breaks the SSL record and the
# session ends; it cannot inject data that the other end accepts.
#
# A process that runs out of memory must not leave the others waiting for
# it: with the link down the client tries again, and otherwise the session
# ends and the program reads an error.
#

include "sys.m";
	sys: Sys;
include "dial.m";
	dial: Dial;
include "aan.m";

Magic: con "aan1";
Hellolen: con 4+1+16+4;
Replylen: con 4+1+4;
Hdrlen: con 12;
Maxdata: con 32*1024;
Closeseq: con -1;	# 0xFFFFFFFF
Tick: con 250;		# ms between engine checks
Netq: con 256;		# frames waiting for the network writer
Appq: con 1024;		# blocks waiting to be written to the program
Maxsess: con 16;	# server sessions at once
Maxbackoff: con 4000;	# ms between redials
Nomem: con "out of memory";

Sok, Sunknown, Sbusy: con iota;

Msg: adt {
	seq:	int;
	data:	array of byte;
};

Frame: adt {
	seq:	int;
	ack:	int;
	data:	array of byte;
};

Conn: adt {
	dfd:	ref Sys->FD;
	cfd:	ref Sys->FD;
	peerrcvd:	int;
};

Sess: adt {
	id:	array of byte;
	newconn:	chan of ref Conn;
};

Engine: adt {
	o:	ref Opts;
	id:	array of byte;
	addr:	string;		# client only: where to redial
	app:	ref Sys->FD;
	newconn:	chan of ref Conn;
	netin:	chan of (int, ref Frame);

	q:	array of ref Msg;	# sent, not yet acknowledged
	nq:	int;
	nsent:	int;
	nrcvd:	int;
	ackedto:	int;	# the last ack we sent

	conn:	ref Conn;
	gen:	int;
	rpid:	int;
	wpid:	int;
	netout:	chan of array of byte;
	lastrx:	int;
	lasttx:	int;
	lost:	int;
	redialpid:	int;
	nlinks:	int;

	run:	fn(e: self ref Engine);
	loop:	fn(e: self ref Engine, appin, appout: chan of array of byte, bad, tick: chan of int): (string, int);
	attach:	fn(e: self ref Engine, c: ref Conn): int;
	attach1:	fn(e: self ref Engine, c: ref Conn): int;
	redial:	fn(e: self ref Engine);
	drop:	fn(e: self ref Engine, why: string);
	send:	fn(e: self ref Engine, seq: int, data: array of byte);
	trim:	fn(e: self ref Engine, ack: int);
	log:	fn(e: self ref Engine, s: string);
};

Waiter: adt {
	when:	int;
	c:	chan of int;
	period:	int;	# 0: once
	dead:	int;
};

sessions: list of ref Sess;
nsess := 0;
lk: chan of int;
clockc: chan of ref Waiter;
clockon := 0;

init(): string
{
	sys = load Sys Sys->PATH;
	dial = load Dial Dial->PATH;
	if(dial == nil)
		return sys->sprint("can't load %s: %r", Dial->PATH);
	lk = chan[1] of int;
	lk <-= 1;
	# one clock for every timer and ticker of the module: a process
	# asleep holds a kernel proc, and the Sticky has few of them
	clockc = chan[64] of ref Waiter;
	return nil;
}

defaults(): ref Opts
{
	return ref Opts(2000, 10000, 60*60*1000, 60*60*1000, 0);
}

#
# client
#

client(addr: string, o: ref Opts): (ref Sys->FD, string)
{
	if(o == nil)
		o = defaults();
	id := newid();
	(c, err, nil) := connect(addr, id, 0, 0, o);
	if(c == nil)
		return (nil, err);
	p := array[2] of ref Sys->FD;
	if(sys->pipe(p) < 0){
		hangup(c);
		return (nil, sys->sprint("can't make pipe: %r"));
	}
	e := newengine(o, id, addr, p[1]);
	spawn e.run();
	e.newconn <-= c;
	return (p[0], nil);
}

# dial addr and say hello; fatal is set when redialling cannot help
connect(addr: string, id: array of byte, resume, rcvd: int, o: ref Opts): (ref Conn, string, int)
{
	dc := chan[1] of ref Dial->Connection;
	pidc := chan of int;
	spawn dialproc(addr, pidc, dc);
	pid := <-pidc;
	tc := timer(o.timeout);
	dc0: ref Dial->Connection;
	alt {
	dc0 = <-dc =>
		;
	<-tc =>
		kill(pid);
		return (nil, "dial timed out", 0);
	}
	if(dc0 == nil)
		return (nil, sys->sprint("can't dial %s: %r", addr), 0);
	c := ref Conn(dc0.dfd, dc0.cfd, 0);

	h := array[Hellolen] of byte;
	h[0:] = array of byte Magic;
	h[4] = byte resume;
	h[5:] = id[0:16];
	p32(h, 21, rcvd);
	if(sys->write(c.dfd, h, len h) != len h){
		hangup(c);
		return (nil, sys->sprint("hello: %r"), 0);
	}
	r := array[Replylen] of byte;
	if(timedreadn(c.dfd, r, len r, o.timeout) != len r){
		hangup(c);
		return (nil, "no reply to hello", 0);
	}
	if(string r[0:4] != Magic){
		hangup(c);
		return (nil, "not an aan server", 1);
	}
	case int r[4] {
	Sok =>
		;
	Sunknown =>
		hangup(c);
		return (nil, "server lost the session", 1);
	Sbusy =>
		hangup(c);
		return (nil, "server busy", 0);
	* =>
		hangup(c);
		return (nil, "bad reply to hello", 1);
	}
	c.peerrcvd = g32(r, 5);
	return (c, nil, 0);
}

tryconnect(e: ref Engine, rcvd: int): (ref Conn, string, int)
{
	{
		return connect(e.addr, e.id, 1, rcvd, e.o);
	}exception{
	Nomem+"*" =>
		return (nil, Nomem, 0);
	}
}

dialproc(addr: string, pidc: chan of int, dc: chan of ref Dial->Connection)
{
	pidc <-= sys->pctl(0, nil);
	dc <-= dial->dial(addr, nil);
}

redialer(e: ref Engine, rcvd: int, sync: chan of int)
{
	sync <-= sys->pctl(0, nil);
	backoff := 250;
	for(;;){
		(c, err, fatal) := tryconnect(e, rcvd);
		if(c != nil){
			e.newconn <-= c;
			return;
		}
		e.log("redial: "+err);
		if(fatal){
			e.newconn <-= nil;
			return;
		}
		sys->sleep(backoff);
		backoff *= 2;
		if(backoff > Maxbackoff)
			backoff = Maxbackoff;
	}
}

#
# server
#

accept(dfd, cfd: ref Sys->FD, o: ref Opts): (ref Sys->FD, string)
{
	{
		return accept1(dfd, cfd, o);
	}exception{
	Nomem+"*" =>
		hangup(ref Conn(dfd, cfd, 0));
		return (nil, Nomem);
	}
}

accept1(dfd, cfd: ref Sys->FD, o: ref Opts): (ref Sys->FD, string)
{
	if(o == nil)
		o = defaults();
	h := array[Hellolen] of byte;
	if(timedreadn(dfd, h, len h, o.timeout) != len h || string h[0:4] != Magic){
		hangup(ref Conn(dfd, cfd, 0));
		return (nil, "not an aan client");
	}
	resume := int h[4];
	id := array[16] of byte;
	id[0:] = h[5:21];
	c := ref Conn(dfd, cfd, g32(h, 21));

	e: ref Engine;
	if(resume == 0)
		e = newengine(o, id, nil, nil);	# before lk: it can raise
	<-lk;
	s := findsess(id);
	if(resume == 0){
		if(s != nil || nsess >= Maxsess){
			lk <-= 1;
			refuse(c, Sbusy);
			return (nil, "duplicate session or too many sessions");
		}
		p := array[2] of ref Sys->FD;
		if(sys->pipe(p) < 0){
			lk <-= 1;
			refuse(c, Sbusy);
			return (nil, sys->sprint("can't make pipe: %r"));
		}
		e.app = p[1];
		sessions = ref Sess(id, e.newconn) :: sessions;
		nsess++;
		lk <-= 1;
		spawn e.run();
		e.newconn <-= c;
		return (p[0], nil);
	}
	lk <-= 1;
	if(s == nil){
		refuse(c, Sunknown);
		return (nil, "unknown session");
	}
	# the engine may be on its way out; do not wait for it forever
	tc := timer(o.timeout);
	alt {
	s.newconn <-= c =>
		return (nil, nil);
	<-tc =>
		refuse(c, Sunknown);
		return (nil, "session did not take the connection");
	}
}

refuse(c: ref Conn, status: int)
{
	r := array[Replylen] of {* => byte 0};
	r[0:] = array of byte Magic;
	r[4] = byte status;
	sys->write(c.dfd, r, len r);
	hangup(c);
}

findsess(id: array of byte): ref Sess
{
	for(l := sessions; l != nil; l = tl l)
		if(eqid((hd l).id, id))
			return hd l;
	return nil;
}

forget(id: array of byte)
{
	<-lk;
	r: list of ref Sess;
	for(l := sessions; l != nil; l = tl l)
		if(eqid((hd l).id, id))
			nsess--;
		else
			r = hd l :: r;
	sessions = r;
	lk <-= 1;
}

eqid(a, b: array of byte): int
{
	for(i := 0; i < 16; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

#
# the engine: one per session, on both ends
#

newengine(o: ref Opts, id: array of byte, addr: string, app: ref Sys->FD): ref Engine
{
	now := sys->millisec();
	return ref Engine(o, id, addr, app, chan of ref Conn, chan of (int, ref Frame),
		array[16] of ref Msg, 0, 0, 0, 0,
		nil, 0, -1, -1, nil, now, now, now, -1, 0);
}

Engine.run(e: self ref Engine)
{
	sync := chan of int;
	appin := chan of array of byte;
	appout := chan[Appq] of array of byte;
	tick := chan[1] of int;
	spawn appreader(e.app, appin, sync);
	apid := <-sync;
	bad := chan[1] of int;
	spawn appwriter(e.app, appout, bad, sync);
	<-sync;
	tw := ref Waiter(sys->millisec()+Tick, tick, Tick, 0);
	addwaiter(tw);
	e.app = nil;

	why: string;
	sayclose := 0;
	{
		(why, sayclose) = e.loop(appin, appout, bad, tick);
	}exception{
	Nomem+"*" =>
		why = Nomem;
	}

	if(e.addr == nil)
		forget(e.id);
	tw.dead = 1;
	kill(e.redialpid);
	kill(apid);
	if(e.conn != nil){
		if(sayclose){
			# the writer sends the close frame, then hangs up
			alt {
			e.netout <-= frame(Closeseq, e.nrcvd, nil) =>
				;
			* =>
				;
			}
		}
		kill(e.rpid);
		alt {
		e.netout <-= nil =>
			;
		* =>
			kill(e.wpid);
			hangup(e.conn);
		}
	}
	appout <-= nil;	# the writer exits once the program has everything
	e.log(why);
}

# until the session ends: why, and whether it was closed by this end
Engine.loop(e: self ref Engine, appin, appout: chan of array of byte, bad, tick: chan of int): (string, int)
{
	why := "";
	sayclose := 0;
Loop:
	for(;;) alt {
	d := <-appin =>
		if(d == nil){
			why = "closed by this end";
			sayclose = 1;
			break Loop;
		}
		e.nsent++;
		if(e.nq == len e.q){
			nq := array[2*len e.q] of ref Msg;
			nq[0:] = e.q;
			e.q = nq;
		}
		e.q[e.nq++] = ref Msg(e.nsent, d);
		if(e.conn != nil)
			e.send(e.nsent, d);

	<-bad =>
		why = "can't write to the program";
		sayclose = 1;
		break Loop;

	(g, f) := <-e.netin =>
		if(g != e.gen || e.conn == nil)
			continue;
		if(f == nil){
			e.drop("connection broken");
			continue;
		}
		e.lastrx = sys->millisec();
		if(f.seq == Closeseq && len f.data == 0){
			why = "closed by the other end";
			break Loop;
		}
		if(f.ack < 0 || f.ack > e.nsent){
			why = "bad ack";
			break Loop;
		}
		e.trim(f.ack);
		if(len f.data > 0){
			if(f.seq == e.nrcvd+1){
				e.nrcvd++;
				appout <-= f.data;
				if(e.nrcvd - e.ackedto >= 32)
					e.send(0, nil);
			}else if(f.seq > e.nrcvd+1)
				e.drop("sequence gap");
			# else a block already received: sent again after a reconnect
		}

	c := <-e.newconn =>
		e.redialpid = -1;
		if(c == nil){
			why = "session lost";
			break Loop;
		}
		if(e.attach(c) < 0){
			why = "peer is ahead of us";
			break Loop;
		}

	<-tick =>
		now := sys->millisec();
		if(e.conn != nil){
			if(now - e.lastrx > e.o.timeout)
				e.drop(sys->sprint("nothing heard for %d ms", now - e.lastrx));
			else if(now - e.lasttx >= e.o.keepalive)
				e.send(0, nil);
		}else if(e.addr != nil){
			if(now - e.lost > e.o.giveup){
				why = "gave up redialling";
				break Loop;
			}
			if(e.redialpid < 0)
				e.redial();
		}else if(now - e.lost > e.o.linger){
			why = "client did not come back";
			break Loop;
		}
	}
	return (why, sayclose);
}

# a new connection for this session; -1 if it cannot be used
Engine.attach(e: self ref Engine, c: ref Conn): int
{
	{
		return e.attach1(c);
	}exception{
	Nomem+"*" =>
		e.conn = c;		# the client dials again
		e.drop(Nomem);
		return 0;
	}
}

Engine.attach1(e: self ref Engine, c: ref Conn): int
{
	if(e.conn != nil)
		e.drop("replaced by a new connection");
	if(c.peerrcvd > e.nsent || c.peerrcvd < 0){
		hangup(c);
		return -1;
	}
	e.gen++;
	e.conn = c;
	e.netout = chan[Netq] of array of byte;
	sync := chan of int;
	spawn netwriter(c, e.netout, sync);
	e.wpid = <-sync;
	if(e.addr == nil){
		# server: answer the hello
		r := array[Replylen] of byte;
		r[0:] = array of byte Magic;
		r[4] = byte Sok;
		p32(r, 5, e.nrcvd);
		e.netout <-= r;
	}
	spawn netreader(c.dfd, e.gen, e.netin, sync);
	e.rpid = <-sync;
	now := sys->millisec();
	e.lastrx = now;
	e.trim(c.peerrcvd);
	if(e.nlinks++ > 0)
		e.log(sys->sprint("link back after %d ms, resending %d blocks", now - e.lost, e.nq));
	for(i := 0; i < e.nq && e.conn != nil; i++)
		e.send(e.q[i].seq, e.q[i].data);
	if(e.conn == nil)
		return 0;
	if(e.nq == 0)
		e.send(0, nil);
	return 0;
}

Engine.drop(e: self ref Engine, why: string)
{
	if(e.conn == nil)
		return;
	e.log("link lost: "+why);
	hangup(e.conn);
	kill(e.rpid);
	kill(e.wpid);
	e.rpid = e.wpid = -1;
	e.conn = nil;
	e.netout = nil;
	e.gen++;
	e.lost = sys->millisec();
	if(e.addr != nil)
		e.redial();
}

# with no memory for it now, the next tick tries again
Engine.redial(e: self ref Engine)
{
	{
		sync := chan of int;
		spawn redialer(e, e.nrcvd, sync);
		e.redialpid = <-sync;
	}exception{
	Nomem+"*" =>
		e.redialpid = -1;
	}
}

Engine.send(e: self ref Engine, seq: int, data: array of byte)
{
	if(e.conn == nil)
		return;
	alt {
	e.netout <-= frame(seq, e.nrcvd, data) =>
		e.lasttx = sys->millisec();
		e.ackedto = e.nrcvd;
	* =>
		e.drop("network writer is stuck");
	}
}

Engine.trim(e: self ref Engine, ack: int)
{
	n := 0;
	while(n < e.nq && e.q[n].seq <= ack)
		n++;
	if(n == 0)
		return;
	e.q[0:] = e.q[n:e.nq];
	for(i := e.nq - n; i < e.nq; i++)
		e.q[i] = nil;
	e.nq -= n;
}

Engine.log(e: self ref Engine, s: string)
{
	if(e.o.verbose){
		side := "server";
		if(e.addr != nil)
			side = "client";
		sys->fprint(sys->fildes(2), "aan: %s %s: %s\n", side, hex(e.id[0:4]), s);
	}
}

frame(seq, ack: int, data: array of byte): array of byte
{
	b := array[Hdrlen + len data] of byte;
	p32(b, 0, len data);
	p32(b, 4, seq);
	p32(b, 8, ack);
	if(len data > 0)
		b[Hdrlen:] = data;
	return b;
}

#
# helper processes
#

appreader(fd: ref Sys->FD, c: chan of array of byte, sync: chan of int)
{
	sync <-= sys->pctl(0, nil);
	{
		buf := array[Maxdata] of byte;
		while((n := sys->read(fd, buf, len buf)) > 0){
			d := array[n] of byte;
			d[0:] = buf[0:n];
			c <-= d;
		}
	}exception{
	Nomem+"*" =>
		;
	}
	c <-= nil;
}

appwriter(fd: ref Sys->FD, c: chan of array of byte, bad: chan of int, sync: chan of int)
{
	sync <-= sys->pctl(0, nil);
	ok := 1;
	while((d := <-c) != nil)
		if(ok && sys->write(fd, d, len d) != len d){
			# a hole in the stream: the session ends, or the
			# program would wait for ever for what was lost
			ok = 0;	# keep draining, so the engine never blocks on us
			bad <-= 1;
		}
}

netreader(fd: ref Sys->FD, gen: int, c: chan of (int, ref Frame), sync: chan of int)
{
	sync <-= sys->pctl(0, nil);
	{
		readframes(fd, gen, c);
	}exception{
	Nomem+"*" =>
		;
	}
	c <-= (gen, nil);
}

readframes(fd: ref Sys->FD, gen: int, c: chan of (int, ref Frame))
{
	h := array[Hdrlen] of byte;
	for(;;){
		if(sys->readn(fd, h, Hdrlen) != Hdrlen)
			break;
		n := g32(h, 0);
		if(n < 0 || n > Maxdata)
			break;
		data: array of byte;
		if(n > 0){
			data = array[n] of byte;
			if(sys->readn(fd, data, n) != n)
				break;
		}
		c <-= (gen, ref Frame(g32(h, 4), g32(h, 8), data));
	}
}

netwriter(c: ref Conn, out: chan of array of byte, sync: chan of int)
{
	sync <-= sys->pctl(0, nil);
	while((b := <-out) != nil)
		if(sys->write(c.dfd, b, len b) != len b)
			break;
	hangup(c);
}

clock()
{
	ws: list of ref Waiter;
	for(;;){
		sys->sleep(Tick);
	Drain:
		for(;;) alt {
		w := <-clockc =>
			ws = w :: ws;
		* =>
			break Drain;
		}
		now := sys->millisec();
		keep: list of ref Waiter;
		for(; ws != nil; ws = tl ws){
			w := hd ws;
			if(w.dead)
				continue;
			if(now - w.when >= 0){
				alt {
				w.c <-= 1 =>
					;
				* =>
					;	# the owner is busy; it will see the next one
				}
				if(w.period == 0)
					continue;
				w.when = now + w.period;
			}
			keep = w :: keep;
		}
		ws = keep;
		if(ws == nil){
			# nothing to time: go away rather than hold a kernel proc
			<-lk;
			alt {
			w := <-clockc =>
				ws = w :: nil;
			* =>
				clockon = 0;
				lk <-= 1;
				return;
			}
			lk <-= 1;
		}
	}
}

timer(ms: int): chan of int
{
	c := chan[1] of int;
	addwaiter(ref Waiter(sys->millisec()+ms, c, 0, 0));
	return c;
}

addwaiter(w: ref Waiter)
{
	<-lk;
	clockc <-= w;
	{
		if(!clockon){
			spawn clock();
			clockon = 1;
		}
	}exception e{
	Nomem+"*" =>
		lk <-= 1;	# nobody would time w
		raise e;
	}
	lk <-= 1;
}

timedreadn(fd: ref Sys->FD, buf: array of byte, n: int, ms: int): int
{
	rc := chan[1] of int;
	pidc := chan of int;
	spawn readnproc(fd, buf, n, pidc, rc);
	pid := <-pidc;
	tc := timer(ms);
	alt {
	r := <-rc =>
		return r;
	<-tc =>
		kill(pid);
		return -1;
	}
}

readnproc(fd: ref Sys->FD, buf: array of byte, n: int, pidc: chan of int, rc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	rc <-= sys->readn(fd, buf, n);
}

#
# odds and ends
#

hangup(c: ref Conn)
{
	if(c == nil)
		return;
	if(c.cfd != nil)
		sys->fprint(c.cfd, "hangup");
}

kill(pid: int)
{
	if(pid < 0)
		return;
	fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}

newid(): array of byte
{
	id := array[16] of byte;
	fd := sys->open("/dev/random", Sys->OREAD);
	if(fd == nil || sys->readn(fd, id, len id) != len id){
		# no random device: the clock and the process ids will have to do
		t := sys->millisec();
		p := sys->pctl(0, nil);
		for(i := 0; i < len id; i++){
			t = t*1103515245 + 12345 + p;
			id[i] = byte (t >> 16);
		}
	}
	return id;
}

hex(b: array of byte): string
{
	s := "";
	for(i := 0; i < len b; i++)
		s += sys->sprint("%.2ux", int b[i]);
	return s;
}

p32(b: array of byte, o: int, v: int)
{
	b[o] = byte (v >> 24);
	b[o+1] = byte (v >> 16);
	b[o+2] = byte (v >> 8);
	b[o+3] = byte v;
}

g32(b: array of byte, o: int): int
{
	return (int b[o] << 24) | (int b[o+1] << 16) | (int b[o+2] << 8) | int b[o+3];
}
