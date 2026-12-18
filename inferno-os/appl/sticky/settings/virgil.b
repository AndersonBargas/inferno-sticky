implement Virgil;

#
# wm/virgil -- the Sticky's control panel.
#
# Virgil is Dante's guide through the Inferno; here he guides you
# through the device's settings.  One window, one row per setting, big
# touch targets, and nothing but files underneath (module/sysset.m and
# module/theme.m):
#
#   Theme    Paradiso, Purgatorio, Inferno  -> /data/theme, at the restart
#   Power    Saver, Balanced, Performance   -> /dev/power and /data/power
#   Scale    1x, 2x                         -> /data/scale, at the restart
#   Sound    Off, On (the tick)             -> /dev/buttonsctl, /data/sound
#   Charge   Off, On (the charger)          -> /dev/charge, /data/charge
#
# The theme and the scale are taken when the screen is set up, so they
# wait for "Restart now"; the rest applies at once and is kept.  The
# tray on the toolbar opens Virgil; a second start only brings the open
# window to the front (/chan/virgil).
#
# The panel redraws only after a tap, and once a minute when the battery
# or another setting changed under it: every redraw is an e-ink update.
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

include "theme.m";
	theme: Theme;

Virgil: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

t: ref Tk->Toplevel;
profiles := array[] of {"saver", "balanced", "performance"};
plabels := array[] of {"Saver", "Balanced", "Performance"};
themes: array of string;
paperbg := "white";	# the theme's widget background (unselected buttons)
pendscale := 0;		# scale picked but not applied yet
pendtheme := "";	# theme picked but not applied yet
laststate := "";	# what refresh() last drew, without the uptime
msg := "";		# the last error

