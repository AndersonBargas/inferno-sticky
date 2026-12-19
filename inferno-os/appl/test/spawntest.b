implement Spawntest;

# bring-up test: spawn a thread and let both run

include "sys.m";
	sys: Sys;
include "draw.m";

Spawntest: module
{
	init: fn(nil: ref Draw->Context, nil: list of string);
};

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	sys->print("before spawn\n");
	spawn thread();
	sys->print("after spawn\n");
	sys->sleep(100);
	sys->print("end\n");
}

thread()
{
	sys->print("in the thread\n");
}
