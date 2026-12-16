implement Wmsh;

#
# Sobe o wm + a toolbar com o shell na janela ja' aberto (-S): o modo
# "terminal no boot" do Sticky.  A entrada do shell vem do console (UART)
# porque o painel ainda nao tem teclado (ver appl/wm/sh.b: serialmon).
#
#   make image INITMOD=/dis/wm/wmsh.dis
#
# Sem -S (imagem padrao, wmstart) o shell fica no menu "shell" da barra.
#
include "sys.m";
	sys: Sys;

include "draw.m";

include "wm.m";
	wm: Wm;

Wmsh: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmsh: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmsh: wm + toolbar -S (shell in a window)\n");
	wm->init(ctxt, "wm" :: "/dis/wm/toolbar.dis" :: "-S" :: nil);
}
