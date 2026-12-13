implement Wmstart;

#
# Sobe o wm com um cliente no argv -- e' o que o disinit nao faz (ele
# carrega o INITMOD sem argumentos).  O wm.b so' sobe cliente quando
# recebe argv (protecao para o boot nao morrer com o servidor de janelas
# ainda subindo), entao esta casca e' o jeito de ter "wm + cliente" no
# boot sem mudar o wm.
#
# O cliente padrao e' a toolbar classica (wm/toolbar) -- ela e' o primeiro
# cliente, entao fica com o "control" do wm e poe a janela do console como
# botao "Log".  A propria toolbar sobe o About classico (wm/about-orig) num
# segundo cliente (ver o consoleproc em toolbar.b): o painel mostra a
# janela do About com o banner e a versao do /dev/sysctl, e a barra embaixo.
#
# Dando um argumento da' para escolher outro cliente sem recompilar a
# imagem:
#
#   make image INITMOD=/dis/wm/wmstart.dis            # toolbar + About
#   wmstart.dis /dis/wm/about-orig.dis               # so' o About classico
#   wmstart.dis /dis/wm/about.dis                    # o nosso about minimo
#
# O wm sobe primeiro e o cliente e' um cliente como outro qualquer; se
# ele falhar, o wm (e o resto do boot) continua, como no fallback "wm
# sem cliente":
#
#   make image INITMOD=/dis/wm/wm.dis
#
include "sys.m";
	sys: Sys;

include "draw.m";

include "wm.m";
	wm: Wm;

Wmstart: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

defaultclient := "/dis/wm/toolbar.dis";

init(ctxt: ref Draw->Context, argv: list of string)
{
	client := defaultclient;
	if(argv != nil && tl argv != nil)
		client = hd tl argv;

	sys = load Sys Sys->PATH;
	wm = load Wm "/dis/wm/wm.dis";
	if(wm == nil) {
		sys->fprint(sys->fildes(2), "wmstart: cannot load /dis/wm/wm.dis: %r\n");
		return;
	}
	sys->print("wmstart: wm + %s\n", client);
	wm->init(ctxt, "wm" :: client :: nil);
}