HEAD: con "/fonts/lucidasans/boldlatin1.8.font";
FONT: con "/fonts/lucidasans/latin1.8.font";

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "virgil: no window context\n");
		raise "fail:bad context";
	}
	# one Virgil: a second start brings the first to the front
	if((fd := sys->open("/chan/virgil", Sys->OWRITE)) != nil){
		sys->fprint(fd, "raise");
		return;
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	ss = load Sysset Sysset->PATH;
	theme = load Theme Theme->PATH;
	if(tk == nil || tkclient == nil || ss == nil || theme == nil){
		sys->fprint(sys->fildes(2), "virgil: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	ss->init();
	theme->init();
	tkclient->init();
	sys->pctl(Sys->NEWPGRP, nil);
	vctl := sys->file2chan("/chan", "virgil");

	nl := theme->names();
	themes = array[len nl] of string;
	for(i := 0; nl != nil; nl = tl nl)
		themes[i++] = hd nl;

	titlectl: chan of string;
	(t, titlectl) = tkclient->toplevel(ctxt, "", "Virgil", Tkclient->Appl);
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	build();

	# fill the screen above the wm bar (32) and below the title (26),
	# whatever the scale
	r := t.screenr;
	w := r.max.x - r.min.x - 4;
	h := r.max.y - r.min.y - 32 - 32;
	if(w < 200)
		w = 200;
	if(h < 160)
		h = 160;
	tkcmd(". configure -width "+string w+" -height "+string h);
	tkcmd(". configure -x "+string (r.min.x+2)+" -y "+string r.min.y);

	refresh();
	tkclient->onscreen(t, nil);
	tkclient->startinput(t, "kbd"::"ptr"::nil);

	tick := chan of int;
	spawn ticker(tick, 60*1000);

	dummy := chan of (int, array of byte, int, Sys->Rwrite);
	vw := dummy;
	if(vctl != nil)
		vw = vctl.write;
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
	(nil, data, nil, wc) := <-vw =>
		if(wc == nil)
			break;
		wc <-= (len data, nil);
		# "raise": out of the task bar if it was there, then on top
		tkclient->wmctl(t, "untask");
		tkclient->wmctl(t, "raise");
		tkclient->wmctl(t, "kbdfocus 1");
	<-tick =>
		if(statekey() != laststate)
			refresh();
	c := <-cmd =>
		docmd(c);
	}
}

# One row: a heading on the left, buttons sharing the rest.
rowcmds(name, title: string, items: array of (string, string)): list of string
{
	f := ".f."+name;
	# built backwards, reversed at the end
	l := "pack "+f+".h -side left -padx 2" ::
		"label "+f+".h -text {"+title+"} -font "+HEAD+" -anchor w -width 58" ::
		"frame "+f :: nil;
	for(i := 0; i < len items; i++){
		(id, label) := items[i];
		b := f+"."+id;
		l = "pack "+b+" -side left -expand 1 -fill x -padx 1" ::
			"button "+b+" -text {"+label+"} -font "+FONT+" -height 20 -borderwidth 1 -command {send cmd "+name+" "+id+"}" :: l;
	}
	l = "pack "+f+" -fill x -pady 1" :: l;
	return rev(l);
}

build()
{
	tkcmd("frame .f");
	paperbg = tkcmd(".f cget -bg");
	if(paperbg == nil || paperbg[0] == '!')
		paperbg = "white";
	ti := array[len themes] of (string, string);
	for(i := 0; i < len themes; i++)
		ti[i] = (themes[i], theme->get(themes[i]).label);
	pi := array[len profiles] of (string, string);
	for(i = 0; i < len profiles; i++)
		pi[i] = (profiles[i], plabels[i]);
	rows := array[] of {
		rowcmds("theme", "Theme", ti),
		rowcmds("power", "Power", pi),
		rowcmds("scale", "Scale", array[] of {("1", "1x  small"), ("2", "2x  large")}),
		rowcmds("sound", "Sound", array[] of {("off", "Off"), ("on", "On")}),
		rowcmds("charge", "Charge", array[] of {("off", "Off"), ("on", "On")}),
	};
	for(i = 0; i < len rows; i++)
		for(l := rows[i]; l != nil; l = tl l)
			tkcmd(hd l);
	tkcmd("label .f.info -text {} -font "+FONT+" -anchor w");
	tkcmd("frame .f.r");
	tkcmd("label .f.r.l -text {} -font "+FONT+" -anchor w");
	tkcmd("button .f.r.go -text {Restart now} -font "+HEAD+" -height 20 -borderwidth 1 -command {send cmd restart}");
	tkcmd("pack .f.r.l -side left -expand 1 -fill x");
	tkcmd("pack .f.info -fill x -padx 4");
	tkcmd("pack .f.r -fill x -padx 4");
	tkcmd("pack .f -fill both -expand 1");
	tkcmd("pack propagate . 0");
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
	what := hd l;
	arg := "";
	if(tl l != nil)
		arg = hd tl l;
	msg = "";
	e: string;
	case what {
	"theme" =>
		if(arg == cursavedtheme())
			pendtheme = "";
		else
			pendtheme = arg;
	"power" =>
		e = ss->setpower(arg, 1);
	"scale" =>
		if(!ss->canscale())
			return;
		n := int arg;
		if(n == ss->scale())
			pendscale = 0;
		else
			pendscale = n;
	"sound" =>
		e = ss->setsound(arg == "on", 1);
		if(e == nil && arg == "on")
			ss->beep(2000, 15);
	"charge" =>
		e = ss->setcharge(arg == "on", 1);
	"restart" =>
		if(pendscale == 0 && pendtheme == "")
			return;
		tkcmd(".f.r.l configure -text {Restarting...}; update");
		if(pendtheme != ""){
			e = theme->save(pendtheme);
			if(e == nil)
				pendtheme = "";
		}
		if(e == nil && pendscale != 0){
			e = ss->setscale(pendscale);	# returns only on error
			pendscale = 0;
		}
		if(e == nil)
			e = reboot();
	}
	if(e != nil)
		msg = e;
	refresh();
}

reboot(): string
{
	fd := sys->open("/dev/epdctl", Sys->OWRITE);
	if(fd == nil || sys->fprint(fd, "reboot") < 0)
		return sys->sprint("cannot restart: %r");
	return nil;
}

cursavedtheme(): string
{
	return theme->current().name;
}

# draw the chosen button of a row in reverse video
mark(w: string, on: int)
{
	if(on)
		tkcmd(w+" configure -bg black -fg white -activebackground black -activeforeground white");
	else
		tkcmd(w+" configure -bg "+paperbg+" -fg black -activebackground "+paperbg+" -activeforeground black");
}

# the state shown, minus the uptime: the minute tick only redraws the
# e-ink when this changes
statekey(): string
{
	p := ss->power();
	k := "";
	if(p != nil)
		k = p.profile+" "+string p.cpu;
	return k+" "+string ss->scale()+" "+string pendscale+" "+pendtheme+" "+
		string ss->sound()+" "+string ss->charge()+" "+ss->battery();
}

refresh()
{
	laststate = statekey();

	shown := pendtheme;
	if(shown == "")
		shown = cursavedtheme();
	for(i := 0; i < len themes; i++)
		mark(".f.theme."+themes[i], themes[i] == shown);

	p := ss->power();
	cur := "";
	if(p != nil)
		cur = p.profile;
	for(i = 0; i < len profiles; i++){
		mark(".f.power."+profiles[i], profiles[i] == cur);
		if(p == nil)
			tkcmd(".f.power."+profiles[i]+" configure -state disabled");
	}

	sc := ss->scale();
	if(pendscale != 0)
		sc = pendscale;
	mark(".f.scale.1", sc == 1);
	mark(".f.scale.2", sc == 2);
	if(!ss->canscale())
		tkcmd(".f.scale.1 configure -state disabled");

	onoff("sound", ss->sound());
	onoff("charge", ss->charge());

	# one line of facts: the theme or profile picked, the battery, the uptime
	info := "";
	if(pendtheme != "")
		info = theme->get(pendtheme).desc;
	else if(p != nil)
		info = ss->profiledesc(cur);
	b := ss->battery();
	if(b != nil)
		info += "  ·  battery "+b;
	if(p != nil)
		info += "  ·  up "+ss->uptime(p.uptime);
	tkcmd(".f.info configure -text '"+info);

	what := "";
	if(pendtheme != "")
		what = theme->get(pendtheme).label+" theme";
	if(pendscale != 0){
		if(what != "")
			what += " and ";
		what += sys->sprint("%dx scale", pendscale);
	}
	if(msg != ""){
		tkcmd(".f.r.l configure -text '"+msg);
		tkcmd("pack forget .f.r.go");
	}else if(what != ""){
		tkcmd(".f.r.l configure -text '"+what+" after a restart");
		tkcmd("pack .f.r.go -in .f.r -side right");
	}else{
		tkcmd(".f.r.l configure -text {Theme and scale apply after a restart}");
		tkcmd("pack forget .f.r.go");
	}
	tkcmd("update");
}

onoff(row: string, v: int)
{
	mark(".f."+row+".on", v == 1);
	mark(".f."+row+".off", v == 0);
	if(v < 0){
		tkcmd(".f."+row+".on configure -state disabled");
		tkcmd(".f."+row+".off configure -state disabled");
	}
}

rev(l: list of string): list of string
{
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

tkcmd(s: string): string
{
	r := tk->cmd(t, s);
	if(r != nil && r[0] == '!')
		sys->print("virgil: tk error %s on %s\n", r, s);
	return r;
}
