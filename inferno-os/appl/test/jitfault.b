implement Jitfault;

#
# The JIT out of memory at each of its allocations in turn (a kernel
# built with FAULTTEST=1; scripts/faulttest-qemu.sh).
#
# `fail N' in /dev/jit makes the Nth allocation of the next compilation
# fail.  For N = 1, 2, ... jitvictim.dis is loaded, called and dropped:
# whether it ended up compiled or interpreted it must give the right
# answers, and once it is gone the code blocks must be the ones there
# were before.  The round where N is past the last allocation ends the
# first part; the second repeats failed and successful loads and checks
# that the main pool does not grow.
#
# With the fault kernel /dev/jit reads
#	cflag compiled refused failed injected codeblocks
#

include "sys.m";
	sys: Sys;
include "draw.m";

Jitfault: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

Jitvictim: module
{
	run:	fn(n: int): string;
	classify:	fn(n: int): string;
	word:	fn(s: string): int;
	sum:	fn(l: list of int): int;
	guard:	fn(a: array of int, i: int): string;
	chain:	fn(n: int): string;
};

VICTIM: con "/dis/jitvictim.dis";
WANT: con "digit 2 21 n2n1n0=3 bottom|smallother|30|12|caught array bounds error2|n1n0=1";

Cflag, Compiled, Refused, Failed, Injected, Blocks, Nstat: con iota;

fails := 0;

bad(s: string)
{
	sys->print("jitfault: FAIL %s\n", s);
	fails++;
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

stat(): array of int
{
	(n, l) := sys->tokenize(readfile("/dev/jit"), " \n");
	a := array[n] of int;
	for(i := 0; i < n; i++){
		a[i] = int hd l;
		l = tl l;
	}
	return a;
}

# cursize of the main pool
mainmem(): int
{
	(nil, lines) := sys->tokenize(readfile("/dev/memory"), "\n");
	for(; lines != nil; lines = tl lines){
		(n, f) := sys->tokenize(hd lines, " ");
		if(n == 8 && hd tl tl tl tl tl tl tl f == "main")
			return int hd f;
	}
	return -1;
}

arm(n: int)
{
	fd := sys->open("/dev/jit", Sys->OWRITE);
	if(fd == nil || sys->fprint(fd, "fail %d", n) < 0)
		bad(sys->sprint("fail %d: %r", n));
}

# load, call, drop; the module is unloaded when this returns
once(what: string): int
{
	v := load Jitvictim VICTIM;
	if(v == nil){
		bad(sys->sprint("%s: load: %r", what));
		return 0;
	}
	a := array[] of {1, 2, 3};
	got := v->run(7) + "|" + v->classify(1) + v->classify(40) + "|" +
		string v->word("gamma") + string v->word("zz") + "|" +
		string v->sum(3 :: 4 :: 5 :: nil) + "|" +
		v->guard(a, 5) + v->guard(a, 1) + "|" + v->chain(2);
	if(got != WANT){
		bad(sys->sprint("%s: got %s", what, got));
		return 0;
	}
	return 1;
}

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;

	s := stat();
	if(len s < Nstat){
		sys->print("jitfault: this kernel has no failpoints (make FAULTTEST=1)\n");
		return;
	}
	if(s[Cflag] == 0){
		sys->print("jitfault: the JIT is off (echo 1 > /dev/jit)\n");
		return;
	}

	# once without a failure: the compiler's own start-up allocations
	once("plain");
	s = stat();
	if(s[Injected] != 0 || s[Failed] != 0)
		bad("a failure before any was asked for");
	blocks := s[Blocks];

	interp := 0;
	last := 0;
	for(n := 1; n < 1000; n++){
		s0 := stat();
		arm(n);
		ok := once(sys->sprint("alloc %d", n));
		s1 := stat();
		fired := s1[Injected] - s0[Injected];
		compiled := s1[Compiled] - s0[Compiled];
		state := "interpreted";
		if(compiled)
			state = "compiled";
		else
			interp++;
		if(compiled + s1[Failed] - s0[Failed] != 1)
			bad(sys->sprint("alloc %d: %d compiled, %d failed", n,
				compiled, s1[Failed] - s0[Failed]));
		if(s1[Blocks] != blocks){
			bad(sys->sprint("alloc %d: %d code blocks, %d before", n, s1[Blocks], blocks));
			blocks = s1[Blocks];
		}
		if(!fired){
			if(!compiled)
				bad("not compiled with no failure");
			break;
		}
		if(ok)
			sys->print("jitfault: alloc %d failed: %s, right answers\n", n, state);
		last = n;
	}
	if(last == 0 || interp == 0)
		bad("no compilation failed");
	sys->print("jitfault: %d allocations, %d left the module interpreted\n", last, interp);

	# failed and successful loads, over and over
	mem := mainmem();
	for(i := 0; i < 200; i++){
		arm(i % (last+2));	# 0 and last+1: no failure
		once(sys->sprint("cycle %d", i));
	}
	s = stat();
	mem1 := mainmem();
	if(s[Blocks] != blocks)
		bad(sys->sprint("%d code blocks after 200 loads, %d before", s[Blocks], blocks));
	if(mem1 > mem)
		bad(sys->sprint("main pool grew from %d to %d bytes in 200 loads", mem, mem1));
	else
		sys->print("jitfault: 200 loads: main pool %d -> %d bytes, %d code blocks\n", mem, mem1, blocks);

	if(fails == 0)
		sys->print("jitfault: all ok\n");
	else
		sys->print("jitfault: %d FAILED\n", fails);
}
