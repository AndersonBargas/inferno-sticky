implement Jitload;

#
# jitload file.dis ...: load each module without running it, so that the
# JIT compiles it (with /dev/jit at 2, each one prints its code size).
# Used to measure the code the JIT generates for a set of programs.
#

include "sys.m";
	sys: Sys;
include "draw.m";

Jitload: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

Empty: module
{
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(argv != nil)
		argv = tl argv;
	held: list of Empty;
	for(; argv != nil; argv = tl argv){
		m := load Empty hd argv;
		if(m == nil)
			sys->print("jitload: %s: %r\n", hd argv);
		else
			held = m :: held;
	}
	sys->print("jitload: done\n");
}
