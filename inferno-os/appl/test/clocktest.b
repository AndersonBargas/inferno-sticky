implement Clocktest;

#
# The clocks, seen from Dis, while a counter of the kernel goes round
# (scripts/clocktest-qemu.py starts the counters near their end; it runs
# on any kernel).
#
#	clocktest [seconds]
#
#	sleep	processes asleep for different times: none may wake early,
#		none may stay asleep;
#	time	/dev/time must advance as Sys->millisec does.
#
# Only differences of Sys->millisec are used: those are right when it
# wraps.
#

include "sys.m";
	sys: Sys;
include "draw.m";

Clocktest: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

Late: con 3000;		# ms: a busy host in QEMU
Drift: con 1000;	# ms between the two clocks

periods := array[] of {10, 30, 70, 200, 500, 1100, 2300, 5000};

Nap: adt {
	since:	int;	# millisec when it fell asleep
	n:	int;	# naps taken
	early:	int;
	late:	int;
	worst:	int;	# ms over
};

fails := 0;
stop := 0;

init(nil: ref Draw->Context, args: list of string)
{
	sys = load Sys Sys->PATH;
	secs := 60;
	if(args != nil && tl args != nil)
		secs = int hd tl args;

	naps := array[len periods] of ref Nap;
	for(i := 0; i < len periods; i++){
		naps[i] = ref Nap(sys->millisec(), 0, 0, 0, 0);
		spawn napper(naps[i], periods[i]);
	}

	fd := sys->open("/dev/time", Sys->OREAD);
	t0 := gettime(fd);
	m0 := sys->millisec();
	drift := big 0;
	# counted, not timed: a clock that stops must not stop the test
	for(i = 0; i < 5*secs; i++){
		sys->sleep(200);
		t := gettime(fd);
		d := (t-t0)/big 1000 - big (sys->millisec()-m0);
		if(d < big 0)
			d = -d;
		if(d > drift)
			drift = d;
	}
	check("time", drift <= big Drift, sys->sprint("/dev/time and millisec %bd ms apart", drift));

	stop = 1;
	now := sys->millisec();
	for(i = 0; i < len periods; i++){
		n := naps[i];
		asleep := now - n.since;
		check(sys->sprint("sleep %d", periods[i]),
			n.n > 0 && n.early == 0 && n.late == 0 && asleep <= periods[i]+Late,
			sys->sprint("%d naps, %d early, %d late, worst +%d ms, asleep for %d ms",
				n.n, n.early, n.late, n.worst, asleep));
	}
	if(fails == 0)
		sys->print("clocktest: all ok\n");
	else
		sys->print("clocktest: %d FAILED\n", fails);
}

napper(n: ref Nap, ms: int)
{
	while(!stop){
		n.since = sys->millisec();
		sys->sleep(ms);
		d := sys->millisec() - n.since - ms;
		n.n++;
		if(d < 0)
			n.early++;
		if(d > Late)
			n.late++;
		if(d > n.worst)
			n.worst = d;
	}
}

check(what: string, ok: int, got: string)
{
	if(ok)
		sys->print("clocktest: %s: ok (%s)\n", what, got);
	else{
		sys->print("clocktest: FAIL %s: %s\n", what, got);
		fails++;
	}
}

# microseconds since 1970
gettime(fd: ref Sys->FD): big
{
	b := array[64] of byte;
	n := sys->pread(fd, b, len b, big 0);
	if(n <= 0)
		return big -1;
	return big string b[0:n];
}
