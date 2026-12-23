implement Memfault;

#
# 9P, and then channels and processes, with the kernel out of memory at each
# of its allocations in turn (a kernel built with FAULTTEST=1;
# scripts/faulttest-qemu.sh).
#
# One round of 9P makes a pipe, exports a directory at one end, mounts it from
# the other, walks, opens, reads a file and the directory, writes one, and
# unmounts: both the client (os/port/devmnt.c) and the server (exportfs.c).
# One round of the VM starts processes that queue up on the same channels, to
# send, to receive and in alt, serves some, and kills the rest where they
# wait: an error half way through must not leave a dead process in a queue.
# `nomem N' in /dev/healthtest refuses the Nth allocation the kernel makes
# from then on.  For N = 1, 2, ... the round must end, each step with the
# right answer or with an error, and the round after it, with nothing
# refused, must be right.  At the end nothing may stay allocated.
#

include "sys.m";
	sys: Sys;
include "draw.m";

Memfault: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

TEST: con "/dev/healthtest";
MNT: con "/n/remote";
SRC: con "/tmp/memfault";
Text: con "what the file says\n";
Roundms: con 10000;
Max: con 2000;			# more allocations than a round makes

P9, Vm: con iota;

Kstack: con 8192+32;		# one, with the header of its block
fails := 0;
at := 0;			# allocations left to the refusal, after a round

bad(s: string)
{
	sys->print("memfault: FAIL %s\n", s);
	fails++;
}

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	(at, nil) = left();
	if(at < 0){
		sys->print("memfault: this kernel has no failpoints (make FAULTTEST=1)\n");
		return;
	}
	sys->pctl(Sys->FORKNS|Sys->NEWPGRP, nil);
	sys->create(SRC, Sys->OREAD, Sys->DMDIR|8r777);
	put(SRC+"/f", Text);

	each(P9, "9P");
	each(Vm, "channels");
	sys->remove(SRC+"/g");
	sys->remove(SRC+"/f");
	sys->remove(SRC);
	if(fails == 0)
		sys->print("memfault: all ok\n");
	else
		sys->print("memfault: %d FAILED\n", fails);
}

each(kind: int, name: string)
{
	s: string;
	for(i := 0; i < 3; i++)
		if((s = round(kind, 0)) != nil){
			bad(name+", plain: "+s);
			return;
		}
	m0 := 0;
	nerr := 0;
	for(n := 1; n < Max; n++){
		s = round(kind, n);
		last := at > 0;		# the round was over before the Nth
		if(s == "timeout"){
			bad(sys->sprint("%s, allocation %d: the round never ended", name, n));
			break;
		}
		if(len s > 6 && s[0:6] == "wrong:")
			bad(sys->sprint("%s, allocation %d: %s", name, n, s));
		if(s != nil)
			nerr++;
		if((s = round(kind, 0)) != nil){
			bad(sys->sprint("%s, after allocation %d: %s", name, n, s));
			break;
		}
		if(n == 8)
			m0 = mainmem();
		if(last)
			break;
	}
	if(n >= Max)
		bad("no end to the allocations of a round");
	sys->sleep(500);
	m1 := mainmem();
	sys->print("memfault: %s: %d allocations refused, %d rounds with an error, %d bytes more\n",
		name, n-1, nerr, m1-m0);
	if(m1-m0 > 16*1024)
		bad(sys->sprint("%s: %d bytes stay allocated", name, m1-m0));
}

# one round with the nth allocation refused; nil, an error, "wrong: ..."
# or "timeout"
round(kind, n: int): string
{
	rc := chan[1] of string;
	pidc := chan of int;
	spawn work(kind, n, pidc, rc);
	pid := <-pidc;
	late := chan[1] of int;
	spawn timer(late, pidc);
	tpid := <-pidc;
	s: string;
	alt {
	s = <-rc =>
		;
	<-late =>
		s = "timeout";
	}
	(at, nil) = left();
	arm(0);
	kill(pid, "killgrp");
	kill(tpid, "kill");
	return s;
}

timer(c: chan of int, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	sys->sleep(Roundms);
	c <-= 1;
}

work(kind, n: int, pidc: chan of int, rc: chan of string)
{
	pidc <-= sys->pctl(Sys->NEWPGRP|Sys->FORKNS, nil);
	{
		arm(n);
		s: string;
		if(kind == P9)
			s = steps();
		else
			s = queues(n != 0);
		rc <-= s;
	}exception e{
	"*" =>
		rc <-= "exception: "+e;
	}
	if(kind == Vm)
		sys->sleep(Roundms*2);	# killgrp goes by the pid of this one
}

