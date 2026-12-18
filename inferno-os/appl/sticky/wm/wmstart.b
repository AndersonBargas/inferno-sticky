implement Wmstart;

#
# The Sticky's init: the window system is home.  The kernel loads this
# module first (INITMOD, os/esp32s3/main.c) with no arguments; it
#
#   1. applies the screen scale kept in /data/scale (/dev/epdctl takes it
#      only before the screen is attached, so it has to be the first
#      thing anyone does with the display);
#   2. applies the theme kept in /data/theme (module/theme.m): the Tk
#      colours go to /dev/theme before the first toplevel exists;
#   3. runs wm with the toolbar as its first client (wm.b only starts a
#      client when it gets an argv, which the kernel does not give).
#
# An argument picks another first client without rebuilding the image:
#
#   wmstart.dis /dis/wm/about-orig.dis
#
include "sys.m";
	sys: Sys;

include "draw.m";

include "wm.m";
	wm: Wm;

include "theme.m";
	theme: Theme;

Wmstart: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

defaultclient := "/dis/wm/toolbar.dis";
ScaleFile: con "/data/scale";
EpdCtl: con "/dev/epdctl";

init(ctxt: ref Draw->Context, argv: list of string)
{
	client := defaultclient;
	if(argv != nil && tl argv != nil)
		client = hd tl argv;

	sys = load Sys Sys->PATH;
	setscale();
	settheme();

	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmstart: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmstart: wm + %s\n", client);
	wm->init(ctxt, "wm" :: client :: nil);
}

setscale()
{
	fd := sys->open(ScaleFile, Sys->OREAD);
	if(fd == nil)
		return;
	buf := array[8] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return;
	v := string buf[0:n];
	while(v != nil && (v[len v-1] == '\n' || v[len v-1] == ' '))
		v = v[0:len v-1];
	if(v != "1" && v != "2")
		return;
	ctl := sys->open(EpdCtl, Sys->OWRITE);
	if(ctl != nil && sys->fprint(ctl, "scale %s", v) < 0)
		sys->print("wmstart: scale %s: %r\n", v);
}

settheme()
{
	theme = load Theme Theme->PATH;
	if(theme == nil){
		sys->print("wmstart: cannot load %s: %r\n", Theme->PATH);
		return;
	}
	theme->init();
	c := theme->current();
	if((e := theme->apply(c)) != nil)
		sys->print("wmstart: theme: %s\n", e);
	else
		sys->print("wmstart: theme %s\n", c.name);
}
