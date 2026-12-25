implement Todo;

#
# wm/todo -- a to-do list for a finger on the Sticky's e-ink: tasks,
# shopping, anything that is a line of text with a box beside it.
#
# The list page shows one tall row per item, with a box on the left.
# A tap on a row ticks the item (done) or unticks it.  Items still to
# do come first, in the order they were added; ticked ones go to the
# end, so the first page is always what is left.
#
#   +  (header)     opens the Novo item page: an entry at the top and the
#                   on-screen keyboard docked under it; Enter or Adicionar
#                   adds the item and keeps the page open for the next one
#   Editar          a page with Remover os feitos, Desmarcar todos (to use
#                   the same list next week) and every item with an x to
#                   remove it
#   swipe up/down   turns the page, as do the arrows in the header
#
# The list lives in /data/todo, one item per line, "x " (done) or
# "- " (to do) before the name, written again after every change, so a
# restart or a flat battery loses nothing.  It is plain text: from a
# shell, "echo '- pagar a luz' >> /data/todo" adds an item too, and the
# list reads it the next time it opens.
#
# E-ink rules (docs/ux-design.md): a tap acts on release, nothing is
# drawn for a press, every change is one redraw in two tones, and the
# sound tick (when the sound is on) is the acknowledgement.
#
# Like Virgil (appl/sticky/settings/virgil.b), everything scales with the
# screen: at 1x (800x480) targets and fonts are twice the size.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Image, Point, Rect: import draw;

include "tk.m";
	tk: Tk;

include "tkclient.m";
	tkclient: Tkclient;
include "titlebar.m";
	titlebar: Titlebar;
include "pageui.m";
	pageui: Pageui;

include "sysset.m";
	ss: Sysset;

Todo: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Kbd: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

Item: adt {
	name:	string;
	done:	int;
};

# a row on the screen
Row: adt {
	title:	string;
	sub:	string;		# second line, or nil
	cmd:	string;		# sent on a tap; nil: shows only
	mark:	string;		# glyph on the left, or nil
	end:	string;		# glyph on the right, or nil
	inv:	int;		# reverse video (an action)
};

ListFile: con "/data/todo";
Bar: con 32;			# wm's toolbar

t: ref Tk->Toplevel;
drawctxt: ref Draw->Context;
items: array of ref Item;

page := "list";		# list, add, edit
first := 0;		# first row shown (paging)
msg := "";		# an error, shown once in the header
drawn := 0;
pressx, pressy: int;
pressing := 0;
total := 0;		# the items of the page drawn, how many show,
shown := 0;		# and how many a row holds
step := 1;
settlec: chan of int;	# the scroll bar came to rest: draw the rows
moves := 0;		# how many times it has moved
settling := 0;
boxed := 0;		# the message box is up
lasthead := "";		# what the page line and the scroll bar show

