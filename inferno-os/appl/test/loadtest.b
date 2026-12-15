implement Loadtest;

# bring-up test: load a module at run time (wm/about) and call its init
# from a spawned thread

include "sys.m";
	sys: Sys;
include "draw.m";

Loadtest: module
{
	init: fn(ctxt: ref Draw->Context, argv: list of string);
};

Cmd: module
{
	init: fn(ctxt: ref Draw->Context, argv: list of string);
};

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	about := load Cmd "/dis/wm/about.dis";
	if(about == nil){
		sys->print("about nil: %r\n");
		return;
	}
	sys->print("about: %s\n", "/dis/wm/about.dis");
	sync := chan of int;
	spawn runner(about, ctxt, sync);
	sys->print("spawned\n");
	<-sync;
	sys->sleep(10);
	sys->print("fim\n");
}

runner(about: Cmd, ctxt: ref Draw->Context, sync: chan of int)
{
	sys->print("runner: chamando about\n");
	{
		about->init(ctxt, "about" :: nil);
	} exception {
	* =>
		;
	}
	sys->print("runner: retornou\n");
	sync <-= 1;
}
