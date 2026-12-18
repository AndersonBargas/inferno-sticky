implement Sound;

#
# sound -- the Sticky's buzzer.
#
#	sound [status]		on or off: the tick when a button is released
#	sound [-t] on|off	turn the tick on or off
#	sound beep [hz [ms]]	one beep, 2000 Hz for 100 ms by default
#
# The tick is off by default.  The change is immediate
# (/dev/buttonsctl) and saved in /data/sound, which the kernel applies
# at boot (board.c, boardload); -t changes it only until the next
# restart.  beep writes /dev/buzzer, which plays on the LEDC without
# holding the CPU.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "sysset.m";
	ss: Sysset;

Sound: module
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
	arg->setusage("sound [status | [-t] on|off | beep [hz [ms]]]");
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
		argv = tl argv;
	}
	case cmd {
	"status" =>
		status();
	"on" or "off" =>
		if(argv != nil)
			arg->usage();
		if(ss->sound() < 0)
			fail("no buttons here (/dev/buttonsinfo)");
		if((e := ss->setsound(cmd == "on", !temp)) != nil)
			fail(e);
		status();
	"beep" =>
		hz := 2000;
		ms := 100;
		if(argv != nil){
			hz = int hd argv;
			argv = tl argv;
		}
		if(argv != nil){
			ms = int hd argv;
			argv = tl argv;
		}
		if(argv != nil || hz < 20 || hz > 20000 || ms < 1 || ms > 5000)
			arg->usage();
		if((e := ss->beep(hz, ms)) != nil)
			fail(e);
	* =>
		arg->usage();
	}
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "sound: %s\n", s);
	raise "fail:error";
}

onoff(on: int): string
{
	if(on)
		return "on";
	return "off";
}

status()
{
	on := ss->sound();
	if(on < 0)
		fail("no buttons here (/dev/buttonsinfo)");
	s := onoff(on);
	boot := ss->soundsaved();
	if(boot != on)
		s += "\tboot: "+onoff(boot);
	sys->print("%s\n", s);
}