u := 1;
W, H: int;
paper := "white";
ink := "black";
TITLE, SMALL: string;

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	if(ctxt == nil){
		sys->fprint(sys->fildes(2), "todo: no window context\n");
		raise "fail:bad context";
	}
	# one list: a second start brings the first to the front
	if((fd := sys->open("/chan/todo", Sys->OWRITE)) != nil){
		sys->fprint(fd, "raise");
		return;
	}
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	ss = load Sysset Sysset->PATH;
	if(tk == nil || tkclient == nil){
		sys->fprint(sys->fildes(2), "todo: cannot load modules: %r\n");
		raise "fail:bad module";
	}
	if(ss != nil)
		ss->init();
	tkclient->init();
	titlebar = load Titlebar Titlebar->PATH;
	if(titlebar == nil){
		sys->fprint(sys->fildes(2), "todo: cannot load %s: %r\n", Titlebar->PATH);
		raise "fail:bad module";
	}
	titlebar->init();
	pageui = load Pageui Pageui->PATH;
	if(pageui == nil){
		sys->fprint(sys->fildes(2), "todo: cannot load %s: %r\n", Pageui->PATH);
		raise "fail:bad module";
	}
	drawctxt = ctxt;
	sys->pctl(Sys->NEWPGRP, nil);
	cctl := sys->file2chan("/chan", "todo");

	load_();

	wmctl: chan of string;
	(t, wmctl) = tkclient->toplevel(ctxt, "", "Tasks", Tkclient->Hide);
	cmd := chan of string;
	tk->namechan(t, cmd, "cmd");
	settlec = chan of int;

	r := t.screenr;
	if(r.dx() >= 600)
		u = 2;
	W = r.dx();
	H = r.dy() - Bar;
	if(u == 1){
		TITLE = "/fonts/lucidasans/boldlatin1.8.font";
		SMALL = "/fonts/lucidasans/latin1.7.font";
	}else{
		TITLE = "/fonts/lucidasans/boldlatin1.13.font";
		SMALL = "/fonts/lucidasans/latin1.10.font";
	}
	pageui->init(TITLE);
	# before the size: the bar is packed already and would set its own
	tkcmd("pack propagate . 0");
	tkcmd(". configure -width "+string (W-2)+" -height "+string (H-2)+
		" -x "+string r.min.x+" -y "+string r.min.y);
	tkcmd("label .probe");
	paper = colour(tkcmd(".probe cget -bg"), "white");
	ink = colour(tkcmd(".probe cget -fg"), "black");
	tkcmd("destroy .probe");
	glyphs(t.display);

	render();
	tkclient->onscreen(t, "exact");
	tkclient->startinput(t, "kbd"::"ptr"::nil);
	sys->print("todo: %dx%d u=%d, %d items\n", W, H, u, len items);

	dummy := chan of (int, array of byte, int, Sys->Rwrite);
	cw := dummy;
	if(cctl != nil)
		cw = cctl.write;
	for(;;) alt {
	s := <-t.ctxt.kbd =>
		tk->keyboard(t, s);
	s := <-t.ctxt.ptr =>
		tk->pointer(t, *s);
	s := <-t.ctxt.ctl or
	s = <-t.wreq or
	s = <-wmctl =>
		if(s == "exit")
			docmd("close");
		if(s == "task" || (len s > 5 && s[0:5] == "task "))
			pageui->hide(t, 1);
		tkclient->wmctl(t, s);
		if(s == "untask")
			pageui->hide(t, 0);
	(nil, data, nil, wc) := <-cw =>
		if(wc == nil)
			break;
		wc <-= (len data, nil);
		# a list edited from the shell shows when brought forward
		if(page == "list"){
			load_();
			render();
		}
		tkclient->wmctl(t, "untask");
		pageui->hide(t, 0);
		tkclient->wmctl(t, "raise");
		tkclient->wmctl(t, "kbdfocus 1");
	c := <-cmd =>
		docmd(c);
	<-settlec =>
		settling = 0;
		render();
	}
}

colour(s, def: string): string
{
	if(s == nil || s[0] == '!')
		return def;
	return s;
}

#
# The list and its file
#

load_()
{
	l: list of ref Item;
	fd := sys->open(ListFile, Sys->OREAD);
	if(fd != nil){
		s := "";
		buf := array[8192] of byte;
		while((n := sys->read(fd, buf, len buf)) > 0)
			s += string buf[0:n];
		(nil, lines) := sys->tokenize(s, "\n");
		for(; lines != nil; lines = tl lines){
			ln := trim(hd lines);
			if(ln == "")
				continue;
			done := 0;
			if(len ln >= 2 && ln[1] == ' ' && (ln[0] == 'x' || ln[0] == 'X' || ln[0] == '-')){
				done = ln[0] != '-';
				ln = trim(ln[2:]);
			}
			if(ln != "")
				l = ref Item(ln, done) :: l;
		}
	}
	items = array[len l] of ref Item;
	for(i := len l; l != nil; l = tl l)
		items[--i] = hd l;
}

