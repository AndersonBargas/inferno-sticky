implement Settings;

#
# settings -- the Sticky's settings from the shell (vt or wm/sh).
#
#	settings			menu: pick a number, Enter
#	settings status			one screen of state
#	settings power [saver|balanced|performance]
#	settings scale [1|2]		saves and restarts the device
#
# Everything here is a file read or write (see module/sysset.m); this
# program only spares the typing.  The graphical version is wm/settings.
#

include "sys.m";
	sys: Sys;

include "draw.m";

include "bufio.m";
	bufio: Bufio;
	Iobuf: import bufio;

include "sysset.m";
	ss: Sysset;

Settings: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

stdin: ref Iobuf;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	ss = load Sysset Sysset->PATH;
	if(ss == nil)
		fail(sys->sprint("cannot load %s: %r", Sysset->PATH));
	ss->init();
	if(argv != nil)
		argv = tl argv;
	if(argv == nil){
		bufio = load Bufio Bufio->PATH;
		if(bufio == nil)
			fail(sys->sprint("cannot load %s: %r", Bufio->PATH));
		stdin = bufio->fopen(sys->fildes(0), Bufio->OREAD);
		menu();
		return;
	}
	case hd argv {
	"status" =>
		status();
	"power" =>
		if(tl argv == nil)
			powerline();
		else
			setpower(hd tl argv);
	"scale" =>
		if(tl argv == nil)
			scaleline();
		else
			setscale(int hd tl argv);
	* =>
		usage();
	}
}

usage()
{
	sys->fprint(sys->fildes(2), "usage: settings [status | power [saver|balanced|performance] | scale [1|2]]\n");
	raise "fail:usage";
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "settings: %s\n", s);
	raise "fail:error";
}

powerline()
{
	p := ss->power();
	if(p == nil){
		sys->print("Power profile: unknown (%r)\n");
		return;
	}
	sys->print("Power profile: %s (%d MHz)\n", p.profile, p.cpu);
}

scaleline()
{
	n := ss->scale();
	if(n < 0)
		sys->print("Screen scale:  unknown\n");
	else
		sys->print("Screen scale:  %dx\n", n);
}

status()
{
	powerline();
	scaleline();
	b := ss->battery();
	if(b == nil)
		b = "not available";
	sys->print("Battery:       %s\n", b);
	p := ss->power();
	if(p != nil)
		sys->print("Uptime:        %s\n", ss->uptime(p.uptime));
}

setpower(name: string)
{
	case name {
	"saver" or "balanced" or "performance" =>
		;
	* =>
		fail("power profile must be saver, balanced or performance");
	}
	e := ss->setpower(name, 1);
	if(e != nil)
		fail(e);
	powerline();
	sys->print("Saved: it stays after a restart.\n");
}

setscale(n: int)
{
	if(n == ss->scale()){
		sys->print("Screen scale is already %dx.\n", n);
		return;
	}
	sys->print("Switching to %dx: restarting (about 3 s)...\n", n);
	e := ss->setscale(n);
	if(e != nil)
		fail(e);
}

ask(prompt: string): string
{
	sys->print("%s", prompt);
	s := stdin.gets('\n');
	if(s == nil)
		return nil;
	while(len s > 0 && (s[len s-1] == '\n' || s[len s-1] == '\r' || s[len s-1] == ' '))
		s = s[0:len s-1];
	while(len s > 0 && s[0] == ' ')
		s = s[1:];
	return s;
}

menu()
{
	for(;;){
		sys->print("\nSettings\n");
		p := ss->power();
		if(p != nil)
			sys->print(" 1  Power profile  %s (%d MHz)\n", p.profile, p.cpu);
		else
			sys->print(" 1  Power profile  unknown\n");
		n := ss->scale();
		if(n > 0)
			sys->print(" 2  Screen scale   %dx\n", n);
		else
			sys->print(" 2  Screen scale   unknown\n");
		b := ss->battery();
		if(b != nil)
			sys->print("    Battery        %s\n", b);
		if(p != nil)
			sys->print("    Uptime         %s\n", ss->uptime(p.uptime));
		sys->print(" q  Quit\n");
		case ask("> ") {
		"1" =>
			powermenu();
		"2" =>
			scalemenu();
		"q" or "Q" or "" =>
			return;
		* =>
			sys->print("Pick 1, 2 or q.\n");
		}
	}
}

powermenu()
{
	names := array[] of {"saver", "balanced", "performance"};
	sys->print("\n");
	for(i := 0; i < len names; i++)
		sys->print(" %d  %-12s %s\n", i+1, names[i], ss->profiledesc(names[i]));
	s := ask("Profile (Enter to keep): ");
	if(s == nil || s == "")
		return;
	i = int s - 1;
	if(i < 0 || i >= len names){
		sys->print("No such profile.\n");
		return;
	}
	e := ss->setpower(names[i], 1);
	if(e != nil)
		sys->print("Error: %s\n", e);
	else
		sys->print("Now %s. Saved: it stays after a restart.\n", names[i]);
}

scalemenu()
{
	if(!ss->canscale()){
		sys->print("This system cannot change the scale yet (no /dev/epdctl).\n");
		return;
	}
	sys->print("\n 1  1x  more on screen, small text (800x480)\n");
	sys->print(" 2  2x  large text (400x240)\n");
	s := ask("Scale (Enter to keep): ");
	if(s == nil || s == "")
		return;
	n := int s;
	if(n != 1 && n != 2){
		sys->print("Scale must be 1 or 2.\n");
		return;
	}
	if(n == ss->scale()){
		sys->print("Already %dx.\n", n);
		return;
	}
	s = ask(sys->sprint("The device restarts to switch to %dx. Go on? [y/N] ", n));
	if(s != "y" && s != "Y")
		return;
	sys->print("Restarting (about 3 s)...\n");
	e := ss->setscale(n);
	if(e != nil)
		sys->print("Error: %s\n", e);
}
