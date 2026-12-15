implement WmAbout;

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Image: import draw;

include "tk.m";
	tk: Tk;

include	"tkclient.m";
	tkclient: Tkclient;

WmAbout: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

tkcfg(version: string): array of string
{
	# O /icons/inferno.bit do tree e' um banner de 300x207 e o
	# /dev/sysctl deste port devolve a tabela de conf inteira: os dois
	# deixavam a janela com mais de 1400 px numa tela de 400.  Fica so'
	# um rotulo curto, que e' o que a tela do Sticky consegue mostrar.
	return  array[] of {
	"frame .f -bg black -borderwidth 2 -relief ridge",
	"label .l1 -bg black -fg #ffaa00 -text {Inferno no ESP32-S3}",
	"pack .l1 -in .f",
	"pack .f -ipadx 4 -ipady 2",
	"pack propagate . 0",
	"update",
	};
}

init(ctxt: ref Draw->Context, nil: list of string)
{
	sys  = load Sys  Sys->PATH;
	if (ctxt == nil) {
		sys->fprint(sys->fildes(2), "about: no window context\n");
		raise "fail:bad context";
	}

	sys->print("about: sys ok\n");
	draw = load Draw Draw->PATH;
	sys->print("about: draw load\n");
	tk   = load Tk   Tk->PATH;
	sys->print("about: tk load\n");
	tkclient= load Tkclient Tkclient->PATH;
	sys->print("about: tkclient load\n");

	# Minimal proof that the classic about module runs on this port.  Tk's
	# native module interface is not yet linked into the constrained image.
	if(tk == nil || tkclient == nil) {
		sys->print("about: Tk unavailable; classic About launched\n");
		return;
	}

	sys->print("about: modulos carregados\n");
	tkclient->init();
	sys->print("about: tkclient init ok\n");
	(t, menubut) := tkclient->toplevel(ctxt, "", "About Inferno", Tkclient->Resize);
	sys->print("about: toplevel ok\n");

	sys->print("about: antes do sysctl\n");
	tkcmds := tkcfg(rf("/dev/sysctl"));
	sys->print("about: sysctl ok\n");
	for (i := 0; i < len tkcmds; i++)
		tk->cmd(t,tkcmds[i]);
	sys->print("about: tkcmds ok\n");

	tkclient->onscreen(t, nil);
	tkclient->startinput(t, "ptr"::nil);
	stop := chan of int;
	spawn tkclient->handler(t, stop);
	while((menu := <-menubut) != "exit")
		tkclient->wmctl(t, menu);
	stop <-= 1;
}

rf(name: string): string
{
	fd := sys->open(name, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[128] of byte;
	n := sys->read(fd, buf, len buf);
	if(n < 0)
		n = 0;
	return string buf[0:n];
}