save(): string
{
	s := "";
	for(i := 0; i < len items; i++){
		if(items[i].done)
			s += "x ";
		else
			s += "- ";
		s += items[i].name+"\n";
	}
	fd := sys->create(ListFile, Sys->OWRITE, 8r644);
	if(fd == nil)
		return sys->sprint("Not saved: %r");
	b := array of byte s;
	if(sys->write(fd, b, len b) != len b)
		return sys->sprint("Not saved: %r");
	return nil;
}

# the items in the order shown: to do first, then the ticked ones
order(): array of int
{
	a := array[len items] of int;
	k := 0;
	for(i := 0; i < len items; i++)
		if(!items[i].done)
			a[k++] = i;
	for(i = 0; i < len items; i++)
		if(items[i].done)
			a[k++] = i;
	return a;
}

left(): int
{
	n := 0;
	for(i := 0; i < len items; i++)
		if(!items[i].done)
			n++;
	return n;
}

add(name: string): string
{
	name = trim(name);
	while(name != nil && name[0] == ' ')
		name = name[1:];
	if(name == "")
		return nil;
	if(name[0] >= 'a' && name[0] <= 'z')
		name = sys->sprint("%c", name[0]-'a'+'A') + name[1:];
	else if(name[0] >= 16rE0 && name[0] <= 16rFE && name[0] != 16rF7)
		name = sys->sprint("%c", name[0]-16r20) + name[1:];
	n := array[len items + 1] of ref Item;
	n[0:] = items;
	n[len items] = ref Item(name, 0);
	items = n;
	return save();
}

remove(i: int)
{
	if(i < 0 || i >= len items)
		return;
	n := array[len items - 1] of ref Item;
	n[0:] = items[0:i];
	n[i:] = items[i+1:];
	items = n;
}

#
# Pages
#

pagerows(): (string, string, array of ref Row)
{
	case page {
	"edit" =>
		l: list of ref Row;
		got := len items - left();
		if(got > 0){
			gs := "Takes the done item off the list";
			if(got > 1)
				gs = sys->sprint("Takes the %d done items off the list", got);
			l = ref Row("Remove the done ones", gs,
				"clear", nil, nil, 0) :: l;
			l = ref Row("Untick all", "To use the same list again",
				"reset", nil, nil, 0) :: l;
		}
		o := order();
		for(k := 0; k < len o; k++){
			it := items[o[k]];
			sub: string;
			if(it.done)
				sub = "done";
			l = ref Row(it.name, sub, "del "+string o[k], nil, "gdel", 0) :: l;
		}
		if(len items == 0)
			l = ref Row("The list is empty", "Go back and tap + to add", nil, nil, nil, 0) :: l;
		return ("Edit", "list", rev(l));
	"add" =>
		return ("New item", "list", nil);
	}
	o := order();
	a := array[len o] of ref Row;
	for(k := 0; k < len o; k++){
		it := items[o[k]];
		m := "gbox";
		if(it.done)
			m = "gtick";
		a[k] = ref Row(it.name, nil, "tick "+string o[k], m, nil, 0);
	}
	if(len a == 0)
		a = array[] of {
			ref Row("Nothing on the list yet", "Tap + to add an item", "go add", nil, nil, 0)};
	title := "Nothing to do";
	if(len items != 0){
		n := left();
		if(n == 0)
			title = "All done!";
		else
			title = sys->sprint("%d of %d left", n, len items);
	}
	return (title, nil, a);
}

