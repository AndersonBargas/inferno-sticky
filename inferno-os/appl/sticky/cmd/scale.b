implement Scale;

#
# scale -- the size of everything on the Sticky's screen.
#
#	scale [status]		the scale now, and the next boot's
#	scale [-n] 1|2		1 = 800x480, 2 = 400x240 (the default)
#
# The scale is fixed once the screen is attached, so a change is saved
# in /data/scale and the device restarts into it.  -n only saves it:
# the next boot applies it.  The files are those of
# docs/power-profiles.md, through module/sysset.m.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "sysset.m";
	ss: Sysset;

Scale: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	ss = load Sysset Sysset->PATH;
	if(ss == nil)
		fail(sys->sprint("cannot load %s: %r", Sysset->PATH));
	ss->init();
	arg := load Arg Arg->PATH;
	arg->init(argv);
	arg->setusage("scale [status | [-n] 1|2]");
	norestart := 0;
	while((c := arg->opt()) != 0)
		case c {
		'n' =>	norestart = 1;
		* =>	arg->usage();
		}
	argv = arg->argv();
	cmd := "status";
	if(argv != nil){
		cmd = hd argv;
		if(tl argv != nil)
			arg->usage();
	}
	case cmd {
	"status" =>
		status();
	"1" or "2" =>
		set(int cmd, norestart);
	* =>
		arg->usage();
	}
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "scale: %s\n", s);
	raise "fail:error";
}

boot(): int
{
	n := ss->scalesaved();
	if(n < 0)
		n = 2;
	return n;
}

# 2		(the next boot keeps it)
# 2	boot: 1
status()
{
	cur := ss->scale();
	s := string cur;
	if(!ss->canscale())
		s += "\tfixed";
	else if(boot() != cur)
		s += "\tboot: "+string boot();
	sys->print("%s\n", s);
}

set(n, norestart: int)
{
	if(!ss->canscale())
		fail("this system cannot change the scale (no /dev/epdctl)");
	if(n == ss->scale() && n == boot()){
		status();
		return;
	}
	if(norestart){
		fd := sys->create("/data/scale", Sys->OWRITE, 8r664);
		if(fd == nil)
			fail(sys->sprint("/data/scale: %r"));
		# one byte: /data does not truncate, but the vt and the kernel
		# read only the first character
		if(sys->fprint(fd, "%d", n) != 1)
			fail(sys->sprint("/data/scale: %r"));
		status();
		return;
	}
	sys->print("restarting at scale %d\n", n);
	sys->sleep(2500);	# let the panel show it
	fail(ss->setscale(n));
}
