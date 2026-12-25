implement Titlebar;
include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Point, Rect: import draw;
include "tk.m";
	tk: Tk;
include "titlebar.m";
include "theme.m";
	theme: Theme;

# Colours of the title bar: the theme (theme= in /data/config, module/theme.m),
# read once per process.  IDLEBG/IDLEFG without the focus, FOCUSBG/
# FOCUSFG with it; the stock Inferno ones (#aaaaaa, white, blue) are the
# "inferno" theme.

# The title is bold and a little larger than the text font; the buttons
# are flat: a plain glyph in the title's own colours (icons/tk/*.bit,
# 1-bit, drawn in the label's foreground), 24x20, no bevel.
# At scale 1 on the panel everything is twice that, as in Virgil.
BUTTON: con " -relief flat -borderwidth 0 -takefocus 0"+
	" -bg IDLEBG -fg IDLEFG -activebackground IDLEBG -activeforeground IDLEFG";

title_cfg := array[] of {
	"frame .Wm_t -bg IDLEBG -borderwidth 0",
	"label .Wm_t.title -anchor w -bg IDLELBG -fg IDLEFG -font TITLEFONT",
	"bind .Wm_t <Button-1> {send wm_title move %X %Y}",
	"bind .Wm_t <Double-Button-1> {send wm_title lower .}",
	"bind .Wm_t <Motion-Button-1> {}",
	"bind .Wm_t <Motion> {}",
	"bind .Wm_t.title <Button-1> {send wm_title move %X %Y}",
	"bind .Wm_t.title <Double-Button-1> {send wm_title lower .}",
	"bind .Wm_t.title <Motion-Button-1> {}",
	"bind .Wm_t.title <Motion> {}",
};

colours: ref Theme->Colors;
u := 1;			# 2 on the panel at scale 1

init()
{
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	tk = load Tk Tk->PATH;
	if(colours == nil && (theme = load Theme Theme->PATH) != nil){
		theme->init();
		colours = theme->current();
	}
}

# title_cfg line with the theme's colours
themed(s: string): string
{
	(ib, ifg, fb, ffg) := ("#aaaaaa", "white", "blue", "white");
	if(colours != nil)
		(ib, ifg, fb, ffg) = (colours.idlebg, colours.idlefg, colours.titlebg, colours.titlefg);
	# a dotted idle bar (Paradiso's #c0c0c0, see libtk tkcolor) keeps
	# its title on a strip of paper, readable over the dots
	lb := ib;
	if(colours != nil && colours.mono && ib == "#c0c0c0")
		lb = "#ffffff";
	s = subst(s, "IDLELBG", lb);
	s = subst(s, "IDLEBG", ib);
	s = subst(s, "IDLEFG", ifg);
	s = subst(s, "FOCUSBG", fb);
	s = subst(s, "FOCUSFG", ffg);
	font := "/fonts/lucidasans/boldlatin1.8.font";
	if(u == 2)
		font = "/fonts/lucidasans/boldlatin1.13.font";
	return subst(s, "TITLEFONT", font);
}

addbut(top: ref Tk->Toplevel, name, bit, msg: string)
{
	cmd(top, themed("button .Wm_t."+name+" -bitmap "+glyph(bit)+size(24)+BUTTON+
		" -command {send wm_title "+msg+"}"));
	cmd(top, "pack .Wm_t."+name+" -side right");
}

# the panel at scale 1 is 800 wide; a remote screen (cpu) is wider
setscale(top: ref Tk->Toplevel)
{
	u = 1;
	if(top.screenr.dx() >= 600 && top.screenr.dx() < 1000)
		u = 2;
}

# x.bit, or x2.bit, the same drawing twice the size
glyph(bit: string): string
{
	if(u == 2)
		return bit[0:len bit-4]+"2.bit";
	return bit;
}

size(w: int): string
{
	return " -width "+string (w*u)+" -height "+string (20*u);
}

height(top: ref Tk->Toplevel): int
{
	h := int cmd(top, ".Wm_t cget -height");
	r := tk->rect(top, ".Wm_t", Tk->Border|Tk->Required);
	if(r.dy() > h)
		h = r.dy();
	if(mono())
		h++;		# .Wm_r
	return h;
}

mono(): int
{
	return colours != nil && colours.mono;
}