docmd(c: string)
{
	(what, arg) := split(c);
	case what {
	"press" =>
		# a held finger reports every move as another press
		if(pressing)
			return;
		(nil, f) := sys->tokenize(arg, " ");
		if(len f >= 2){
			pressx = int hd f;
			pressy = int hd tl f;
			pressing = 1;
		}
		return;
	"release" =>
		pressing = 0;
		(n, f) := sys->tokenize(arg, " ");
		if(n < 3)
			return;
		dx := int hd f - pressx;
		dy := int hd tl f - pressy;
		if(dy*dy > (12*u)*(12*u) && dy*dy > 2*dx*dx){
			# the rows follow the finger, drawn once, when it lifts
			n := (rowpx()/2 - dy) / rowpx();
			if(dy > 0)
				n = -((rowpx()/2 + dy) / rowpx());
			if(n == 0)
				n = 1 - 2*(dy > 0);
			c = "sbar scroll "+string n+" unit";
		}else
			c = joinw(tl tl f);
		if(c == "none")
			return;
		(what, arg) = split(c);
	}
	case what {
	"pgbox" =>
		# a tap on the message box: y, where its button begins, command
		(n, f) := sys->tokenize(arg, " ");
		if(n < 3 || int hd f < int hd tl f)
			return;
		c = joinw(tl tl f);
		(what, arg) = split(c);
	"sbar" =>
		n := pageui->scroll(arg, first, shown, total, step);
		if(n == first)
			return;
		first = n;
		pageui->setbar(t, ".sb", first, shown, total);
		tkcmd("update");
		moves++;
		if(!settling){
			settling = 1;
			spawn settler();
		}
		return;
	* =>
		if(msg != "" && what != "close"){
			# the box is up: a tap beside it only closes it
			what = "ok";
		}
	}
	if(what == "ok"){
		# without a redraw: what is typed under it stays
		msg = "";
		endbox();
		return;
	}
	msg = "";
	e: string;
	case what {
	"go" =>
		page = arg;
		first = 0;
		if(page == "add")
			keyboard(1);
	"back" =>
		keyboard(0);
		page = "list";
		first = 0;
	"up" =>
		first -= perpage();
		if(first < 0)
			first = 0;
	"down" =>
		first += perpage();
	"close" =>
		keyboard(0);
		sys->fprint(sys->open("/prog/"+string sys->pctl(0, nil)+"/ctl", Sys->OWRITE), "killgrp");
		exit;
	"tick" =>
		i := int arg;
		if(i < 0 || i >= len items)
			return;
		items[i].done = !items[i].done;
		e = save();
	"add" =>
		s := tkcmd(".p.r0.e get");
		if(s != nil && s[0] == '!')
			s = nil;
		if(trim(s) == ""){
			beep(300, 120);
			return;
		}
		e = add(s);
		if(e == nil)
			first = 0;
	"del" =>
		remove(int arg);
		e = save();
	"clear" =>
		l: list of ref Item;
		for(i := len items - 1; i >= 0; i--)
			if(!items[i].done)
				l = items[i] :: l;
		items = array[len l] of ref Item;
		for(i = 0; l != nil; l = tl l)
			items[i++] = hd l;
		e = save();
	"reset" =>
		for(i := 0; i < len items; i++)
			items[i].done = 0;
		e = save();
		page = "list";
		first = 0;
	* =>
		return;
	}
	if(e != nil){
		msg = e;
		beep(300, 120);
	}else
		beep(2000, 15);
	render();
}

beep(hz, ms: int)
{
	if(ss != nil && ss->sound() == 1)
		ss->beep(hz, ms);
}

keyboard(on: int)
{
	fd := sys->open("/chan/keyboard", Sys->OWRITE);
	if(!on){
		if(fd != nil)
			sys->fprint(fd, "hide");
		return;
	}
	if(fd != nil)
		return;
	k := load Kbd "/dis/wm/keyboard.dis";
	if(k == nil)
		return;
	# straight into its module, not through a function of ours: a process
	# with our data holds our connection to the wm (t.ctxt.connfd), and
	# our window with it, until the keyboard goes
	spawn k->init(drawctxt, "keyboard" :: nil);
}

#
# Drawing: every page is rebuilt from scratch, a header and rows that
# share the height left.
#

# what is above and under the rows: the window's border, its title bar
# (the app's name, nothing else), the page line and its rule
hh(): int
{
	return 2 + titlebar->height(t) + lineh() + 1;
}

lineh(): int
{
	return 24*u;
}

rowh(): int
{
	return 34*u;
}

nrows(): int
{
	n := (H - hh()) / rowh();
	if(n < 1)
		n = 1;
	return n;
}

