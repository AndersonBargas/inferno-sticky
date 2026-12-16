implement WmSettings;

#
# wm/settings -- the Sticky's settings panel.
#
# One window, big touch targets, and nothing but files underneath (see
# module/sysset.m): the power profile goes to /dev/power and is kept in
# /data/power; the screen scale is kept in /data/scale and applied by a
# restart through /dev/epdctl.  The text version for the vt is
# /dis/settings.dis.
#
# The e-ink panel is slow to refresh, so the window only redraws when
# something changed: after a tap, and once a minute for the battery.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;

include "tk.m";
	tk: Tk;

include "tkclient.m";
	tkclient: Tkclient;

include "sysset.m";
	ss: Sysset;

WmSettings: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

t: ref Tk->Toplevel;
profiles := array[] of {"saver", "balanced", "performance"};
labels := array[] of {"Saver", "Balanced", "Performance"};
pendscale := 0;		# scale picked but not applied yet
laststate := "";	# what refresh() last drew, without the uptime

BIG: con "/fonts/lucidasans/boldlatin1.10.font";
SMALL: con "/fonts/lucidasans/latin1.8.font";

tkcmds := array[] of {
	"frame .f -bg white",
	"label .f.ph -text {Power} -font "+BIG+" -bg white -anchor w",
	"frame .f.p -bg white",
	"button .f.p.saver -text Saver -command {send cmd power saver}",
	"button .f.p.balanced -text Balanced -command {send cmd power balanced}",
	"button .f.p.performance -text Performance -command {send cmd power performance}",
	"pack .f.p.saver .f.p.balanced .f.p.performance -side left -expand 1 -fill x -padx 2",
	"label .f.pd -text {} -font "+SMALL+" -bg white -anchor w",

	"label .f.sh -text {Screen scale} -font "+BIG+" -bg white -anchor w",
	"frame .f.s -bg white",
	"button .f.s.1 -text {1x  small} -command {send cmd scale 1}",
	"button .f.s.2 -text {2x  large} -command {send cmd scale 2}",
	"pack .f.s.1 .f.s.2 -side left -expand 1 -fill x -padx 2",
	"frame .f.r -bg white",
	"label .f.r.l -text {} -font "+SMALL+" -bg white -anchor w",
	"button .f.r.go -text {Restart now} -command {send cmd restart}",
	"pack .f.r.l -side left -expand 1 -fill x",

	"label .f.st -text {} -font "+SMALL+" -bg white -anchor w",
	"label .f.err -text {} -font "+SMALL+" -bg white -fg black -anchor w",

	"pack .f.ph -fill x -padx 4",
	"pack .f.p -fill x -padx 2",
	"pack .f.pd -fill x -padx 4 -pady 2",
	"pack .f.sh -fill x -padx 4",
	"pack .f.s -fill x -padx 2",
	"pack .f.r -fill x -padx 4",
	"pack .f.st -fill x -padx 4 -pady 2",
	"pack .f.err -fill x -padx 4",
	"pack .f -fill both -expand 1",
	"pack propagate . 0",
};

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "settings: no window context\n");
		raise "fail:bad context";
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	ss = load Sysset Sysset->PATH;
	if(tk == nil || tkclient == nil || ss == nil){
		sys->fprint(sys->fildes(2), "settings: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	ss->init();
	tkclient->init();
	sys->pctl(Sys->NEWPGRP, nil);

	titlectl: chan of string;
	(t, titlectl) = tkclient->toplevel(ctxt, "", "Settings", Tkclient->Appl);
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	for(i := 0; i < len tkcmds; i++)
		tkcmd(tkcmds[i]);
	for(i = 0; i < len profiles; i++)
		tkcmd(".f.p."+profiles[i]+" configure -font "+SMALL+" -height 28 -borderwidth 1");
	tkcmd(".f.s.1 configure -font "+SMALL+" -height 28 -borderwidth 1");
	tkcmd(".f.s.2 configure -font "+SMALL+" -height 28 -borderwidth 1");
	tkcmd(".f.r.go configure -font "+SMALL+" -height 24 -borderwidth 1 -bg black -fg white");

	# fill the screen above the wm bar, whatever the scale
	r := t.screenr;
	w := r.max.x - r.min.x - 4;
	h := r.max.y - r.min.y - 44;
	if(w < 200)
		w = 200;
	if(h < 160)
		h = 160;
	tkcmd(". configure -width "+string w+" -height "+string h);
	tkcmd(". configure -x "+string (r.min.x+2)+" -y "+string (r.min.y+2));

	refresh();
	tkclient->onscreen(t, nil);
	tkclient->startinput(t, "kbd"::"ptr"::nil);

	tick := chan of int;
	spawn ticker(tick, 60*1000);

	for(;;) alt {
	s := <-t.ctxt.kbd =>
		tk->keyboard(t, s);
	s := <-t.ctxt.ptr =>
		tk->pointer(t, *s);
	s := <-t.ctxt.ctl or
	s = <-t.wreq =>
		tkclient->wmctl(t, s);
	s := <-titlectl =>
		if(s == "exit"){
			sys->fprint(sys->open("/prog/"+string sys->pctl(0, nil)+"/ctl", Sys->OWRITE), "killgrp");
			exit;
		}
		tkclient->wmctl(t, s);
	<-tick =>
		if(statekey() != laststate)
			refresh();
	c := <-cmd =>
		docmd(c);
	}
}

ticker(c: chan of int, ms: int)
{
	for(;;){
		sys->sleep(ms);
		c <-= 1;
	}
}

docmd(c: string)
{
	(nil, l) := sys->tokenize(c, " ");
	if(l == nil)
		return;
	err := "";
	case hd l {
	"power" =>
		e := ss->setpower(hd tl l, 1);
		if(e != nil)
			err = e;
	"scale" =>
		if(!ss->canscale())
			return;
		n := int hd tl l;
		cur := ss->scale();
		if(n == cur)
			pendscale = 0;
		else
			pendscale = n;
	"restart" =>
		if(pendscale == 0)
			return;
		tkcmd(".f.r.l configure -text {Restarting...}");
		tkcmd("update");
		e := ss->setscale(pendscale);
		pendscale = 0;
		if(e != nil)
			err = e;
	}
	refresh();
	tkcmd(".f.err configure -text '"+err);
	tkcmd("update");
}

profmhz(name: string): int
{
	case name {
	"saver" =>	return 80;
	"balanced" =>	return 160;
	"performance" =>	return 240;
	}
	return 0;
}

# draw selected buttons in reverse video
mark(w: string, on: int)
{
	if(on)
		tkcmd(w+" configure -bg black -fg white -relief sunken -activebackground black -activeforeground white");
	else
		tkcmd(w+" configure -bg white -fg black -relief raised -activebackground white -activeforeground black");
}

# the state shown, minus the uptime: the minute tick only redraws the
# e-ink when this changes (battery, profile or scale set elsewhere)
statekey(): string
{
	p := ss->power();
	k := "";
	if(p != nil)
		k = p.profile+" "+string p.cpu;
	return k+" "+string ss->scale()+" "+string pendscale+" "+ss->battery();
}

refresh()
{
	laststate = statekey();
	p := ss->power();
	cur := "";
	if(p != nil)
		cur = p.profile;
	for(i := 0; i < len profiles; i++)
		mark(".f.p."+profiles[i], profiles[i] == cur);
	if(p == nil)
		tkcmd(".f.pd configure -text {Power profiles are not available (no /dev/power)}");
	else{
		d := ss->profiledesc(cur);
		if(profmhz(cur) != p.cpu)
			d = sys->sprint("%s profile, CPU now at %d MHz", cur, p.cpu);
		tkcmd(".f.pd configure -text '"+d);
	}

	sc := ss->scale();
	mark(".f.s.1", sc == 1);
	mark(".f.s.2", sc == 2);
	if(!ss->canscale()){
		tkcmd(".f.s.1 configure -state disabled");
		tkcmd(".f.r.l configure -text {Fixed at 2x on this system}");
		tkcmd("pack forget .f.r.go");
	}else if(pendscale != 0){
		tkcmd(".f.r.l configure -text '"+sys->sprint("Switch to %dx: restarts in about 3 s", pendscale));
		tkcmd("pack .f.r.go -in .f.r -side right");
	}else{
		tkcmd(".f.r.l configure -text {Changing the scale restarts the device}");
		tkcmd("pack forget .f.r.go");
	}

	st := "";
	b := ss->battery();
	if(b != nil)
		st = "Battery "+b;
	if(p != nil){
		if(st != "")
			st += "   ";
		st += "Up "+ss->uptime(p.uptime);
	}
	tkcmd(".f.st configure -text '"+st);
	tkcmd("update");
}

tkcmd(s: string): string
{
	r := tk->cmd(t, s);
	if(r != nil && r[0] == '!')
		sys->print("settings: tk error %s on %s\n", r, s);
	return r;
}