focusbind(top: ref Tk->Toplevel, ev: string, ws: list of string, bg, lbg, fg: string)
{
	add := "";
	for(; ws != nil; ws = tl ws){
		w := hd ws;
		c: string;
		if(w == ".Wm_t")
			c = w+" configure -bg "+bg;
		else if(w == ".Wm_t.title")
			c = w+" configure -bg "+lbg+" -fg "+fg;
		else
			c = w+" configure -bg "+bg+" -fg "+fg+" -activebackground "+bg+" -activeforeground "+fg;
		cmd(top, themed("bind . <"+ev+"> "+add+"{"+c+"}"));
		add = "+";
	}
	cmd(top, "bind . <"+ev+"> +{update}");
}

subst(s, old, new: string): string
{
	r := "";
	for(i := 0; i <= len s - len old; ){
		if(s[i:i+len old] == old){
			r += new;
			i += len old;
		}else
			r[len r] = s[i++];
	}
	if(i < len s)
		r += s[i:];
	return r;
}

new(top: ref Tk->Toplevel, buts: int): chan of string
{
	ctl := chan of string;
	tk->namechan(top, ctl, "wm_title");

	if(buts & Plain)
		return ctl;

	setscale(top);

	for(i := 0; i < len title_cfg; i++)
		cmd(top, themed(title_cfg[i]));

	buttons := ".Wm_t" :: ".Wm_t.title" :: nil;
	addbut(top, "e", "exit.bit", "exit");
	buttons = ".Wm_t.e" :: buttons;
	if(buts & OK){
		addbut(top, "ok", "ok.bit", "ok");
		buttons = ".Wm_t.ok" :: buttons;
	}
	if(buts & Hide){
		addbut(top, "top", "task.bit", "task");
		buttons = ".Wm_t.top" :: buttons;
	}
	if(buts & Resize){
		addbut(top, "m", "maxf.bit", "max");
		buttons = ".Wm_t.m" :: buttons;
	}
	if(buts & Help){
		addbut(top, "h", "help.bit", "help");
		buttons = ".Wm_t.h" :: buttons;
	}

	# Every window has the same bar, with the focus or without: only the
	# name is drawn reversed in the window that has the keyboard.  The
	# stock Inferno theme keeps its blue bar.
	if(colours != nil && colours.name != "inferno")
		buttons = ".Wm_t.title" :: nil;
	# one binding per widget: Tk copies a bound script into a 256-byte
	# buffer (libtk/ebind.c tkcmdbind), too small for the whole bar
	focusbind(top, "FocusIn", buttons, "FOCUSBG", "FOCUSBG", "FOCUSFG");
	focusbind(top, "FocusOut", buttons, "IDLEBG", "IDLELBG", "IDLEFG");

	# pack the title last so it gets clipped first
	cmd(top, "pack .Wm_t.title -side left -padx 4");
	cmd(top, "pack .Wm_t -fill x");
	# a 1-bit theme closes the bar with an ink rule, so an idle (paper)
	# title still stands apart from the window under it; the window's
	# own border (tkclient) draws the rest of the box
	if(colours != nil && colours.mono)
		cmd(top, "frame .Wm_r -height 1 -bg #000000; pack .Wm_r -fill x");
	else
		cmd(top, ".Wm_t configure -borderwidth 1 -relief raised");

	return ctl;
}

title(top: ref Tk->Toplevel): string
{
	if(tk->cmd(top, "winfo class .Wm_t.title")[0] != '!'){
		t := cmd(top, ".Wm_t.title cget -text");
		# settitle pads it with a space each side
		if(len t >= 2 && t[0] == ' ' && t[len t-1] == ' ')
			t = t[1:len t-1];
		return t;
	}
	return nil;
}
	
settitle(top: ref Tk->Toplevel, t: string): string
{
	s := title(top);
	tk->cmd(top, ".Wm_t.title configure -text '" + " "+t+" ");
	return s;
}

sendctl(top: ref Tk->Toplevel, c: string)
{
	cmd(top, "send wm_title " + c);
}

minsize(top: ref Tk->Toplevel): Point
{
	buts := array[] of {"e", "ok", "top", "m", "h"};
	r := tk->rect(top, ".", Tk->Border);
	r.min.x = r.max.x;
	r.max.y = r.min.y;
	for(i := 0; i < len  buts; i++){
		br := tk->rect(top, ".Wm_t." + buts[i], Tk->Border);
		if(br.dx() > 0)
			r = r.combine(br);
	}
	r.max.x += tk->rect(top, ".Wm_t." + buts[0], Tk->Border).dx();
	return r.size();
}

cmd(top: ref Tk->Toplevel, s: string): string
{
	e := tk->cmd(top, s);
	if (e != nil && e[0] == '!')
		sys->fprint(sys->fildes(2), "wmclient: tk error %s on '%s'\n", e, s);
	return e;
}
