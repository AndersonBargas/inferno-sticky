implement Styxfault;

#
# Broken peers on both sides of a 9P connection, over a pipe
# (scripts/faulttest-qemu.sh; it runs on any kernel, the failures it
# looks for are the kernel's).
#
# Client side (os/port/devmnt.c): a server that repeats a reply, answers
# a tag nobody used, sends an Rread too short to hold its count or with a
# count that wraps, never answers, answers after the Rflush, takes only
# tiny messages, or hangs up.  Each operation must end, with the data or
# with an error, and the next one must work.
#
# Server side (os/port/exportfs.c): a client that uses a fid before its
# Rattach, sends more blocked reads than the machine has processes, and
# flushes them all or just goes away.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "styx.m";
	styx: Styx;
	Tmsg, Rmsg: import styx;

Styxfault: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

MNT: con "/n/remote";
SRC: con "/n/client";
Data: con "hello from the other side\n";
Nround: con 100;
Nread: con 100;		# blocked reads: more than one export may take

Kstack: con 8192+32;		# one, with the header of its block
fails := 0;

check(what: string, ok: int, got: string)
{
	if(ok)
		sys->print("styxfault: %s: ok\n", what);
	else{
		sys->print("styxfault: FAIL %s: %s\n", what, got);
		fails++;
	}
}

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	styx = load Styx Styx->PATH;
	if(styx == nil){
		sys->print("styxfault: FAIL no %s: %r\n", Styx->PATH);
		return;
	}
	styx->init();
	sys->pctl(Sys->FORKNS, nil);
	sys->bind("#p", "/prog", Sys->MREPL);

	tick = chan of int;
	pid := chan of int;
	spawn clock(pid);
	clockpid := <-pid;
	client();
	server();
	kill(clockpid);
	if(fails == 0)
		sys->print("styxfault: all ok\n");
	else
		sys->print("styxfault: %d FAILED\n", fails);
}

# ---------------------------------------------------------- client side

# what the server does with a Tread, by the name of the file
Good, Dup, Stray, Short, Wrap, Silent, Late, Hang: con iota;
names := array[] of { "good", "dup", "stray", "short", "wrap", "silent", "late", "hang" };

rawread(tag, size, count: int): array of byte
{
	a := array[size] of { * => byte 0 };
	a[0] = byte size;
	a[4] = byte Styx->Rread;
	a[5] = byte tag;
	a[6] = byte (tag>>8);
	for(i := 0; i < 4 && 7+i < size; i++)
		a[7+i] = byte (count >> (8*i));
	return a;
}

serve(fd: ref Sys->FD, msize: int, asked: chan of int)
{
	paths := array[64] of { * => 0 };	# by fid, modulo
	late := -1;
	put := fd;
	for(;;){
		t := Tmsg.read(fd, 0);
		if(t == nil)
			return;
		r: ref Rmsg;
		pick m := t {
		Readerror =>
			return;
		Version =>
			r = ref Rmsg.Version(m.tag, msize, m.version);
		Attach =>
			r = ref Rmsg.Attach(m.tag, Sys->Qid(big 100, 0, Sys->QTDIR));
		Walk =>
			qids := array[len m.names] of Sys->Qid;
			p := paths[m.fid & 63];
			for(i := 0; i < len m.names; i++){
				p = 0;
				for(j := 0; j < len names; j++)
					if(names[j] == m.names[i])
						p = j;
				qids[i] = Sys->Qid(big p, 0, 0);
			}
			paths[m.newfid & 63] = p;
			r = ref Rmsg.Walk(m.tag, qids);
		Open =>
			r = ref Rmsg.Open(m.tag, Sys->Qid(big paths[m.fid & 63], 0, 0), 0);
		Read =>
			ok := ref Rmsg.Read(m.tag, array of byte Data);
			case paths[m.fid & 63] {
			Dup =>
				b := ok.pack();
				sys->write(put, b, len b);
				r = ok;
			Stray =>
				b := (ref Rmsg.Read(m.tag+1000, array of byte Data)).pack();
				sys->write(put, b, len b);
				r = ok;
			Short =>
				b := rawread(m.tag, 8, 0);
				sys->write(put, b, len b);
				continue;
			Wrap =>
				b := rawread(m.tag, 15, -16);
				sys->write(put, b, len b);
				continue;
			Silent =>
				asked <-= m.tag;
				continue;
			Late =>
				late = m.tag;
				asked <-= m.tag;
				continue;
			Hang =>
				return;
			* =>
				r = ok;
			}
		Flush =>
			r = ref Rmsg.Flush(m.tag);
			if(m.oldtag == late){
				b := r.pack();
				sys->write(put, b, len b);
				r = ref Rmsg.Read(late, array of byte Data);
				late = -1;
			}
		Clunk =>
			r = ref Rmsg.Clunk(m.tag);
		* =>
			r = ref Rmsg.Error(t.tag, "not here");
		}
		b := r.pack();
		{
			if(sys->write(put, b, len b) != len b)
				return;
		} exception {
		"write on closed pipe" =>
			return;
		}
	}
}