# The scroll bar sends a move for every step of the pointer, the arrows
# and the wheel one for every click.  The slider follows them; the rows
# are drawn when they pause, or twice a second while they do not.
settler()
{
	for(i := 0; i < 4; i++){
		n := moves;
		sys->sleep(120);
		if(n == moves)
			break;
	}
	settlec <-= 1;
}

# the panel's pixels a row takes, its rule included
rowpx(): int
{
	return rowh()+1;
}

perpage(): int
{
	return nrows();
}

render()
{
	draw1();
	endbox();
}

draw1()
{
	(title, parent, rows) := pagerows();
	per := nrows();
	total = len rows;
	shown = per;
	first = pageui->clamp(first, shown, total, step);

	if(drawn)
		tkcmd("destroy .p");
	drawn = 1;
	bar := total > per && page != "add";
	# the page line and the scroll bar stay while the rows move
	head := sys->sprint("%q %q %d %d", page, title, bar, len items);
	if(head != lasthead){
		lasthead = head;
		for(l := ".h" :: ".hs" :: ".sb" :: ".sbs" :: nil; l != nil; l = tl l)
			tk->cmd(t, "destroy "+hd l);	# or there was none
		tkcmd("frame .h -height "+string lineh()+" -bg "+paper);
		tkcmd("pack propagate .h 0");
		if(parent != nil){
			tkcmd("frame .h.back -bg "+paper);
			tkcmd("label .h.back.i -image gback -bg "+paper);
			tkcmd("label .h.back.t -text Back -font "+TITLE+" -bg "+paper+" -fg "+ink);
			tkcmd("pack .h.back.i -side left -fill y -padx "+string (4*u));
			tkcmd("pack .h.back.t -side left -fill y -padx "+string (6*u));
			for(bl := ".h.back" :: ".h.back.i" :: ".h.back.t" :: nil; bl != nil; bl = tl bl)
				tkcmd("bind "+hd bl+" <ButtonRelease-1> {send cmd back}");
			vline(".h.s0");
			tkcmd("pack .h.back .h.s0 -side left -fill y");
		}else{
			button(".h.add", "gplus", 44*u, "go add");
			vline(".h.s3");
			tkcmd("pack .h.add .h.s3 -side right -fill y");
			if(len items != 0){
				tkcmd("label .h.ed -text Edit -font "+TITLE+" -bg "+paper+" -fg "+ink+" -padx "+string (8*u));
				tkcmd("bind .h.ed <ButtonRelease-1> {send cmd go edit}");
				vline(".h.s4");
				tkcmd("pack .h.ed .h.s4 -side right -fill y");
			}
		}
		tkcmd("label .h.t -font "+TITLE+" -anchor w -bg "+paper+" -fg "+ink+" -text "+tk->quote(title));
		tkcmd("pack .h.t -side left -fill both -expand 1 -padx "+string (8*u));
		tkcmd("pack .h -side top -fill x");
		hline(".hs");
		tkcmd("pack .hs -side top -fill x");
		if(bar){
			tkcmd("scrollbar .sb -command {send cmd sbar}");
			if(u == 2)
				tkcmd(".sb configure -width 20");	# for a finger, at scale 1
			wheel(".sb");
			vline(".sbs");
			tkcmd("pack .sb .sbs -side left -fill y");
		}
	}
	if(bar)
		pageui->setbar(t, ".sb", first, per, total);
	tkcmd("frame .p -bg "+paper);

	if(page == "add"){
		addbody();
		tkcmd("pack .p -fill both -expand 1");
		tkcmd("update");
		return;
	}

	rh := rowh();
	k := first;
	for(r := 0; r < per && k < len rows; r++){
		f := ".p.r"+string r;
		row(f, rows[k], rh);
		tkcmd("pack "+f+" -side top -fill x");
		k++;
		hline(f+"s");
		tkcmd("pack "+f+"s -side top -fill x");
	}
	# the space under the last row turns pages too
	tkcmd("frame .p.rest -bg "+paper);
	touch(".p.rest", "none");
	tkcmd("pack .p.rest -side top -fill both -expand 1");
	tkcmd("pack .p -fill both -expand 1");
	tkcmd("update");
}

