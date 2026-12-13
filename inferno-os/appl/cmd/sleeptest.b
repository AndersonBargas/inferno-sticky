implement Sleeptest;

#
# Teste do relogio do kernel (round 69): sys->sleep(ms) tem que voltar
# depois de ~ms milissegundos e sys->millisec tem que andar.
#
#   ; /dis/sleeptest.dis
#
# Antes do round 69 o tick do SYSTIMER nao existia: o tsleep() dormia para
# sempre (checkalarms nunca era chamado) e millisec ficava em 0.
#

include "sys.m";
	sys: Sys;

include "draw.m";

Sleeptest: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;

	sys->print("sleeptest: millisec inicial %d\n", sys->millisec());

	t0 := sys->millisec();
	sys->sleep(1000);
	t1 := sys->millisec();
	sys->print("sleeptest: sleep(1000) -> %d ms (millisec %d -> %d)\n",
		t1-t0, t0, t1);

	for(i := 0; i < 3; i++){
		t0 = sys->millisec();
		sys->sleep(250);
		t1 = sys->millisec();
		sys->print("sleeptest: sleep(250) -> %d ms\n", t1-t0);
	}

	# duas metades: prova que da' para dormir varias vezes seguidas
	t0 = sys->millisec();
	for(i = 0; i < 10; i++)
		sys->sleep(100);
	sys->print("sleeptest: 10x sleep(100) -> %d ms\n", sys->millisec()-t0);
}