# One clock for every timeout: a process asleep takes a process of the
# kernel, and there are 64.
tick: chan of int;

clock(pid: chan of int)
{
	pid <-= sys->pctl(0, nil);
	for(;;){
		sys->sleep(100);
		alt {
		tick <-= 0 =>
			;
		* =>
			;
		}
	}
}

getfile(name: string, pid: chan of int, rc: chan of string)
{
	pid <-= sys->pctl(0, nil);
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil){
		rc <-= sys->sprint("open: %r");
		return;
	}
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n < 0)
		rc <-= sys->sprint("read: %r");
	else
		rc <-= string buf[0:n];
}

# the contents or the error, "timeout" after 3 s
get(name: string): string
{
	pid := chan of int;
	rc := chan[1] of string;
	spawn getfile(name, pid, rc);
	<-pid;
	for(i := 0; i < 30; i++) alt {
	s := <-rc =>
		return s;
	<-tick =>
		;
	}
	return "timeout";
}

kill(pid: int)
{
	fd := sys->open("/prog/" + string pid + "/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "kill");
}

# mount a server of this kind; the channel says when a silent read came
mnt(msize: int): (int, chan of int)
{
	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0)
		return (-1, nil);
	asked := chan[Nround] of int;
	spawn serve(fds[1], msize, asked);
	fds[1] = nil;
	return (sys->mount(fds[0], nil, MNT, Sys->MREPL, nil), asked);
}

iserr(s: string): int
{
	return len s > 6 && (s[0:5] == "read:" || s[0:5] == "open:");
}

client()
{
	(n, asked) := mnt(8192+24);
	if(n < 0){
		check("mount", 0, sys->sprint("%r"));
		return;
	}
	s := get(MNT+"/good");
	check("plain read", s == Data, s);

	# A reply kept shows as growth in every quarter of the rounds.  One
	# step is not that: devmnt keeps up to ten requests with their 8 KB
	# buffers (rpcfree), and adds one the first time the clunk of a file
	# overlaps the next open, whenever that happens.
	grown := 16r7fffffff;
	m0 := 0;
	for(i := 0; i < Nround; i++){
		if((s = get(MNT+"/dup")) != Data || (s = get(MNT+"/stray")) != Data)
			break;
		if((i+1) % (Nround/4) == 0){
			m1 := mainmem();
			if(m0 != 0 && m1-m0 < grown)
				grown = m1-m0;
			m0 = m1;
		}
	}
	check("repeated and unknown replies", s == Data, s);
	check("they keep no memory", grown < 2048, sys->sprint("%d bytes or more in every %d rounds", grown, Nround/4));

	s = get(MNT+"/short");
	check("Rread without its count", iserr(s), s);
	s = get(MNT+"/good");
	check("and the next read", s == Data, s);
	s = get(MNT+"/wrap");
	check("Rread with a count that wraps", iserr(s), s);
	s = get(MNT+"/good");
	check("and the next read", s == Data, s);

	s = killed("silent", asked);
	check("kill of a read nobody answers", s == Data, s);
	s = killed("late", asked);
	check("reply after the Rflush", s == Data, s);

	s = get(MNT+"/hang");
	check("hangup in the middle of a read", iserr(s), s);
	s = get(MNT+"/good");
	check("use after the hangup", iserr(s), s);
	sys->unmount(nil, MNT);

	(n, asked) = mnt(256);
	check("mount with 256-byte messages", n >= 0, sys->sprint("%r"));
	long := "/";
	while(len long < 100)
		long += "x";
	s = get(MNT+long+long+long);
	check("walk longer than the msize", iserr(s), s);
	s = get(MNT+"/good");
	check("and the next read", s == Data, s);
	sys->unmount(nil, MNT);
}

# kill a process blocked reading the file; what the next read gives
killed(name: string, asked: chan of int): string
{
	pid := chan of int;
	rc := chan[1] of string;
	spawn getfile(MNT+"/"+name, pid, rc);
	p := <-pid;
	seen := 0;
	for(i := 0; i < 30 && !seen; i++) alt {
	<-asked =>
		seen = 1;
	<-tick =>
		;
	}
	if(!seen)
		return "the read did not reach the server";
	kill(p);
	sys->sleep(200);
	fd := sys->open("/prog/" + string p + "/status", Sys->OREAD);
	if(fd != nil)
		return "still there";
	return get(MNT+"/good");
}

# ---------------------------------------------------------- server side

send(fd: ref Sys->FD, t: ref Tmsg)
{
	b := t.pack();
	sys->write(fd, b, len b);
}

replies(fd: ref Sys->FD, c: chan of ref Rmsg, pid: chan of int)
{
	pid <-= sys->pctl(0, nil);
	do{
		r := Rmsg.read(fd, 0);
		c <-= r;
		if(r == nil)
			break;
		pick m := r {
		Readerror =>
			return;
		}
	}while(1);
}