# the Novo item page: the entry over the keyboard, and Adicionar
addbody()
{
	rh := 40*u;
	tkcmd("frame .p.r0 -height "+string rh+" -bg "+paper);
	tkcmd("pack propagate .p.r0 0");
	tkcmd("entry .p.r0.e -font "+TITLE+" -bg "+paper+" -fg "+ink+" -borderwidth 1 -relief sunken");
	tkcmd("pack .p.r0.e -side top -fill x -expand 1 -padx "+string (10*u));
	tkcmd("bind .p.r0.e <Key-\n> {send cmd add}");
	tkcmd("pack .p.r0 -side top -fill x");
	hline(".p.r0s");
	tkcmd("pack .p.r0s -side top -fill x");
	r := ref Row("Add", "Enter does the same", "add", nil, nil, 1);
	row(".p.r1", r, rh);
	tkcmd("pack .p.r1 -side top -fill x");
	tkcmd("focus .p.r0.e");
	tkclient->wmctl(t, "kbdfocus 1");
}

# one row: the box, the name (over a second line), a mark on the right
row(w: string, it: ref Row, h: int)
{
	bg := paper;
	fg := ink;
	if(it.inv){
		bg = ink;
		fg = paper;
	}
	tkcmd("frame "+w+" -bg "+bg+" -height "+string h);
	tkcmd("pack propagate "+w+" 0");
	pad := string (10*u);
	ws := w :: nil;
	if(it.mark != nil){
		tkcmd("label "+w+".m -image "+it.mark+" -bg "+bg);
		tkcmd("pack "+w+".m -side left -fill y -padx "+pad);
		ws = (w+".m") :: ws;
	}
	if(it.end != nil){
		tkcmd("label "+w+".n -image "+it.end+" -bg "+bg);
		tkcmd("pack "+w+".n -side right -fill y -padx "+pad);
		ws = (w+".n") :: ws;
	}
	tkcmd("frame "+w+".x -bg "+bg);
	tkcmd("label "+w+".x.t -font "+TITLE+" -anchor w"+
		" -bg "+bg+" -fg "+fg+" -text "+tk->quote(it.title));
	ws = (w+".x") :: (w+".x.t") :: ws;
	if(it.sub != nil){
		tkcmd(w+".x.t configure -anchor sw");
		tkcmd("label "+w+".x.s -font "+SMALL+" -anchor nw"+
			" -bg "+bg+" -fg "+fg+" -text "+tk->quote(it.sub));
		tkcmd("pack "+w+".x.t "+w+".x.s -side top -fill both -expand 1");
		ws = (w+".x.s") :: ws;
	}else
		tkcmd("pack "+w+".x.t -side top -fill both -expand 1");
	xpad := "";
	if(it.mark == nil)
		xpad = " -padx "+pad;
	tkcmd("pack "+w+".x -side left -fill both -expand 1"+xpad);
	c := it.cmd;
	if(c == nil)
		c = "none";
	for(; ws != nil; ws = tl ws)
		touch(hd ws, c);
}

wheel(w: string)
{
	tkcmd("bind "+w+" <ButtonPress-4> {send cmd sbar scroll -1 unit}");
	tkcmd("bind "+w+" <ButtonPress-5> {send cmd sbar scroll 1 unit}");
}

touch(w, c: string)
{
	tkcmd("bind "+w+" <ButtonPress-1> {send cmd press %X %Y}");
	tkcmd("bind "+w+" <ButtonRelease-1> {send cmd release %X %Y "+c+"}");
	wheel(w);
}

button(w, img: string, width: int, c: string)
{
	tkcmd("label "+w+" -image "+img+" -width "+string width+" -bg "+paper);
	tkcmd("bind "+w+" <ButtonRelease-1> {send cmd "+c+"}");
}

