implement Svctest;

#
# A service that ends in the way it is told, for scripts/svctest-qemu.py
# (module/services.m, "restart" in service.json).
#
#	svctest name fail	leaves a process behind and fails after 1 s
#	svctest name once	fails the first time, then runs
#	svctest name child	a process of it dies of an exception, and it asked
#				to be told (prog(3), exceptions notifyleader)
#	svctest name end	its init returns
#	svctest name run	runs until it is stopped
#

include "sys.m";
	sys: Sys;
include "draw.m";

Svctest: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(len argv != 3)
		raise "fail:usage";
	name := hd tl argv;
	how := hd tl tl argv;
	pid := sys->pctl(0, nil);
	sys->print("svctest: %s starts at %d\n", name, sys->millisec());
	case how {
	"fail" =>
		spawn helper();
		sys->sleep(1000);
		raise "fail:on purpose";
	"once" =>
		mark := "/tmp/svctest."+name;
		(ok, nil) := sys->stat(mark);
		if(ok < 0){
			sys->create(mark, Sys->OREAD, 8r644);
			raise "the first time";
		}
	"child" =>
		fd := sys->open("/prog/"+string pid+"/ctl", Sys->OWRITE);
		if(fd == nil || sys->fprint(fd, "exceptions notifyleader") < 0)
			raise sys->sprint("fail:ctl: %r");
		spawn broken();
	"end" =>
		return;
	}
	helper();
}

helper()
{
	<-chan of int;
}

broken()
{
	sys->sleep(500);
	a: array of int;
	a[0] = 1;
}
