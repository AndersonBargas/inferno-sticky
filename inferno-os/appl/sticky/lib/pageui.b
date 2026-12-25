implement Pageui;

#
# What an app with pages shares (module/pageui.m).
#
# The box is a Tk menu: the one widget of this Tk that has a window of
# its own over the program's, so that showing it draws the box and
# nothing else, and taking it away only what was under it.  On e-ink
# that is two small updates.  It does not move, blink or fade.
#

include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Rect, Point: import draw;
include "tk.m";
	tk: Tk;
include "tkclient.m";
	tkclient: Tkclient;
include "pageui.m";

Box: con ".pgbox";
font: string;
hidden := 0;
up := 0;			# there is a box, shown or hidden
last: (Rect, string, string, string, string);	# what it says

init(f: string)
{
	font = f;
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	tkclient = load Tkclient Tkclient->PATH;
	tkclient->init();
}

clamp(first, shown, total, step: int): int
{
	last := (total - shown + step - 1) / step * step;
	if(first > last)
		first = last;
	if(first < 0)
		first = 0;
	return first / step * step;
}

scroll(args: string, first, shown, total, step: int): int
{
	(n, f) := sys->tokenize(args, " ");
	if(n < 2)
		return first;
	case hd f {
	"moveto" =>
		first = int (real hd tl f * real total + real step / 2.0);
	"scroll" =>
		d := int hd tl f;
		if(n > 2 && len hd tl tl f >= 4 && (hd tl tl f)[0:4] == "page")
			first += d * shown;
		else
			first += d * step;
	}
	return clamp(first, shown, total, step);
}

setbar(t: ref Tk->Toplevel, w: string, first, shown, total: int)
{
	if(total < 1)
		total = 1;
	last := first + shown;
	if(last > total)
		last = total;
	tk->cmd(t, sys->sprint("%s set %g %g", w, real first / real total, real last / real total));
}

box(t: ref Tk->Toplevel, r: Rect, text, button, chn, cmd: string)
{
	unbox(t);
	up = 1;
	last = (r, text, button, chn, cmd);
	if(hidden)
		return;
	tk->cmd(t, "menu "+Box);
	lines := wrap(t, text, r.dx() * 3 / 4);
	h := measure(t, "X").y;
	w := measure(t, button).x;
	for(l := lines; l != nil; l = tl l)
		if((lw := measure(t, hd l).x) > w)
			w = lw;
	w += 3*h;
	row(t, "", w, h/3);
	for(l = lines; l != nil; l = tl l)
		row(t, hd l, w, h);
	row(t, "", w, h/3);
	if(button != nil){
		tk->cmd(t, Box+" add separator");
		row(t, button, w, 2*h);
	}
	# not a menu to choose from: a tap on the text does nothing
	for(e := "ButtonPress-1" :: "ButtonRelease-1" :: "Motion" :: "Button-1-Motion" ::
	    "Enter" :: "Leave" :: nil; e != nil; e = tl e)
		tk->cmd(t, "bind "+Box+" <"+hd e+"> {}");
	if(button != nil){
		y := int tk->cmd(t, Box+" yposition last");
		tk->cmd(t, "bind "+Box+" <ButtonRelease-1> {send "+chn+" pgbox %y "+string y+" "+cmd+"}");
	}
	b := tk->rect(t, Box, Tk->Border|Tk->Required);
	tk->cmd(t, sys->sprint("%s post %d %d", Box,
		(r.min.x + r.max.x - b.dx()) / 2, (r.min.y + r.max.y - b.dy()) / 2));
	# the window's own bar still works: to the task bar, or close
	tk->cmd(t, "grab release "+Box);
	settle(t);
}

unbox(t: ref Tk->Toplevel)
{
	up = 0;
	drop(t);
}

hide(t: ref Tk->Toplevel, on: int)
{
	if(on == hidden)
		return;
	hidden = on;
	if(!up)
		return;
	if(on)
		drop(t);
	else{
		(r, text, button, chn, cmd) := last;
		box(t, r, text, button, chn, cmd);
	}
}

drop(t: ref Tk->Toplevel)
{
	e := tk->cmd(t, Box+" cget -bd");
	if(e != nil && e[0] == '!')
		return;
	tk->cmd(t, Box+" unpost");
	tk->cmd(t, "destroy "+Box);
	settle(t);
}

# The window requests of the box are for the program's main loop, which
# may be about to work for some seconds: answer them here.
settle(t: ref Tk->Toplevel)
{
	for(;;) alt {
	s := <-t.wreq =>
		tkclient->wmctl(t, s);
	* =>
		tk->cmd(t, "update");
		return;
	}
}

row(t: ref Tk->Toplevel, s: string, w, h: int)
{
	tk->cmd(t, sys->sprint("%s add command -font %s -anchor center -width %d -height %d -label %s",
		Box, font, w, h, tk->quote(s)));
}

measure(t: ref Tk->Toplevel, s: string): Point
{
	tk->cmd(t, "label .pgm -font "+font+" -text "+tk->quote(s));
	r := tk->rect(t, ".pgm", Tk->Required);
	tk->cmd(t, "destroy .pgm");
	return (r.dx(), r.dy());
}

# text in lines of up to w pixels, broken at spaces
wrap(t: ref Tk->Toplevel, text: string, w: int): list of string
{
	(nil, f) := sys->tokenize(text, " \n");
	l: list of string;
	s := "";
	for(; f != nil; f = tl f){
		n := hd f;
		if(s != "")
			n = s+" "+n;
		if(s != "" && measure(t, n).x > w){
			l = s :: l;
			n = hd f;
		}
		s = n;
	}
	l = s :: l;
	r: list of string;
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}
