implement Charge;

#
# charge -- whether the Sticky charges its battery.
#
#	charge [status]		on or off, and the battery
#	charge [-t] on|off	turn the charger on or off
#
# Off is for a Sticky that lives on USB: the battery stops at the charge
# it has instead of sitting at 100 %.  The board runs from USB either
# way.  The change is immediate (/dev/charge, EN_BAT_CHGn on GPIO39) and
# saved in /data/charge, which the kernel applies at boot (board.c,
# boardload); -t changes it only until the next restart.  The boot
# default, with no /data/charge, is on.
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";
include "sysset.m";
	ss: Sysset;

Charge: module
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
	arg->setusage("charge [status | [-t] on|off]");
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
	"on" or "off" =>
		if(ss->charge() < 0)
			fail("no charger here (/dev/charge)");
		if((e := ss->setcharge(cmd == "on", !temp)) != nil)
			fail(e);
		status();
	* =>
		arg->usage();
	}
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "charge: %s\n", s);
	raise "fail:error";
}

onoff(on: int): string
{
	if(on)
		return "on";
	return "off";
}

# on	78% charging
# off	64% idle	boot: on
status()
{
	on := ss->charge();
	if(on < 0)
		fail("no charger here (/dev/charge)");
	s := onoff(on);
	b := ss->battery();
	if(b != nil)
		s += "\t"+b;
	boot := ss->chargesaved();
	if(boot != on)
		s += "\tboot: "+onoff(boot);
	sys->print("%s\n", s);
}
