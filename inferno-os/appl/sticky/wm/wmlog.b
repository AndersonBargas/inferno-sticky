implement Wmlog;

#
# Variante do wmstart para ver o console do kernel: sobe o wm + a toolbar
# com a janela do Log ja' visivel (-L), em vez de iconificada.
#
#   make image INITMOD=/dis/wm/wmlog.dis
#
# Serve para o boot mostrar o /dev/log (anel de 16 KB, ver klog.c) logo de
# cara -- e' assim que se valida a janela do Log sem tocar na tela.
#
include "sys.m";
	sys: Sys;

include "draw.m";

include "wm.m";
	wm: Wm;

Wmlog: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmlog: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmlog: wm + /dis/wm/toolbar.dis -L\n");
	wm->init(ctxt, "wm" :: "/dis/wm/toolbar.dis" :: "-L" :: nil);
}
