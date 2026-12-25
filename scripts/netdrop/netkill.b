implement Netkill;

#
# Programs with a remote file open, for scripts/netdrop/kill.py to kill while
# the network is quiet.  It is not in any image: the test copies it over.
#
#	netkill read n file	n processes read it, over and over
#	netkill open n file	n processes open it and close it, over and over
#	netkill close n file	the same, but wait before the close and not after
#	netkill hold n file	n processes have it open and wait on a channel
#	netkill flush n file	n times, a server gets in one piece some requests, the
#				cancellation of the last and one more (no network)
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "styx.m";
	styx: Styx;
	Tmsg, Rmsg: import styx;

Netkill: module
{
	init:	fn(nil: ref Draw->Context, args: list of string);
};

Nstat: con 8;		# requests queued before the one that is cancelled
Nbusy: con 45;		# reads that block; twice this is over 3/4 of the processes

init(nil: ref Draw->Context, args: list of string)
{
	sys = load Sys Sys->PATH;
	if(len args != 4)
		raise "fail:usage";
	args = tl args;
	mode := hd args;
	n := int hd tl args;
	file := hd tl tl args;
	sys->pctl(Sys->NEWPGRP, nil);
	if(mode == "flush"){
		flush(n);
		return;
	}
	ready := chan of string;
	for(i := 0; i < n; i++)
		case mode {
		"read" =>
			spawn reader(file, ready);
		"open" =>
			spawn opener(file, ready);
		"close" =>
			spawn closer(file, ready);
		"hold" =>
			spawn holder(file, ready);
		* =>
			raise "fail:usage";
		}
	bad := "";
	for(i = 0; i < n; i++)
		if((e := <-ready) != nil)
			bad = e;
	if(bad != nil)
		sys->print("netkill: %s: %s\n", mode, bad);
	else
		sys->print("netkill: %d %s\n", n, mode);
}

reader(file: string, ready: chan of string)
{
	fd := sys->open(file, Sys->OREAD);
	if(fd == nil){
		ready <-= sys->sprint("%r");
		return;
	}
	ready <-= nil;
	buf := array[4096] of byte;
	while(sys->pread(fd, buf, len buf, big 0) > 0)
		sys->sleep(50);
	sys->print("netkill: read: %r\n");
}

opener(file: string, ready: chan of string)
{
	ready <-= nil;
	while(sys->open(file, Sys->OREAD) != nil)
		sys->sleep(50);
	sys->print("netkill: open: %r\n");
}

closer(file: string, ready: chan of string)
{
	ready <-= nil;
	while((fd := sys->open(file, Sys->OREAD)) != nil){
		sys->sleep(50);
		fd = nil;
	}
	sys->print("netkill: close: %r\n");
}

holder(file: string, ready: chan of string)
{
	fd := sys->open(file, Sys->OREAD);
	if(fd == nil){
		ready <-= sys->sprint("%r");
		return;
	}
	ready <-= nil;
	never := chan of int;
	<-never;
	fd = nil;
}

cat(l: list of ref Tmsg): array of byte
{
	b := array[0] of byte;
	for(; l != nil; l = tl l){
		m := (hd l).pack();
		nb := array[len b + len m] of byte;
		nb[0:] = b;
		nb[len b:] = m;
		b = nb;
	}
	return b;
}

# the client's end of an export of dir, with fid 1 at its root
client(dir: string): ref Sys->FD
{
	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0 || sys->export(fds[1], dir, Sys->EXPASYNC) < 0){
		sys->print("netkill: export: %r\n");
		raise "fail:export";
	}
	rpc(fds[0], ref Tmsg.Version(Styx->NOTAG, 8192+24, Styx->VERSION));
	rpc(fds[0], ref Tmsg.Attach(1, 1, Styx->NOFID, "x", ""));
	return fds[0];
}

send(fd: ref Sys->FD, l: list of ref Tmsg)
{
	b := cat(l);
	sys->write(fd, b, len b);
}

rpc(fd: ref Sys->FD, t: ref Tmsg)
{
	send(fd, t :: nil);
	Rmsg.read(fd, 0);
}

#
# Reads of an empty pipe take the processes the servers may have, so that the
# requests of another client stay in the queue.  With several in one write,
# the one cancelled is still the last there when the Tflush comes.  The one
# after that must be answered.
#
flush(n: int)
{
	styx = load Styx Styx->PATH;
	styx->init();
	sys->pctl(Sys->FORKNS, nil);
	busy := array[2] of ref Sys->FD;
	for(i := 0; i < len busy; i++){
		sys->bind("#|", "/n/client", Sys->MREPL);
		busy[i] = client("/n/client");
		rpc(busy[i], ref Tmsg.Walk(1, 1, 2, array[] of {"data"}));
		rpc(busy[i], ref Tmsg.Open(1, 2, Sys->OREAD));
		for(t := 0; t < Nbusy; t++)
			send(busy[i], ref Tmsg.Read(t, 2, big 0, 16) :: nil);
	}
	sys->sleep(500);
	fd := client("/");
	last := Nstat+3;
	for(i = 0; i < n; i++){
		l := ref Tmsg.Flush(Nstat+2, Nstat+1) :: ref Tmsg.Stat(last, 1) :: nil;
		for(t := Nstat+1; t > 0; t--)
			l = ref Tmsg.Stat(t, 1) :: l;
		send(fd, l);
		# all but the one cancelled, which may be answered too
		for(want := Nstat+2; want > 0; )
			if(Rmsg.read(fd, 0).tag != Nstat+1)
				want--;
	}
	sys->print("netkill: %d flush\n", n);
}
