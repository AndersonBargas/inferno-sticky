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

# Colours of the title bar: the theme in /data/theme (module/theme.m),
# read once per process.  IDLEBG/IDLEFG without the focus, FOCUSBG/
# FOCUSFG with it; the stock Inferno ones (#aaaaaa, white, blue) are the
# "inferno" theme.
title_cfg := array[] of {
	"frame .Wm_t -bg IDLEBG -borderwidth 1",
	"label .Wm_t.title -anchor w -bg IDLEBG -fg IDLEFG",
	# 30x22 de conteudo + 1 de borda = alvo de 32x24 (o maximo que cabe
	# na titlebar de 24 px; a largura de 32 ajuda o toque, ux-design §3.4).
	"button .Wm_t.e -bitmap exit.bit -width 30 -height 22"+
		" -command {send wm_title exit} -takefocus 0",
	"pack .Wm_t.e -side right",
	"bind .Wm_t <Button-1> {send wm_title move %X %Y}",
	"bind .Wm_t <Double-Button-1> {send wm_title lower .}",
	"bind .Wm_t <Motion-Button-1> {}",
	"bind .Wm_t <Motion> {}",
	"bind .Wm_t.title <Button-1> {send wm_title move %X %Y}",
	"bind .Wm_t.title <Double-Button-1> {send wm_title lower .}",
	"bind .Wm_t.title <Motion-Button-1> {}",
	"bind .Wm_t.title <Motion> {}",
	"bind . <FocusIn> {.Wm_t configure -bg FOCUSBG;"+
		".Wm_t.title configure -bg FOCUSBG -fg FOCUSFG;update}",
	"bind . <FocusOut> {.Wm_t configure -bg IDLEBG;"+
		".Wm_t.title configure -bg IDLEBG -fg IDLEFG;update}",
};
colours: ref Theme->Colors;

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
	s = subst(s, "IDLEBG", ib);
	s = subst(s, "IDLEFG", ifg);
	s = subst(s, "FOCUSBG", fb);
	return subst(s, "FOCUSFG", ffg);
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

	for(i := 0; i < len title_cfg; i++)
		cmd(top, themed(title_cfg[i]));

	if(buts & OK)
		cmd(top, "button .Wm_t.ok -bitmap ok.bit -width 30 -height 22"+
			" -command {send wm_title ok} -takefocus 0; pack .Wm_t.ok -side right");

	if(buts & Hide)
		cmd(top, "button .Wm_t.top -bitmap task.bit -width 30 -height 22"+
			" -command {send wm_title task} -takefocus 0; pack .Wm_t.top -side right");

	if(buts & Resize)
		cmd(top, "button .Wm_t.m -bitmap maxf.bit -width 30 -height 22"+
			" -command {send wm_title max} -takefocus 0; pack .Wm_t.m -side right");

	if(buts & Help)
		cmd(top, "button .Wm_t.h -bitmap help.bit -width 30 -height 22"+
			" -command {send wm_title help} -takefocus 0; pack .Wm_t.h -side right");

	# pack the title last so it gets clipped first
	cmd(top, "pack .Wm_t.title -side left");
	cmd(top, "pack .Wm_t -fill x");

	return ctl;
}

title(top: ref Tk->Toplevel): string
{
	if(tk->cmd(top, "winfo class .Wm_t.title")[0] != '!')
		return cmd(top, ".Wm_t.title cget -text");
	return nil;
}
	
settitle(top: ref Tk->Toplevel, t: string): string
{
	s := title(top);
	tk->cmd(top, ".Wm_t.title configure -text '" + t);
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