# the next reply within 3 s
reply(c: chan of ref Rmsg): ref Rmsg
{
	for(i := 0; i < 30; i++) alt {
	r := <-c =>
		return r;
	<-tick =>
		;
	}
	return nil;
}

rtext(r: ref Rmsg): string
{
	if(r == nil)
		return "no reply";
	return r.text();
}

server()
{
	if(sys->bind("#|", SRC, Sys->MREPL) < 0){
		check("bind of a pipe", 0, sys->sprint("%r"));
		return;
	}
	m0 := 0;
	for(i := 0; i < 6; i++){
		# flushed in the even rounds; in the others the client goes away
		if(!flood(i, i%2 == 0))
			break;
		sys->sleep(500);
		if(i == 2)
			m0 = mainmem();
	}
	m1 := mainmem();
	check("clients that went away keep no memory", m1-m0 < 8192, sys->sprint("%d bytes", m1-m0));
}

flood(round, flush: int): int
{
	f0 := fails;
	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0 || sys->export(fds[1], SRC, Sys->EXPASYNC) < 0){
		check("export", 0, sys->sprint("%r"));
		return 0;
	}
	fd := fds[0];
	fds = nil;
	c := chan[Nread*2+8] of ref Rmsg;
	pidc := chan of int;
	spawn replies(fd, c, pidc);
	rpid := <-pidc;
	send(fd, ref Tmsg.Version(Styx->NOTAG, 8192+24, Styx->VERSION));
	r := reply(c);

	# Tattach and the Twalk of its fid in one write
	a := (ref Tmsg.Attach(1, 1, Styx->NOFID, "x", "")).pack();
	w := (ref Tmsg.Walk(2, 1, 2, array[] of { "data" })).pack();
	b := array[len a + len w] of byte;
	b[0:] = a;
	b[len a:] = w;
	sys->write(fd, b, len b);
	r1 := reply(c);
	r2 := reply(c);
	if(r == nil || r1 == nil || r2 == nil){
		check("walk before the Rattach", 0, rtext(r1)+" "+rtext(r2));
		return 0;
	}
	if(round == 0)
		check("walk before the Rattach", 1, nil);

	send(fd, ref Tmsg.Walk(3, 1, 3, array[] of { "data" }));
	r = reply(c);
	send(fd, ref Tmsg.Open(4, 3, Styx->OREAD));
	r = reply(c);
	if(r == nil || tagof r != tagof Rmsg.Open){
		check("open over the export", 0, rtext(r));
		return 0;
	}
	for(i := 0; i < Nread; i++)
		send(fd, ref Tmsg.Read(100+i, 3, big 0, 16));
	sys->sleep(500);
	nerr := 0;
	refused := array[Nread] of { * => 0 };
	for(i = 0; i < 5; ) alt {
	r = <-c =>
		if(r != nil && r.tag >= 100 && r.tag < 100+Nread && tagof r == tagof Rmsg.Error){
			refused[r.tag-100] = 1;
			nerr++;
		}else{
			check("blocked reads", 0, rtext(r));
			return 0;
		}
	<-tick =>
		i++;
	}
	if(round == 0 || nerr == 0 || nerr == Nread)
		check("a limit for blocked reads", nerr > 0 && nerr < Nread, sys->sprint("%d of %d refused", nerr, Nread));

	# this machine still makes processes and mounts
	(n, nil) := mnt(8192+24);
	s := "mount failed";
	if(n >= 0)
		s = get(MNT+"/good");
	sys->unmount(nil, MNT);
	if(round == 0 || s != Data)
		check("local service meanwhile", s == Data, s);

	if(flush){
		want := 0;
		for(i = 0; i < Nread; i++)
			if(!refused[i]){
				send(fd, ref Tmsg.Flush(300+i, 100+i));
				want++;
			}
		for(i = 0; i < want; ){
			r = reply(c);
			if(r == nil)
				break;
			if(r.tag >= 300)
				i++;
		}
		if(round == 0 || i != want)
			check("flush of every one", i == want, sys->sprint("%d of %d", i, want));
		send(fd, ref Tmsg.Walk(5, 1, 4, nil));
		r = reply(c);
		if(r == nil || tagof r != tagof Rmsg.Walk)
			check("the connection after the flushes", 0, rtext(r));
	}
	# replies() holds the last reference to our end
	fd = nil;
	kill(rpid);
	return fails == f0;
}

readfile(name: string): string
{
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	return string buf[0:n];
}

# kernel stacks in the main pool: idle kernel processes come and go
stacks(): int
{
	(n, l) := sys->tokenize(readfile("/dev/healthtest"), " \n");
	if(n < 3)
		return 0;
	return int hd tl tl l;
}

# cursize of the main pool, without them
mainmem(): int
{
	(nil, lines) := sys->tokenize(readfile("/dev/memory"), "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " ");
		if(n == 8 && hd tl tl tl tl tl tl tl f == "main")
			return int hd f - Kstack*stacks();
	}
	return 0;
}
