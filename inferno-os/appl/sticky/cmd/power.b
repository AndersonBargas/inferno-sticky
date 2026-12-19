implement Power;

#
# power -- the Sticky's energy profile from the shell.
#
#	power [status]		the profile now, its CPU, and the boot's
#	power list		the three profiles, * on the current one
#	power [-t] profile	switch to saver, balanced or performance
#
# The profile changes at once (/dev/power) and is saved as power= in
# /data/config, so the next boot applies it too; -t changes it only
# until the next restart.  A boot after a watchdog or a brownout
# (resetok=0 in /dev/power) ignores it and stays on balanced.  The files are those of
# docs/power-profiles.md, through module/sysset.m.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "sysset.m";
	ss: Sysset;

Power: module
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
	arg->setusage("power [status | list | [-t] saver|balanced|performance]");
	temp := 0;
	while((c := arg->opt()) != 0)
		case c {
		't' =>	temp = 1;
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
	"list" =>
		profiles();
	* =>
		if(cmd == "eco" || cmd == "bal" || cmd == "perf")
			cmd = canon(cmd);
		if(ss->profiledesc(cmd) == "")
			arg->usage();
		if((e := ss->setpower(cmd, !temp)) != nil)
			fail(e);
		status();
	}
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "power: %s\n", s);
	raise "fail:error";
}

canon(s: string): string
{
	case s {
	"eco" =>	return "saver";
	"bal" =>	return "balanced";
	}
	return "performance";
}

now(): ref Sysset->Power
{
	p := ss->power();
	if(p == nil)
		fail(sys->sprint("/dev/power: %r"));
	return p;
}

# balanced	160 MHz			(saved, or nothing saved and balanced)
# saver	80 MHz	boot: balanced	(the next boot is something else)
status()
{
	p := now();
	boot := ss->powersaved();
	if(boot == nil)
		boot = "balanced";
	s := sys->sprint("%s\t%d MHz", p.profile, p.cpu);
	if(boot != p.profile)
		s += "\tboot: "+boot;
	sys->print("%s\n", s);
}

profiles()
{
	cur := now().profile;
	(nil, l) := sys->tokenize(Sysset->Profiles, " ");
	for(; l != nil; l = tl l){
		m := " ";
		if(hd l == cur)
			m = "*";
		sys->print("%s %-12s %s\n", m, hd l, ss->profiledesc(hd l));
	}
}