#
# The box, tick and arrows, drawn so they are crisp and finger-sized at
# both scales: ink where the mask is set.
#
glyphs(d: ref Display)
{
	s := 16*u;
	glyph(d, "gbox", 18*u, 'o');
	glyph(d, "gtick", 18*u, 'v');
	glyph(d, "gdel", s, 'x');
	glyph(d, "gplus", s, '+');
	glyph(d, "gback", s, 'b');
}

glyph(d: ref Display, name: string, s: int, kind: int)
{
	r := Rect((0, 0), (s, s));
	m := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	i := d.newimage(r, Draw->GREY1, 0, Draw->Black);
	if(m == nil || i == nil)
		return;
	w := d.white;
	c := Point(s/2, s/2);
	th := u;
	q := s/4;
	case kind {
	'o' or 'v' =>
		# a square outline, two pixels thick (four at 1x)
		b := 2*u;
		m.draw(Rect((1, 1), (s-1, s-1)), w, nil, (0, 0));
		m.draw(Rect((1+b, 1+b), (s-1-b, s-1-b)), d.black, nil, (0, 0));
		if(kind == 'v'){
			# filled, with the tick cut out of it
			m.draw(Rect((1, 1), (s-1, s-1)), w, nil, (0, 0));
			m.line((q, c.y), (c.x-u, s-q-u), Draw->Endsquare, Draw->Endsquare, th, d.black, (0, 0));
			m.line((c.x-u, s-q-u), (s-q+u, q), Draw->Endsquare, Draw->Endsquare, th, d.black, (0, 0));
		}
	'+' =>
		m.line((c.x, q/2), (c.x, s-q/2), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((q/2, c.y), (s-q/2, c.y), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	'b' =>
		m.line((c.x+q/2, c.y-q-q/2), (c.x-q/2, c.y), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((c.x-q/2, c.y), (c.x+q/2, c.y+q+q/2), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	'u' =>
		m.fillpoly(array[] of {Point(c.x, q), Point(s-q/2, s-q), Point(q/2, s-q)}, ~0, w, (0, 0));
	'd' =>
		m.fillpoly(array[] of {Point(q/2, q), Point(s-q/2, q), Point(c.x, s-q)}, ~0, w, (0, 0));
	'x' =>
		m.line((q, q), (s-q, s-q), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
		m.line((s-q, q), (q, s-q), Draw->Endsquare, Draw->Endsquare, th, w, (0, 0));
	}
	tkcmd("image create bitmap "+name);
	tk->putimage(t, name, i, m);
}

hline(w: string)
{
	tkcmd("frame "+w+" -height 1 -bg "+ink);
}


vline(w: string)
{
	tkcmd("frame "+w+" -width 1 -bg "+ink);
}

#
# Little helpers
#

joinw(l: list of string): string
{
	s := "";
	for(; l != nil; l = tl l){
		if(s != "")
			s += " ";
		s += hd l;
	}
	return s;
}

split(s: string): (string, string)
{
	for(i := 0; i < len s; i++)
		if(s[i] == ' ')
			return (s[0:i], s[i+1:]);
	return (s, "");
}

trim(s: string): string
{
	while(s != nil && (s[len s-1] == ' ' || s[len s-1] == '\n' || s[len s-1] == '\r' || s[len s-1] == '\t'))
		s = s[0:len s-1];
	return s;
}

rev(l: list of ref Row): array of ref Row
{
	n := len l;
	a := array[n] of ref Row;
	for(; l != nil; l = tl l)
		a[--n] = hd l;
	return a;
}

tkcmd(s: string): string
{
	r := tk->cmd(t, s);
	if(r != nil && r[0] == '!')
		sys->print("todo: tk error %s on %s\n", r, s);
	return r;
}

# an error to read, in a box over the page
endbox()
{
	if(msg != ""){
		r := tk->rect(t, ".", Tk->Border);
		if(page == "add")
			r.max.y -= r.dy()/2;	# the keyboard is there
		pageui->box(t, r, msg, "OK", "cmd", "ok");
		boxed = 1;
	}else if(boxed){
		pageui->unbox(t);
		boxed = 0;
	}
}
