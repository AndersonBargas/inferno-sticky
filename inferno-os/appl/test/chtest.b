implement Chtest;

# bring-up test: spawn with three arguments and a reply on a channel

include "sys.m";
	sys: Sys;
include "draw.m";

Chtest: module
{
	init: fn(nil: ref Draw->Context, nil: list of string);
};

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	c := chan of int;
	sys->print("spawn 3 args\n");
	spawn worker3(c, "ab", 3);
	sys->print("spawned\n");
	nl := <-c;
	sys->print("worker3 ok nl=%d\n", nl);
	sys->sleep(10);
	sys->print("end\n");
}

worker3(c: chan of int, s: string, n: int)
{
	c <-= len s + n;
}
