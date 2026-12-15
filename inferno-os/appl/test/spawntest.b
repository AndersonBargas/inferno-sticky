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
	sys->print("antes do spawn\n");
	spawn thread();
	sys->print("depois do spawn\n");
	sys->sleep(100);
	sys->print("fim\n");
}

thread()
{
	sys->print("na thread\n");
}
