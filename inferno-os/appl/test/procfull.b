implement Procfull;

#
# More Dis processes blocked in system calls than the machine has kernel
# processes (scripts/faulttest-qemu.sh; it runs on any kernel).  Each one
# holds a kernel process and its stack (os/port/dis.c, release).
#
#	some	fewer than the table: a new program must start and answer
#		while they are all blocked;
#	many	more than the table: nothing can answer for a while, but
#		all of them must come back and the machine with them;
#	after	the kernel processes and the stacks must be given back.
#

include "sys.m";
	sys: Sys;
include "draw.m";

Procfull: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

Command: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

Some: con 80;
Many: con 200;
Blockms: con 5000;
Slack: con 20;		# kernel processes that may stay behind

fails := 0;

check(what: string, ok: int, got: string)
{
	if(ok)
		sys->print("procfull: %s: ok (%s)\n", what, got);
	else{
		sys->print("procfull: FAIL %s: %s\n", what, got);
		fails++;
	}
}

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;

	# the first round loads what stays loaded
	answer();
	before := nkproc();

	t0 := sys->millisec();
	c := block(Some);
	sys->sleep(1000);
	n := nkproc();
	check("some: blocked", n < 0 || n >= Some, sys->sprint("%d kernel processes", n));
	t := answer();
	check("some: a program answers", t >= 0 && t < 2000, sys->sprint("%d ms", t));
	check("some: before they wake", sys->millisec()-t0 < Blockms,
		sys->sprint("%d ms", sys->millisec()-t0));
	n = wait(c, Some);
	check("some: all came back", n == Some, sys->sprint("%d of %d", n, Some));

	c = block(Many);
	n = wait(c, Many);
	check("many: all came back", n == Many, sys->sprint("%d of %d", n, Many));
	t = answer();
	check("many: a program answers", t >= 0 && t < 2000, sys->sprint("%d ms", t));

	sys->sleep(500);
	n = nkproc();
	check("after: kernel processes", n <= before+Slack,
		sys->sprint("%d, %d before", n, before));

	if(fails == 0)
		sys->print("procfull: all ok\n");
	else
		sys->print("procfull: %d FAILED\n", fails);
}

block(n: int): chan of int
{
	c := chan[n] of int;
	for(i := 0; i < n; i++)
		spawn blocked(c);
	return c;
}

blocked(c: chan of int)
{
	sys->sleep(Blockms);
	c <-= 1;
}

timer(c: chan of int, ms: int)
{
	sys->sleep(ms);
	c <-= 1;
}

wait(c: chan of int, n: int): int
{
	late := chan[1] of int;
	spawn timer(late, 3*Blockms);
	for(i := 0; i < n; i++)
		alt{
		<-c =>
			;
		<-late =>
			return i;
		}
	return n;
}

# run a program with its output in a pipe; ms until it answered
answer(): int
{
	t0 := sys->millisec();
	fds := array[2] of ref Sys->FD;
	if(sys->pipe(fds) < 0)
		return -1;
	spawn run(fds[1]);
	fds[1] = nil;
	buf := array[64] of byte;
	n := sys->read(fds[0], buf, len buf);
	if(n <= 0 || string buf[0:n] != "answer\n")
		return -1;
	return sys->millisec()-t0;
}

run(fd: ref Sys->FD)
{
	sys->pctl(Sys->FORKFD, nil);
	sys->dup(fd.fd, 1);
	fd = nil;
	echo := load Command "/dis/echo.dis";
	if(echo != nil)
		echo->init(nil, "echo" :: "answer" :: nil);
}

# kernel processes alive: procs=n/max in /dev/health; -1 if not there
nkproc(): int
{
	fd := sys->open("/dev/health", Sys->OREAD);
	if(fd == nil)
		return -1;
	buf := array[2048] of byte;
	n := sys->readn(fd, buf, len buf);
	if(n <= 0)
		return -1;
	s := string buf[0:n];
	for(i := 0; i+6 < len s; i++)
		if(s[i:i+6] == "procs=")
			return int s[i+6:];
	return -1;
}