steps(): string
{
	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0)
		return sys->sprint("pipe: %r");
	if(sys->export(fds[1], SRC, Sys->EXPASYNC) < 0)
		return sys->sprint("export: %r");
	fds[1] = nil;
	if(sys->mount(fds[0], nil, MNT, Sys->MREPL|Sys->MCREATE, nil) < 0)
		return sys->sprint("mount: %r");
	fds[0] = nil;
	s := files();
	if(sys->unmount(nil, MNT) < 0 && s == nil)
		s = sys->sprint("unmount: %r");
	return s;
}

files(): string
{
	fd := sys->open(MNT+"/f", Sys->OREAD);
	if(fd == nil)
		return sys->sprint("open: %r");
	buf := array[100] of byte;
	n := sys->read(fd, buf, len buf);
	if(n < 0)
		return sys->sprint("read: %r");
	if(string buf[0:n] != Text)
		return sys->sprint("wrong: read %d bytes", n);
	(ok, d) := sys->fstat(fd);
	if(ok < 0)
		return sys->sprint("stat: %r");
	if(d.name != "f" || int d.length != len Text)
		return "wrong: stat "+d.name;
	fd = sys->open(MNT, Sys->OREAD);
	if(fd == nil)
		return sys->sprint("open the directory: %r");
	(nd, nil) := sys->dirread(fd);
	if(nd < 0)
		return sys->sprint("dirread: %r");
	if(nd == 0)
		return "wrong: an empty directory";
	fd = sys->create(MNT+"/g", Sys->OWRITE, 8r666);
	if(fd == nil)
		return sys->sprint("create: %r");
	if(sys->write(fd, buf, n) != n)
		return sys->sprint("write: %r");
	return nil;
}

Nalt: con 4;
Nsend: con 5;

queues(refused: int): string
{
	a := chan of int;
	b := chan of int;
	full := chan of int;
	done := chan[Nalt+Nsend] of int;	# nobody waits in it
	for(i := 0; i < Nalt; i++)
		spawn alter(a, b, done);
	for(i = 0; i < Nsend; i++)
		spawn sender(full, done);
	sys->sleep(5);			# they are all in their queues
	sent := 0;
	for(i = 0; i < Nalt-1; i++)
		alt {
		a <-= 7 =>
			sent++;
		b <-= 7 =>
			sent++;
		* =>
			;
		}
	got := 0;
	for(i = 0; i < Nsend-1; i++)
		alt {
		v := <-full =>
			if(v != 9)
				return "wrong: a value from the channel";
			got++;
		* =>
			;
		}
	sys->sleep(5);
	ndone := 0;
	for(;;) alt {
	<-done =>
		ndone++;
	* =>
		if(!refused && (sent != Nalt-1 || got != Nsend-1 || ndone != sent+got))
			return sys->sprint("wrong: %d sent, %d received, %d done", sent, got, ndone);
		if(ndone < sent+got)
			return "wrong: a process served that did not go on";
		return nil;
	}
}

alter(a, b, done: chan of int)
{
	{
		alt {
		<-a =>
			;
		<-b =>
			;
		}
		done <-= 1;
	}exception{
	"out of memory*" =>
		;
	}
}

sender(c, done: chan of int)
{
	{
		c <-= 9;
		done <-= 1;
	}exception{
	"out of memory*" =>
		;
	}
}

arm(n: int)
{
	put(TEST, sys->sprint("nomem %d", n));
}

# allocations to the next refusal, and refused so far
left(): (int, int)
{
	(n, l) := sys->tokenize(get(TEST), " \n");
	if(n < 2)
		return (-1, -1);
	return (int hd l, int hd tl l);
}

put(name, s: string)
{
	fd := sys->open(name, Sys->OWRITE);
	if(fd == nil)
		fd = sys->create(name, Sys->OWRITE, 8r666);
	if(fd == nil || sys->fprint(fd, "%s", s) < 0)
		bad(sys->sprint("%s: %r", name));
}

get(name: string): string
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

kill(pid: int, how: string)
{
	fd := sys->open("/prog/" + string pid + "/ctl", Sys->OWRITE);
	if(fd != nil)
		sys->fprint(fd, "%s", how);
}

# kernel stacks in the main pool: idle kernel processes come and go
stacks(): int
{
	(n, l) := sys->tokenize(get("/dev/healthtest"), " \n");
	if(n < 3)
		return 0;
	return int hd tl tl l;
}

# cursize of the main pool, without them
mainmem(): int
{
	(nil, lines) := sys->tokenize(get("/dev/memory"), "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " ");
		if(n == 8 && hd tl tl tl tl tl tl tl f == "main")
			return int hd f - Kstack*stacks();
	}
	return 0;
}
