implement Mesaapp;

#
# mesa.b — a Mesa do Inferno no Sticky (fase 2: input, gestos,
# navegacao, foco e refresh por diferenca).
#
# Fase 1 (round 70/71): um frame estatico em 400x240, sem entrada.
# Fase 2 (este arquivo): le /dev/pointer (touch), /dev/buttons (opcional)
# e /dev/log; navega entre a mesa e as fichas; responde a tap, swipe
# horizontal, swipe vertical e borda inferior ↑; exporta /mnt/mesa/status
# e /mnt/mesa/ctl; e compoe cada frame num image fora da tela, compara
# com o frame anterior e escolhe parcial (tinta, L0/L3) ou grey full.
#
# O desenho continua o da lingua Mesa: regua 32, palco 184, lombada 24; 4
# niveis (0/110/176/250), fontes /fonts/mesa/*, traco de 1 px, chanfro 6.
# A mesa (view "mesa") e' identica a' fase 1; a ficha aberta (view
# "ficha") ocupa o palco e ganha numero na regua e "‹ mesa" na lombada.
#
# Round 83 (diretriz do usuario): a BARRA DE CARIMBO SAIU.  Ela mostrava
# "ha N s / N tons" -- a idade do dado -- e o pedido foi o oposto: gastar
# o espaco e o refresh com o PROPRIO dado.  Os 16 px voltaram para o palco
# (168 -> 184) e cada superficie se repinta quando o dado muda, sob uma
# politica de throttle de uma janela (ver §83 do port-plan):
#
#   regua (relogio)   ~60 s   parcial de 1 linha (a faixa do relogio)
#   ficha 01 ambiente  10 s   quando visivel (rtc + SHT40)
#   ficha 02 log      por linha, coalescido (janela de 500 ms)
#   ficha 08 terminal idem, pela saida do sh
#   ficha 09 energia   60 s   quando visivel (o grafico precisa de amostras)
#
# Regra: UM refresh por janela, com o conteudo mais novo.  Nada de fila:
# o que chega na janela fica pendente e entra no proximo (o `coalesced=M'
# do epd mostra isso no log do kernel).  Toque do usuario tem prioridade
# (commit imediato).
#
# Refresh: guarda o frame anterior; se TODO pixel que mudou tem destino
# L0 ou L3 e a mudanca cabe em 40% da tela, o frame e' "parcial" (o
# epd.c com EPDPARTIAL=1 escolhe o LUT mono).  Se houver cinza no destino
# ou a mudanca for grande, e' "grey full".  O log `mesa: refresh ...` e
# `epd: ... part=...` devem concordar; ver docs/port-plan.md §71.
#

include "sys.m";
	sys: Sys;

include "draw.m";
	draw: Draw;
	Display, Font, Image, Point, Rect, Pointer: import draw;

include "mesa.m";
	mesa: Mesa;
	Config, Workspace, Tile: import mesa;

# o terminal roda o sh de verdade (/dis/sh.dis) num Prog proprio; a saida
# vem por /mnt/mesa/term (file2chan) -- o kernel nao tem #| ligado ate'
# este round (ver §77.2 e a nota em conf.c).
include "sh.m";

Mesaapp: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

# geometria da lingua Mesa (px logicos)
W:		con 400;
H:		con 240;
RulerH:		con 32;
StageY1:	con 216;		# fim do palco (32..215): 184 px, sem carimbo
LombadaY:	con 216;		# lombada 24 (216..239)
Margin:		con 8;
Gutter:		con 4;
Col1:		con 236;
Col2:		con 144;
Row1:		con 100;		# 40+100+4+72 = 216 = StageY1
Row2:		con 72;
BandH:		con 16;
Chamfer:	con 6;
TabX0:		con 86;
TabW:		con 38;		# 8 pestanas * 38 = 304; 86+304 = 390 (alvo >= 32 px)
Ntab:		con 8;		# fichas 01..08 (08 = terminal); a 09 e' EXTRA (ver Nslot)
BackX1:		con 80;
# Round 85: a ficha "energia" NAO tem pestana -- pedido do usuario ("a
# pagina de bateria nao precisa ter um numero reservado so' pra ele...
# podia ter um simbolo de bateria").  Ela e' aberta pelo icone da bateria
# na regua e, aberta, mostra o simbolo no lugar do numero.  Nslot = espaco
# de indices: 0..7 na lombada + 8 = energia (os arrays por ficha usam
# Nslot; Ntab e' o que a lombada desenha).
Nslot:		con 9;

# paleta (L0..L3)
L0:		con 0;
L1:		con 110;
L2:		con 176;
L3:		con 250;

# view
ViewMesa:	con 0;
ViewFicha:	con 1;

# alvo do toque
TgtNone:	con 0;
TgtPanel:	con 1;
TgtTab:		con 2;
TgtBack:	con 3;
TgtContent:	con 4;
TgtRow:		con 5;		# linha da ficha 06 (SISTEMA)
TgtField:	con 6;		# campo da ficha 03 (anotacoes)
TgtKey:		con 7;		# tecla do teclado virtual (downi = r*10+c)
TgtTermField:	con 8;		# campo da ficha 08 (terminal)
TgtTermUp:	con 9;		# botao ↑ (historico)
TgtTermDown:	con 10;		# botao ↓ (historico)
TgtBattery:	con 11;		# icone da bateria na regua -> ficha 09
TgtProfile:	con 12;		# botao de perfil da ficha 09 (downi = 0..2)
TgtTree:	con 13;		# a arvore (quadrado preto) da regua
# alvo do icone da bateria na regua (40x32, cobre o icone de 24x10)
BatTgtX:	con 356;
BatTgtW:	con 40;

# teclado virtual (ficha 03 "anotacoes", design-language §4.7/vl-notas):
# campo 384x32 em foco e, embaixo, a grade de 10 colunas x 4 linhas de
# 38x32 (>= 32 px de alvo).  A grade fica DENTRO do palco (72..200), logo
# acima do carimbo/lombada: nao cobre conteudo nenhum -- a gaveta de 40 px
# do §4.9 nao cabe um teclado de alvos de 32 px (ver docs/port-plan.md).
KbX:		con 10;		# grade 380 px centrada (10..390)
KbY:		con 72;		# 4 * 36 = 144 -> termina em 216 (StageY1)
KbCols:		con 10;
KbRows:		con 4;
KbKeyW:		con 38;
KbKeyH:		con 36;		# round 83: 144 px de grade no palco de 184
KbFieldX:	con 8;
KbFieldY:	con 36;
KbFieldW:	con 384;
KbFieldH:	con 32;
KbMax:		con 80;		# 80 caracteres (design-language §4.7 / R13)
KbHoldMs:	con 4000;	# gesto 5+6 pressionados juntos
KbTickMs:	con 200;	# granularidade do detector do gesto

# ficha 08 "terminal" (design-language §4.10 / port-plan §77):
# campo de comando 304x32 + dois botoes de historico de 32x32 na MESMA
# linha (36..68) -- todos os alvos >= 32 px.  A saida ocupa 72..189
# (9 linhas de mono.13) e rola por swipe/botoes; com o teclado virtual
# aberto a grade de 10x4 entra no lugar da saida (72..200), como na ficha
# 03, para nao existir overlay.  A linha de comando comeca com o chevron
# "›" (desenhado no campo, texto na saida).
TermWs:		con 7;		# indice da ficha 08
TFieldX:	con 8;
TFieldY:	con 36;
TFieldW:	con 304;
TFieldH:	con 32;
THistX:		con 316;	# ↑ (316..348), ↓ (352..384)
THistW:		con 32;
THistGap:	con 4;
TOutY:		con 72;
TOutY1:		con 215;	# 72 + 11*13 (palco de 184)
TOutW:		con 384;
TermLines:	con 11;
TermScroll:	con 6;		# linhas por swipe (ScrollLines)
TermMax:	con 200;	# anel de saida (linhas)
TermHist:	con 16;		# comandos no historico
TermCmdMax:	con 96;		# runes na linha de comando
TermWidth:	con 380;	# largura util da saida (quebra de linha)
TermPath:	con "/mnt/mesa/term";	# file2chan que recebe a saida do sh

# codigos especiais de tecla (fora do ASCII imprimivel)
Kshift:		con -1;
Kmode:		con -2;
Kdel:		con 8;		# backspace injetado
Kenter:		con 10;		# retorno injetado
Kspace:		con 32;		# espaco injetado

# ficha 06: 3 linhas de 32 px (o design pede alvo >= 32) + rodape 13 px.
# Round 83: a linha "bateria" saiu (o dado vive na ficha 09 "energia").
SysRowH:	con 32;
SysRows:	con 3;

# ficha 09 "energia" (round 83): mesma grade 2x2 da mesa (Col1/Row1 em
# cima, Col2/Row2 embaixo): bateria, tendencia, autonomia e perfil.  Os 3
# botoes de perfil tem 44x32 (alvo >= 32 px).
EnergyWs:	con 8;		# indice da ficha 09
Nsamp:		con 24;		# amostras no grafico (24 * 5 px = 120)
PlotW:		con 132;
PlotH:		con 50;
PlotX:		con 254;	# dentro do painel B (248..392)
PlotY:		con 58;
ProfBtnW:	con 44;
ProfBtnH:	con 32;
ProfY:		con 166;

# janelas do throttle (ms): 1 refresh por janela, conteudo mais novo.
# WinInk e' o piso de qualquer commit (um parcial mono custa ~0,3-0,9 s de
# vidro; commitar mais rapido so' enfileirava refreshes).
WinInk:		con 500;
WinAmb:		con 10000;	# ficha 01 quando visivel
WinEnergy:	con 60000;	# ficha 09 quando visivel
SampIdle:	con 30000;	# amostra do gauge fora da ficha 09
TickMs:		con 200;	# granularidade do laco de throttle no Limbo
# cfgproc waits this long after a request so the refresh finishes first.
# CfgLate is the slack: a longer sleep is not the design, it is a stall,
# and gets the one `timeout: cfgproc ...' line.
CfgSleep:	con 3000;
CfgLate:	con 2000;

# pendencia de repintura (bits do st.pend)
Plog:		con 1;
Pterm:		con 2;
Pclock:		con 4;
Pamb:		con 8;
Penergy:	con 16;
Pmesa:		con 32;		# paineis da mesa (o dado real mudou)
Pbatt:		con 64;		# nivel da bateria no icone da regua
Pnotes:		con 128;		# lista de /data/notas mudou

# gesto
TapPx:		con 12;
SwipePx:	con 40;		# horizontal (pedido da fase 2)
ScrollPx:	con 24;		# vertical (design-language §5.3)
TapMs:		con 700;	# long-press ainda nao tem acao na fase 2
ScrollLines:	con 6;		# uma "pagina" de swipe no log
LogLines:	con 12;		# 12 * 13 = 156 em 159 px
LogStep:	con 1;		# botao ↑/↓
MaxLog:		con 256;
MaxBands:	con 32;

State: adt {
	display:	ref Display;
	img:	ref Image;	# a tela (/dev/draw)
	frame:	ref Image;	# fora da tela; = img se nao alocar
	direct:	int;		# frame == img
	black:	ref Image;	# L0
	half:	ref Image;	# L1 110
	grey:	ref Image;	# L2 176
	paper:	ref Image;	# L3 250
	f26:	ref Font;
	f19:	ref Font;
	f15:	ref Font;
	f13:	ref Font;
	fmono:	ref Font;
	probe:	ref Image;
	# Cobertura de glifos por (fonte, rune) em tabela hash de tamanho fixo.
	# Era uma LISTA LIGADA varrida por caractere de cada texto: com ~200
	# entradas e centenas de textos por frame, o compose gastava o tempo
	# todo nessa varredura (ver docs/port-plan.md §77).  Agora e' O(1).
	covf:	array of string;	# fonte (nome) ou nil = slot livre
	covr:	array of int;		# rune
	covo:	array of int;		# 0 livre, 1 ok, 2 ausente
	probes:	int;			# testrune() de verdade (diagnostico)
	seen:	list of int;
	nrune:	int;
	nmiss:	int;

	cfg:	ref Config;
	wstab:	array of ref Workspace;
	nws:	int;
	view:	int;
	ws:	int;			# ficha corrente (0..6)
	focus:	int;		# painel focado na mesa (0,1,2,5)
	mesafocus:	int;		# para onde volta ao fechar
	scroll:	array of int;	# por ficha (linhas acima do fim)

	treeicon: ref Image;
	treetried: int;
	# Round 83: bases cacheadas.  Cada `st.frame.X()' e' um RPC ao
	# /dev/draw e no silicio custa dezenas de ms; a regua tinha ~12 draws
	# (a arvore sozinha ~30) e a lombada ~30.  Com as bases em image o
	# compose faz 1 blit por faixa.
	rb:	array of ref Image;	# base da regua: 0 = mesa (arvore), 1 = ficha
	lb:	array of ref Image;	# base da lombada: 0 = mesa, 1 = ficha
	lbview:	int;			# variante que drawlombadabase monta
	plot:	ref Image;		# grafico da ficha 09 (fora da tela)
	clkstr:	string;			# ultimo HH:MM (o compose nao abre /dev/time)
	# round 85: hora de parede (/dev/time acertado pelo PCF8563) e o
	# retrato REAL dos paineis da mesa.  Tudo e' escrito so' pelo laco
	# unico (o contentproc manda `ref Dados'); o compose so' le'.
	clkdate: string;		# "sáb, 29 nov" (nil = sem hora de parede)
	clkvalid: int;			# 1 = /dev/time tem hora de parede
	mdlast: int;			# ms do ultimo applydados()
	mdclock: string;		# HH:MM do painel 01
	mddate: string;
	mdtemp: string;			# "23,4 °C"
	mdhum: string;			# "48 %UR"
	mduptime: string;		# "1h02" (ficha 01/06)
	mdupcoarse: string;		# "agora"/"3h" (paineis: nao muda a cada lote)
	mdmem: string;			# "266/1182 KB" (pool, ficha 06)
	mdmb: string;			# "3 MB" (pool, painel 06)
	mdnote: string;			# primeira linha da ultima nota
	mdnotes: string;		# "3 notas"
	mdn: int;			# arquivos em /data/notas
	mdsig: string;			# assinatura do retrato (evita repintar)
	battdrawn: int;			# % desenhado no icone (evita repintar)
	# instrumentacao do toque (round 85): o silicio diz onde o tempo vai
	taps: int;			# toques desde o boot
	tdown: int;			# ms do down
	thit: int;			# ms depois do hittarget
	trel: int;			# ms do inicio do release
	datach:	chan of ref Dados;	# fontes de leitura -> laco unico
	wakech:	chan of int;		# pedido de leitura imediata

	# bateria (BQ27220 via /dev/battery; battok = leitura valida)
	battok:	int;
	battmv:	int;			# mV
	battma:	int;			# mA com sinal (+ = carregando)
	battpct:	int;			# %
	battrem:	int;			# mAh restantes
	battfull:	int;			# mAh cheios
	battdes:	int;			# mAh de projeto
	battemp:	int;			# 0,1 C
	battflags: int;			# flags cruas do BATTERY_STATUS
	battst:	string;			# charging | discharging | full | idle | absent
	bsamp:	array of int;		# anel de corrente (mA)
	bpct:	array of int;		# anel de SoC (%)
	bhead:	int;			# inicio do anel
	bn:	int;			# amostras validas
	lastsamp: int;			# ms da ultima amostra

	# perfil de energia (/dev/power) e persistencia (/data)
	prof:	string;			# nome do perfil corrente
	uptimems: int;			# uptime do kernel na ultima leitura
	proferr: string;		# erro do ultimo pedido de perfil
	saved:	int;			# 1 = estado restaurado de /data
	wrote:	string;			# (round 83; substituido por wsom/wprof/wficha)
	# round 84: configuracao persistida (/data/lib/ndb/local)
	orientacao: string;		# retrato|paisagem (ficha 06; ainda nao gira)
	escala: string;			# "1.0" (ficha 06; ainda nao escala)
	carimbo: string;		# ligado|desligado (reservado; round 83 tirou do layout)
	wsom: string;			# ultimo valor gravado no ctl (evita reescrever)
	wprof: string;
	wficha: string;
	cfgch: chan of int;		# pedido de gravacao (o cfgproc grava)

	# throttle de repintura: ver a nota no topo do arquivo
	pend:	int;			# bits Plog|Pterm|Pclock|Pamb|Penergy
	lastcommit: int;		# ms do ultimo commit
	lastamb: int;			# ms do ultimo commit da ficha 01
	lastenergy: int;		# ms do ultimo commit da ficha 09
	coal:	int;			# linhas acumuladas na janela corrente
	ncoal:	int;			# batches coalescidos (diagnostico)
	tickch:	chan of int;		# tick de 200 ms do throttle
	evch:	chan of Evento;		# fontes de dados -> laco unico
	subch:	chan of int;		# visibilidade (assinatura) dos paineis
	sub:	int;			# o que esta' assinado agora
	ambt:	string;			# ultima leitura de /dev/th
	ambc:	string;			# ultima leitura do /dev/rtc

	ptrch:	chan of ref Pointer;
	btnch:	chan of string;
	logch:	chan of string;
	ctlch:	chan of (string, chan of string);
	statch:	chan of (chan of string);
	clockch: chan of int;
	buttons: int;		# /dev/buttons respondeu?
	pointer: int;		# /dev/pointer abriu?
	logok:	int;		# /dev/log abriu?

	downb:	int;
	down:	Point;
	downms:	int;
	downkind: int;
	downi:	int;
	moved: int;

	ackkind: int;
	acki:	int;

	logbuf:	array of string;
	loghead: int;
	logn:	int;
	logpart: string;
	lastclock: string;

	prev:	array of byte;
	cur:	array of byte;
	haveprev: int;
	bpl:	int;
	changed: int;
	percent: int;
	partials: int;
	regime:	int;		# RdFull | RdPartial | RdNone
	forcerefresh: int;
	fullnext: int;
	commits: int;
	lastrect: string;
	lastbands: int;

	keyboard: int;
	kbdfd:	ref Sys->FD;
	kbdin:	int;		# /dev/keyboard abriu (ha' leitor de teclado)	# /dev/kbdin (injecao; nil = sem o device)
	kbdch:	chan of int;	# runas lidas de /dev/keyboard
	kbdlayer: int;		# 0 = letras, 1 = simbolos/digitos/acentos
	kbdshift: int;		# maiusculas (letras)
	kbdack:	int;		# tecla invertida no down (-1 = nenhuma)
	kbdmark: int;		# ultima tecla (marca de 10x2 na base)
	kbd0:	int;		# ms the rune reached Mesa (TapTrace)
	note:	string;		# campo da ficha 03 (UTF-8)
	noten:	int;		# runas no campo (limite KbMax)
	gestch:	chan of int;	# ticker do gesto 5+6
	b5:	int;		# botao 5 pressionado
	b6:	int;		# botao 6 pressionado
	gest:	int;		# os dois juntos (cronometro correndo)
	gestfired: int;		# o gesto de 4 s ja' disparou nesta pressao
	gestt0:	int;		# ms do inicio dos dois juntos
	sound: int;		# espelho do global `sound' do kernel (/dev/buttonsctl)
	bat: string;		# /mnt/sys/battery (nil = ausente, mostra '-')
	battried: int;
	reloads: int;
	ptrev: int;		# eventos de ponteiro vistos (log dos primeiros)

	scany0:	int;		# faixa de linhas que o proximo diff precisa varrer
	scany1:	int;		# (ack da lombada -> so' a lombada; senao 0..H)

	# ficha 08 (terminal): entrada, saida e execucao (ver §77)
	tin:	string;			# linha de comando (UTF-8)
	tinn:	int;			# runes em tin (limite TermCmdMax)
	tlines:	array of string;	# anel da saida
	thead:	int;
	tn:	int;
	tpart:	string;			# linha em construcao (sem \n ainda)
	tbusy:	int;			# um comando esta' rodando
	tdirty:	int;			# saida nova desde o ultimo redraw
	termio:	ref Sys->FileIO;	# /mnt/mesa/term (saida do sh)
	termch:	chan of string;		# termserver -> laco (bytes do sh)
	shch:	chan of int;		# termexec -> laco (comando terminou)
	ttick:	chan of int;		# ticker de redraw da saida (2 s)
	thist:	array of string;	# historico (anel de TermHist)
	thn:	int;			# comandos ja' digitados
	thpos:	int;			# 0 = editando; 1 = ultimo; ...

	err:	string;
};

Cover: adt {
	font:	string;
	rune:	int;
	ok:	int;
};

#
# Evento (round 83): o unico tipo que atravessa o canal das fontes de dados
# para o laco de eventos.  ADT PEQUENO passado POR VALOR (o canal copia os
# 4 ints): nao ha' alocacao por evento e nao ha' ponteiro compartilhado
# entre kprocs.
#
#   tipo   EvClock | EvAmb | EvEnergy | EvSample
#   ficha  qual ficha pediu (0..8; -1 = nenhuma)
#   regiao RegClock | RegStage | RegBand | RegAll (regiao suja)
#   n      linhas/amostras que entraram no evento (coalescing)
#
EvClock:	con 0;		# o minuto virou (regua)
EvAmb:		con 1;		# /dev/th ou /dev/rtc mudou (ficha 01)
EvEnergy:	con 2;		# hora de repintar a ficha 09 (60 s)
EvSample:	con 3;		# amostra do gauge (nao pinta)

RegClock:	con 1;		# a faixa do relogio na regua
RegStage:	con 2;		# o palco (corpo da ficha)
RegBand:	con 4;		# a lombada
RegAll:		con 7;

Evento: adt {
	tipo:	int;
	ficha:	int;
	regiao:	int;
	n:	int;
};

# tamanho da tabela de cobertura (potencia de 2): 512 slots cobrem com
# folga as ~200 combinacoes (fonte,rune) da Mesa; o que passar disso cai
# no testrune() toda vez (nunca colide no uso real).
Ncov:	con 512;

# Aquecimento da cache de glifos (uma chamada de width por fonte com todos
# os caracteres da lingua).  Ficou DESLIGADO: com o flush por glifo ainda
# no lugar (libdraw/font.c) ele custava ~370 ms x ~130 runes x 5 fontes no
# silicio -- foi o "3 minutos" do primeiro frame.  Agora que o loadchar nao
# fluscha mais, ele e' barato no QEMU; no silicio ainda nao foi medido.
# Knob: 1 liga, 0 desliga.  Ver docs/port-plan.md §77.8.
WarmGlyphs:	con 0;
# Micro-banco de primitivos no init (diagnostico; ver bench()).  Custa ~1 s
# no QEMU e imprime o custo de cada chamada -- so' para a imagem de sonda.
BenchDraw:	con 0;
# Verbose: os `sys->print' de fase do compose/commit.  Em 0 (entrega) so'
# as linhas de resumo saem; em 1 volta o detalhe por fase.
Verbose:	con 0;
# TapTrace: one `mesa: tecla ...' line per typed rune (baseline probe
# build; scripts/baseline.sh flips this con).  Measures the key from the
# finger to the end of the field commit; the `epd: r#N ... total=' line
# that follows is the panel half.  Off in the delivery image: each print
# costs ~0.16-0.33 s on silicon.
TapTrace:	con 0;


# Nivel da ESTRUTURA (banda de rotulo e campo de identidade), round 82.
# O desenho pedia L2 (176), mas no vidro do Sticky o L2 quase nao se separa
# do papel: medindo a foto do painel (out/panel-photo.jpg, tom de cinza da
# imagem), o papel (L3) sai em ~186 e o L1 (0x77) em ~154; o L2 cai no meio
# (~170), a ~8% do papel -- com 78,5% da tela em papel e 10,7% em L2 o
# primeiro frame sai "lavado" (o relato do silicio) e o histograma do epd
# mostra L1=0.  Com a estrutura em L1 o cinza aparece no vidro.
# Knob de A/B: BandLvl: con L2  volta ao desenho original (ver §82).
BandLvl:	con L1;

# regime do ultimo refresh
RdNone:		con 0;
RdPartial:	con 1;
RdFull:		con 2;
Rdraw:		con 3;		# frame copiado inteiro; o epd decide o regime

#
# I/O da Mesa: /dev/pointer (toque), /dev/buttons, /dev/log, teclado e o
# /mnt/mesa.  Fica FORA do init de proposito: cada open/read/bind/file2chan
# e' um syscall que bloqueia (release/acquire do Dis) e no silicio custa uma
# volta de escalonador (~370 ms medidos).  Sao ~10 syscalls aqui -- ~3,7 s
# que o primeiro frame nao precisa esperar.  Chamado logo depois do
# `redraw(init)`, antes do laco de eventos (nenhum toque se perde: a fila
# do /dev/pointer e' do kernel e o leitor so' comeca depois).
#
setupio(st: ref State)
{
	ptrfd := sys->open("/dev/pointer", Sys->OREAD);
	if(ptrfd != nil){
		st.pointer = 1;
		spawn ptrreader(ptrfd, st.ptrch);
	}else
		sys->fprint(sys->fildes(2), "mesa: /dev/pointer: %r (sem toque)\n");

	# /dev/buttonsinfo diz se o driver dos 3 botoes esta' de pe (no
	# QEMU os gpios sem pull-up fazem buttonsok=0; o arquivo existe mas
	# a leitura de eventos falharia).
	if(buttonspresent()){
		btnfd := sys->open("/dev/buttons", Sys->OREAD);
		if(btnfd != nil){
			st.buttons = 1;
			spawn btnreader(btnfd, st.btnch);
		}
	}
	# o detector do gesto 5+6 (4 s) so' precisa acordar se ha' botoeira
	if(st.buttons)
		spawn kbdgestproc(st);

	st.sound = kernelgetsound();	# open+read: so' aqui, fora do init

	logfd := sys->open("/dev/log", Sys->OREAD);
	if(logfd != nil){
		st.logok = 1;
		spawn logreader(logfd, st.logch);
	}else
		st.logok = 0;

	# Teclado virtual: a leitura e' /dev/keyboard (o MESMO fluxo do
	# UART, via kbdq) e a escrita e' /dev/kbdin (devcons: kbdputc por
	# runa).  A tecla injeta no kernel e a runa volta pelo leitor de
	# teclado: um unico caminho para o dedo, o UART e o teste.
	kbfd := sys->open("/dev/keyboard", Sys->OREAD);
	if(kbfd != nil)
		spawn kbdreader(kbfd, st.kbdch);
	else
		sys->fprint(sys->fildes(2), "mesa: /dev/keyboard: %r (sem teclado)\n");
	st.kbdin = kbfd != nil;
	st.kbdfd = sys->open("/dev/kbdin", Sys->OWRITE);
	if(st.kbdfd == nil)
		sys->fprint(sys->fildes(2), "mesa: /dev/kbdin: %r (teclado sem injecao)\n");

	# /mnt/mesa: o ramo #s do devsrv faz um diretorio comum virar
	# diretorio de arquivos sinteticos (file2chan).  O diretorio vazio
	# /mnt/mesa vem do FS; se o bind falhar, a Mesa segue sem ctl.
	mkctl(st);
}

#
# Micro-banco de primitivos (sessao de performance).  Cada numero e' o custo
# de 10 chamadas no relogio do kernel (10 ms de resolucao): responde "quanto
# custa UMA chamada" no silicio, onde o compose leva dezenas de segundos e o
# QEMU nao serve de modelo.
#
bench(st: ref State)
{
	if(st.display == nil)
		return;
	img := st.display.newimage(Rect((0, 0), (64, 32)), Draw->GREY8, 0, Draw->White);
	if(img == nil)
		return;
	sys->print("mesa: bench inicio t=%dms\n", nowms());

	t := nowms();
	for(i := 0; i < 10; i++)
		st.f13.width("abc");
	sys->print("mesa: bench 10x width(abc) = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		st.f13.width("ambiente");
	sys->print("mesa: bench 10x width(ambiente) = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		img.text(Point(0, 12), st.black, (0, 0), st.f13, "abc");
	sys->print("mesa: bench 10x text = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		img.draw(Rect((0, 0), (64, 32)), st.paper, nil, (0, 0));
	sys->print("mesa: bench 10x draw = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		img.readpixels(Rect((0, 0), (1, 1)), array[8] of byte);
	sys->print("mesa: bench 10x readpixels(1x1) = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		st.frame.readpixels(Rect((0, 0), (8, 8)), array[8*8] of byte);
	sys->print("mesa: bench 10x readpixels(8x8 frame) = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		fit(st.f13, "ambiente", 200);
	sys->print("mesa: bench 10x fit(ambiente) = %dms\n", nowms() - t);

	t = nowms();
	for(i = 0; i < 10; i++)
		utf8(st, st.f13, "ambiente 12:34", "bench");
	sys->print("mesa: bench 10x utf8 = %dms\n", nowms() - t);
	sys->print("mesa: bench fim\n");
}

init(ctxt: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	if(sys == nil)
		return;

	draw = load Draw Draw->PATH;
	if(draw == nil){
		sys->fprint(sys->fildes(2), "mesa: cannot load Draw: %r\n");
		return;
	}
	mesa = load Mesa Mesa->PATH;
	if(mesa == nil){
		sys->fprint(sys->fildes(2), "mesa: cannot load %s: %r\n", Mesa->PATH);
		return;
	}

	st := ref State;
	# --- marcas de tempo do boot (sessao de performance) ---------------
	# nowms() e' o relogio do kernel (ticks de 100 Hz) desde o clockinit;
	# o kernel imprime `perf: boot(... clock=...)` com o mesmo instante em
	# us desde o RST, entao e' so' somar para ter o tempo absoluto.
	tinit := nowms();
	sys->print("mesa: init t=%dms (relogio do kernel)\n", tinit);

	st.display = Display.allocate(nil);
	if(st.display == nil){
		sys->fprint(sys->fildes(2), "mesa: cannot allocate Display: %r\n");
		return;
	}
	st.img = st.display.image;
	st.black = st.display.rgb(L0, L0, L0);
	st.half = st.display.rgb(L1, L1, L1);
	st.grey = st.display.rgb(BandLvl, BandLvl, BandLvl);
	st.paper = st.display.rgb(L3, L3, L3);

	# Fontpack (docs/port-plan.md §78): o .pack e' a familia inteira (o
	# texto do .font + todas as subfontes) num arquivo so'.  O openfont()
	# abre UMA vez em vez de ~73 (11,6 s no silicio).  O .font solto
	# continua no FS como reserva: se o pack faltar (rootimg antigo), o
	# caminho antigo vale e o desenho e' o mesmo.
	st.f26 = openfont2(st.display, "/fonts/mesa/text.26.pack", "/fonts/mesa/text.26.font");
	sys->print("mesa: font 26 t=%dms\n", nowms());
	st.f19 = openfont2(st.display, "/fonts/mesa/text.19.pack", "/fonts/mesa/text.19.font");
	sys->print("mesa: font 19 t=%dms\n", nowms());
	st.f15 = openfont2(st.display, "/fonts/mesa/text.15.pack", "/fonts/mesa/text.15.font");
	sys->print("mesa: font 15 t=%dms\n", nowms());
	st.f13 = openfont2(st.display, "/fonts/mesa/text.13.pack", "/fonts/mesa/text.13.font");
	sys->print("mesa: font 13 t=%dms\n", nowms());
	st.fmono = openfont2(st.display, "/fonts/mesa/mono.13.pack", "/fonts/mesa/mono.13.font");
	sys->print("mesa: font mono t=%dms\n", nowms());
	# Aquece a cache de glifos: UMA chamada de width por fonte carrega
	# todos os glifos de uma vez.  Sem isso, cada glifo novo usado no
	# primeiro frame custa um flush/syscall que BLOQUEIA (release/acquire
	# do Dis: ~20 ms no silicio) -- o compose do primeiro frame gastava
	# segundos so' nisso (ver docs/port-plan.md §77).
	warm := " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[]^_`abcdefghijklmnopqrstuvwxyz{|}~§°·áãçéêíóõú—…‹↑↓⚙✓";
	if(WarmGlyphs){
		wf := array[] of {st.f26, st.f19, st.f15, st.f13, st.fmono};
		for(wi := 0; wi < len wf; wi++)
			if(wf[wi] != nil){
				tw := nowms();
				wf[wi].width(warm);
				sys->print("mesa: warm %d t=%dms (+%d)\n", wi, nowms(), nowms() - tw);
			}
	}

	# "" = slot livre (nome de fonte nunca e' vazio)
	st.covf = array[Ncov] of {* => ""};
	st.covr = array[Ncov] of {* => -1};
	st.covo = array[Ncov] of {* => 0};
	tfonts := nowms();
	sys->print("mesa: init fonts=+%dms (t=%dms)\n", tfonts - tinit, tfonts);

	# namespace proprio: o bind de #s em /mnt/mesa nao vaza para o
	# namespace do init (o sh de debug herda este).
	sys->pctl(Sys->FORKNS, nil);

	# frame fora da tela: o commit e' um draw so' (R2) e o diff le'
	# os pixels daqui, nao da tela.
	full := Rect((0, 0), (W, H));
	st.frame = st.display.newimage(full, Draw->GREY8, 0, Draw->White);
	if(st.frame == nil){
		sys->fprint(sys->fildes(2), "mesa: sem image fora da tela; desenho direto (%r)\n");
		st.frame = st.img;
		st.direct = 1;
	}
	st.bpl = draw->bytesperline(full, st.frame.depth);
	if(st.bpl < W)
		st.bpl = W;
	st.prev = array[st.bpl*H] of byte;
	st.cur = array[st.bpl*H] of byte;
	timg := nowms();
	sys->print("mesa: init image=+%dms (t=%dms)\n", timg - tfonts, timg);

	st.cfg = loadconfig(st);
	if(st.cfg == nil){
		sys->fprint(sys->fildes(2), "mesa: sem configuracao; nada a desenhar\n");
		return;
	}
	buildwstab(st);
	tyaml := nowms();
	sys->print("mesa: init yaml=+%dms (t=%dms, %d workspaces)\n",
		tyaml - timg, tyaml, st.nws);

	st.scroll = array[Nslot] of {* => 0};
	st.logbuf = array[MaxLog] of string;
	st.tlines = array[TermMax] of string;
	st.thist = array[TermHist] of string;
	st.tin = "";
	st.tinn = 0;
	st.tpart = "";
	st.tn = 0;
	st.thead = 0;
	st.tbusy = 0;
	st.tdirty = 0;
	st.thn = 0;
	st.thpos = 0;
	st.termio = nil;
	now := nowms();
	focusorder = array[] of {0, 1, 2, 5};
	st.fullnext = 1;
	st.focus = 0;
	st.mesafocus = 0;
	st.ws = 0;
	st.view = ViewMesa;
	# o som e' o global do kernel (buttons.c), que nasce em 0: a Mesa
	# obedece o mesmo estado e a ficha 06 mostra o toggle coerente.
	# (lido em setupio(), depois do primeiro frame: e' open+read)
	st.sound = 0;
	st.regime = RdNone;
	st.lastrect = "-";
	# round 85: hora de parede (/dev/time acertado pelo PCF8563) e a data
	# do MESMO epoch -- um open+read no init, nao no compose.
	clocktick(st);
	st.lastclock = st.clkstr;	st.clkdate = nil;
	st.clkvalid = 0;
	st.mdlast = 0;
	st.mdclock = "--:--";
	st.mddate = "-";
	st.mdtemp = "-";
	st.mdhum = "-";
	st.mduptime = "-";
	st.mdupcoarse = "agora";
	st.mdmb = "-";
	st.mdmem = "-";
	st.mdnote = "";
	st.mdnotes = "";
	st.mdn = 0;
	st.mdsig = "";
	st.battdrawn = -1;
	st.taps = 0;
	st.tdown = 0;
	st.thit = 0;
	st.trel = 0;

	st.pend = 0;
	st.lastcommit = now;
	st.lastamb = 0;
	st.lastenergy = 0;
	st.coal = 0;
	st.ncoal = 0;
	st.ambt = nil;
	st.ambc = nil;
	st.prof = nil;
	st.uptimems = 0;
	st.proferr = nil;
	st.saved = 0;
	st.wrote = nil;
	st.orientacao = "";
	st.escala = "";
	st.carimbo = "";
	st.wsom = "";
	st.wprof = "";
	st.wficha = "";
	st.sub = 0;
	st.lastsamp = 0;
	st.battok = 0;
	st.battmv = 0;
	st.battma = 0;
	st.battpct = 0;
	st.battrem = 0;
	st.battfull = 0;
	st.battdes = 0;
	st.battemp = 0;
	st.battflags = 0;
	st.battst = nil;
	st.bsamp = array[Nsamp] of {* => 0};
	st.bpct = array[Nsamp] of {* => 0};
	st.bhead = 0;
	st.bn = 0;
	st.rb = nil;
	st.lb = nil;
	st.lbview = 0;
	st.plot = nil;
	# estado persistido (ficha/som/perfil) vem do /data, se houver
	stateread(st);

	st.ptrch = chan[32] of ref Pointer;
	st.btnch = chan[16] of string;
	st.logch = chan[8] of string;
	st.ctlch = chan of (string, chan of string);
	st.cfgch = chan[1] of int;
	st.statch = chan of (chan of string);
	st.clockch = chan[1] of int;
	st.datach = chan of ref Dados;
	st.wakech = chan[1] of int;
	st.kbdch = chan[16] of int;
	st.termch = chan of string;
	st.shch = chan of int;
	st.ttick = chan of int;
	st.gestch = chan[1] of int;
	st.tickch = chan[1] of int;
	st.evch = chan[8] of Evento;
	st.subch = chan[1] of int;
	st.kbdfd = nil;
	st.kbdlayer = 0;
	st.kbdshift = 0;
	st.kbdack = -1;
	st.kbdmark = -1;
	st.note = "";
	st.noten = 0;
	st.b5 = 0;
	st.b6 = 0;
	st.gest = 0;
	st.gestfired = 0;
	st.ptrev = 0;

	# (os opens/spawns do /dev/pointer, /dev/buttons, /dev/log, teclado e
	# o /mnt/mesa ficam em setupio(), chamado DEPOIS do primeiro frame --
	# cada open/read/bind e' um syscall que BLOQUEIA no Dis e custa uma
	# volta de escalonador; ver docs/port-plan.md §77.8)

	# O primeiro frame e' caro no silicio (compose com centenas de draws +
	# o refresh do painel).  Este carimbo responde "a Mesa chegou a
	# desenhar?" sem depender do `refresh #1' (que so' sai depois do
	# commit).  O epd imprime `epd: r#1 ...' quando o vidro termina.
	# --- micro-banco (silicio): custo de cada primitivo, 10x --------------
	# Num image de rascunho 64x32 (nao mexe no frame).  Separa "chamada
	# cara" de "compose caro" quando o vidro demora dezenas de segundos.
	if(BenchDraw)
		bench(st);

	# As bases cacheadas (regua e lombada) sao montadas UMA vez, antes do
	# primeiro frame: 2 images de 400x32 e 2 de 400x24 (~30 KB) e ~30
	# draws.  Depois disso, cada compose faz 1 blit por faixa.
	mkbases(st);
	tsetup := nowms();

	# UMA linha de init: cada sys->print e' um handoff do Dis (~325 ms no
	# silicio a 80 MHz, ~160 a 160 MHz).  Eram ~14 linhas (~2-4 s); agora
	# e' 1 de init + 1 de estado + 1 de dica.  O detalhe por fase
	# (fontes/papel/regua/corpo) fica atras do Verbose.
	tboot := nowms();
	redraw(st, "init");
	tsetupio := nowms();
	setupio(st);
	sys->print("mesa: init t=%dms fonts=+%d image=+%d yaml=+%d(%d ws) setup=+%d "
		+ "| frame 1 ok (%d ms) setupio=+%dms | po=%d btn=%d log=%d kbd=%d/%d som=%s "
		+ "| %d runes, %d ausentes | ficha=%d pend=%d cfg=%s\n",
		tinit, tfonts - tinit, timg - tfonts, tyaml - timg, st.nws,
		tsetup - tyaml, tsetupio - tboot, nowms() - tsetupio,
		st.pointer, st.buttons, st.logok, st.kbdfd != nil, st.kbdin,
		onoffstr(st.sound), st.nrune, st.nmiss, st.ws, st.pend, cfgline(st));

	subscribe(st);
	spawn contentproc(st);
	spawn cfgproc(st);
	spawn tickerproc(st);
	spawn termticker(st);

	sys->print("mesa: tap/swipe; /mnt/mesa/{status,ctl}; ↑+↓ 4 s ou borda ↑; "
		+ "ficha 08 terminal (pestana 08), 09 energia (icone da bateria)\n");
	for(;;){
		alt {
		p := <-st.ptrch =>
			handleptr(st, p);
		s := <-st.btnch =>
			handlebtn(st, s);
		s := <-st.logch =>
			logadd(st, s);
		s := <-st.termch =>
			termout(st, s);
		<-st.shch =>
			termdone(st);
		r := <-st.kbdch =>
			kbdapply(st, r);
		<-st.gestch =>
			kbdgest(st);
		<-st.ttick =>
			# a saida do sh em curso: o throttle junta na janela
			if(st.tdirty && isterm(st))
				arm(st, Pterm);
		<-st.tickch =>
			flushpending(st);
		e := <-st.evch =>
			handleevent(st, e);
		d := <-st.datach =>
			applydados(st, d);
		(cmd, reply) := <-st.ctlch =>
			e := docmd(st, cmd);
			alt {
			reply <-= e =>
				;
			* =>
				;
			}
		rc := <-st.statch =>
			s := statusstr(st);
			alt {
			rc <-= s =>
				;
			* =>
				;
			}
		<-st.clockch =>
			# o relogio da regua e' tinta; o commit escolhe parcial
			c := nowclock();
			if(c != st.lastclock){
				st.lastclock = c;
				redraw(st, "clock");
			}
		}
	}
}

#
# Persistencia do estado da Mesa (round 83, diretriz): qual ficha estava
# aberta, som e perfil.  O arquivo e' o attrdb do Inferno
# (/data/lib/ndb/local), uma linha chave=valor por linha -- o mesmo
# formato do /dev/battery e do /dev/power, entao o parser e' o mesmo.
#
# Sem a particao `data' (a imagem de uso nao a tem, ver §81.10) o open
# falha, nada e' lido e nada e' escrito: a Mesa sobe no default.  A
# escrita e' um log no flash (datafs) e por isso NAO acontece em cada
# toque: so' quando `ficha', `som' ou `perfil' mudam de valor.
#
#
# --- /data/lib/ndb/local: configuracao persistida (round 84) --------------
#
# Contrato: o KERNEL e' o unico escritor do arquivo (o #P nao tem
# truncate; ver docs/port-plan.md §84.3).  A Mesa le' o attrdb INTEIRO no
# boot e aplica som/perfil/ficha; orientacao/escala/carimbo ficam no State
# (a ficha 06 mostra) e mudanca vai por /data/ctl (`config chave=valor'),
# nunca por write direto.
#
cfgpath: con "/data/lib/ndb/local";
cfgctl: con "/data/ctl";

cfgok := 0;			# o attrdb abriu (imagem com a particao `data')

# Le' o arquivo INTEIRO: o readfile() acima para no 1o \n, e a 1a linha
# do attrdb e' o comentario do cabecalho.
cfgreadall(): string
{
	fd := sys->open(cfgpath, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[4096] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	cfgok = 1;
	return string buf[0:n];
}

# Uma chave do attrdb: `chave=valor', '#' comenta, indentacao continua.
cfgget(s, key: string): string
{
	if(s == nil)
		return "";
	for(l := splitall(s, '\n'); l != nil; l = tl l){
		line := trim(hd l);
		if(len line == 0 || int line[0] == '#')
			continue;
		i := indexof(line, '=');
		if(i <= 0)
			continue;
		if(trim(line[0:i]) == key)
			return trim(line[i+1:]);
	}
	return "";
}

cfgbool(v: string): int
{
	if(v == "ligado" || v == "on" || v == "1")
		return 1;
	return 0;
}

cfgprofidx(tag: string): int
{
	if(tag == "economico")
		return 0;
	if(tag == "equilibrado")
		return 1;
	if(tag == "desempenho")
		return 2;
	return -1;
}

# Aplica o perfil no kernel sem passar por setprofile(): o setprofile
# imprime e chama statewrite; no boot o valor veio do proprio arquivo.
cfgapplyprofile(tag: string): int
{
	names := array[] of {"economico", "equilibrado", "desempenho"};
	i := cfgprofidx(tag);
	if(i < 0)
		return -1;
	fd := sys->open("/dev/power", Sys->OWRITE);
	if(fd == nil)
		return -1;
	if(sys->fprint(fd, "%s", names[i]) < 0)
		return -1;
	return 0;
}

# Grava UMA chave: o kernel reescreve o arquivo inteiro num registro.
cfgwrite(k, v: string)
{
	if(!cfgok)
		return;
	fd := sys->open(cfgctl, Sys->OWRITE);
	if(fd == nil)
		return;
	cmd := sys->sprint("config %s=%s", k, v);
	b := array of byte cmd;
	if(sys->write(fd, b, len b) < 0)
		sys->fprint(sys->fildes(2), "mesa: /data/ctl config %s: %r\n", k);
}

cfgdef(v, d: string): string
{
	if(v == nil || v == "")
		return d;
	return v;
}

# Resumo para a linha de init (sem print extra: cada sys->print custa
# ~160-325 ms no silicio).
cfgline(st: ref State): string
{
	if(!cfgok)
		return "-";
	p := profkey(st.prof);
	if(p == "")
		p = "-";
	return sys->sprint("%s/%s/%s/%s", cfgdef(st.orientacao, "retrato"),
		cfgdef(st.escala, "1.0"), cfgdef(st.carimbo, "desligado"), p);
}

#
# Le' o estado do /data e APLICA (o round 83 so' mostrava): som no global
# do kernel (buttons.c), perfil no /dev/power, ficha antes do 1o frame.
#
stateread(st: ref State)
{
	s := cfgreadall();
	if(s == nil){
		st.saved = 0;
		return;
	}
	som := cfgget(s, "som");
	perfil := cfgget(s, "perfil");
	ficha := cfgget(s, "ficha");
	# 1. ficha inicial (antes do primeiro frame)
	if(ficha != ""){
		n := atoi(ficha) - 1;
		if(n >= 0 && n < Nslot && (n == EnergyWs || wsat(st, n) != nil || n == TermWs))
			st.ws = n;
	}
	# 2. som: so' mexe no global do kernel se for diferente
	if(som != ""){
		want := cfgbool(som);
		if(want != kernelgetsound())
			kernelsetsound(st, want);
		st.sound = want;
	}
	# 3. perfil: le' o atual e so' troca se o arquivo pedir outro
	readprofile(st);
	want := profkey(perfil);
	if(want != "" && want != profkey(st.prof)){
		if(cfgapplyprofile(want) == 0)
			readprofile(st);
	}
	# 4. o resto e' estado de UI (a ficha 06 mostra)
	st.orientacao = cfgget(s, "orientacao");
	st.escala = cfgget(s, "escala");
	st.carimbo = cfgget(s, "carimbo");
	# o que ja' esta' no arquivo: nao reescrever a toa
	st.wsom = som;
	st.wprof = profkey(perfil);
	st.wficha = ficha;
	st.saved = 1;
}

#
# Escrita do estado: SO' pelo ctl do kernel (`echo 'config chave=valor' >
# /data/ctl').  A Mesa NUNCA abre /data/lib/ndb/local para escrita:
#   - o `#P` nao implementa OTRUNC (o truncate nao acontece), entao uma
#     escrita por cima deixaria o rabo velho e o valor antigo "voltaria"
#     na releitura (bug real, achado na sessao do kernel/round 84);
#   - o attrdb e' do kernel: ele valida, canonicaliza e reescreve o
#     arquivo inteiro num registro so'.
# Sem o ctl (imagem sem a particao `data' ou kernel antigo) o open falha e
# a Mesa simplesmente nao persiste -- o resto segue igual.
#
# Valores canonicos do kernel: som=ligado|desligado,
# perfil=economico|equilibrado|desempenho, ficha=01..08.
#
#
# Escrita: a UI so' MARCA (statewrite) e um kproc grava depois
# (stateflush).  NUNCA no caminho da pintura: o `#P' escreve na SPI1 com
# os caches suspensos e um PP/SE longo pode segurar o kproc da flash; a
# tela ja' foi atualizada (§84.11).  O kernel e' o unico escritor do
# attrdb (o #P nao tem truncate).
#
# `ficha' NAO e' gravada: trocar de ficha e' navegacao, nao configuracao
# (persistir a cada toque gastaria um registro por navegacao).  A leitura
# de `ficha' continua em stateread.
#
statewrite(st: ref State)
{
	if(!cfgok)
		return;
	# canal de 1: se ja' ha um pedido pendente, o novo se perde -- o
	# cfgproc le' o estado final (coalescido de proposito)
	alt {
	st.cfgch <-= 1 =>
		;
	* =>
		;
	}
}

# Grava o que mudou.  Roda no cfgproc, 3 s depois do ultimo pedido: o
# compose+commit+refresh ja' terminou, a tela mostra a ficha nova antes
# de qualquer escrita na flash.
stateflush(st: ref State)
{
	on := "desligado";
	if(st.sound != 0)
		on = "ligado";
	if(on != st.wsom){
		cfgwrite("som", on);
		st.wsom = on;
	}
	p := profkey(st.prof);
	if(p != "" && p != st.wprof){
		cfgwrite("perfil", p);
		st.wprof = p;
	}
}

# One line when a capped wait actually hit its cap, in the same vocabulary
# as the kernel's timeoutlog(): first hit and every 100th, so a stalled
# loop cannot flood the UART.  `ms' is the measured wait.
timeoutlog(name: string, ms: int, n: int)
{
	if(n > 1 && (n % 100) != 0)
		return;
	sys->print("timeout: %s apos %d ms (esperas=%d)\n", name, ms, n);
}

cfgproc(st: ref State)
{
	t0, t1, n: int;

	n = 0;
	for(;;){
		<-st.cfgch;
		t0 = nowms();
		sys->sleep(CfgSleep);	# deixa o refresh terminar
		t1 = nowms();
		# sys->sleep is a fixed wait, not a timeout: only a sleep that
		# overruns it by more than CfgLate (the UI/scheduler stalled)
		# prints.  The number is the real elapsed time.
		if(t1 - t0 > CfgSleep + CfgLate){
			n = n + 1;
			timeoutlog("cfgproc", t1 - t0, n);
		}
		stateflush(st);
	}
}

# nome do perfil no vocabulario do kernel (sem acento)
profkey(p: string): string
{
	if(p == nil)
		return "";
	if(p == "econômico" || p == "economico" || p == "eco")
		return "economico";
	if(p == "equilibrado" || p == "equil")
		return "equilibrado";
	if(p == "desempenho" || p == "desem")
		return "desempenho";
	return p;
}

loadconfig(st: ref State): ref Config
{
	(cfg, err) := mesa->readconfig("/etc/mesa.yaml");
	if(err != nil){
		sys->fprint(sys->fildes(2), "mesa: %s\n", err);
		sys->fprint(sys->fildes(2), "mesa: usando a configuracao embutida\n");
		return mesa->default();
	}
	st.err = nil;
	return cfg;
}

buildwstab(st: ref State)
{
	st.wstab = array[Ntab] of ref Workspace;
	st.nws = 0;
	for(l := st.cfg.workspaces; l != nil; l = tl l){
		w := hd l;
		n := atoi(w.id) - 1;
		if(n >= 0 && n < Ntab){
			if(st.wstab[n] == nil)
				st.nws++;
			st.wstab[n] = w;
		}
	}
}

wsat(st: ref State, n: int): ref Workspace
{
	if(n < 0 || n >= Ntab)
		return nil;
	return st.wstab[n];
}

wsid(n: int): string
{
	return sys->sprint("%.2d", n+1);
}

wsname(st: ref State, n: int): string
{
	if(n == TermWs)
		return "terminal";
	if(n == EnergyWs)
		return "energia";
	w := wsat(st, n);
	if(w == nil || w.name == nil || w.name == "")
		return "-";
	return w.name;
}

openfont2(d: ref Display, path: string, plain: string): ref Font
{
	f := Font.open(d, path);
	if(f == nil){
		f = Font.open(d, plain);
		if(f != nil)
			sys->fprint(sys->fildes(2), "mesa: fontpack %s ausente; usando %s (lento)\n", path, plain);
	}
	if(f == nil){
		sys->fprint(sys->fildes(2), "mesa: fonte %s: %r (usando *default*)\n", path);
		f = Font.open(d, "*default*");
	}
	return f;
}

#
# --- entrada --------------------------------------------------------------
#

ptrreader(fd: ref Sys->FD, ch: chan of ref Pointer)
{
	b := array[64] of byte;
	for(;;){
		n := sys->read(fd, b, len b);
		if(n <= 0)
			break;
		p := bytes2ptr(b, n);
		if(p != nil)
			ch <-= p;
	}
}

bytes2ptr(b: array of byte, n: int): ref Pointer
{
	if(n < 49 || int b[0] != 'm')
		return nil;
	x := int string b[1:13];
	y := int string b[13:25];
	but := int string b[25:37];
	msec := int string b[37:49];
	return ref Pointer(but, (x, y), msec);
}

btnreader(fd: ref Sys->FD, ch: chan of string)
{
	buf := array[256] of byte;
	part := "";
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		part += string buf[0:n];
		for(;;){
			i := indexof(part, '\n');
			if(i < 0)
				break;
			line := trim(part[0:i]);
			part = part[i+1:];
			if(line != "")
				ch <-= line;
		}
		if(len part > 4096)
			part = part[len part-4096:];
	}
}

buttonspresent(): int
{
	fd := sys->open("/dev/buttonsinfo", Sys->OREAD);
	if(fd == nil)
		return 0;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return 0;
	f := fields(string buf[0:n]);
	if(len f >= 2 && f[0] == "ok" && f[1] == "1")
		return 1;
	return 0;
}

#
# --- som: o global do kernel (buttons.c) ----------------------------------
#
# O buttonsinfo poe "sound N" nos primeiros campos (o parser `fields' da
# Mesa so' devolve 8); o buttonsctl aceita "sound on"/"sound off" (e
# "0"/"1").  A Mesa nao guarda um estado proprio: st.sound e' so' o
# espelho, relido ao abrir a ficha 06 e ao escrever.
#
kernelgetsound(): int
{
	fd := sys->open("/dev/buttonsinfo", Sys->OREAD);
	if(fd == nil)
		return 0;
	buf := array[512] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return 0;
	f := fields(string buf[0:n]);
	for(i := 0; i+1 < len f; i++)
		if(f[i] == "sound")
			return atoi(f[i+1]) != 0;
	return 0;		# kernel sem o campo: o padrao e' desligado
}

kernelsetsound(st: ref State, on: int): int
{
	fd := sys->open("/dev/buttonsctl", Sys->OWRITE);
	if(fd == nil){
		sys->fprint(sys->fildes(2), "mesa: /dev/buttonsctl: %r\n");
		return -1;
	}
	cmd := "sound off";
	if(on)
		cmd = "sound on";
	if(sys->fprint(fd, "%s", cmd) < 0){
		sys->fprint(sys->fildes(2), "mesa: buttonsctl sound: %r\n");
		return -1;
	}
	st.sound = on;
	sys->print("mesa: som %s (global do kernel)\n", onoffstr(on));
	return 0;
}

onoffstr(v: int): string
{
	if(v != 0)
		return "ligado";
	return "desligado";
}

#
# Bateria: /mnt/sys (esp32-sys) ainda nao esta' integrado.  Se o arquivo
# existir, a primeira linha e' o valor; se nao, a ficha mostra "-".  Nao
# inventa numero: a linha e' de leitura e o carimbo continua honesto.
#
#
# --- bateria e perfil de energia (round 83) -------------------------------
#
# O gauge BQ27220 esta' no kernel (bq27220.c, /dev/battery do devsensors.c)
# e entrega TUDO numa linha chave=valor:
#
#   voltage=4120mV current=-120mA percent=78% capacity=1234/1500mAh
#   design=1500mAh temp=25.4C status=discharging flags=0x0001
#
# Uma leitura = open + read (2 syscalls, ~30-50 ms no silicio a 160 MHz).
# Por isso: le' sob demanda (ao abrir a ficha 09), amostra o anel a cada
# SampIdle e NUNCA dentro do compose -- o compose usa os campos ja'
# decodificados.
#
# O perfil vive no kernel (profile.c, /dev/power): ler devolve profile=...
# e uptime=; escrever troca CPU/beat/wake/refresh de verdade.
#
# procura a substring `sub' em `s' (o indexof() deste arquivo e' por
# caractere, herdado do desenho 1-bit original)
strindex(s, sub: string): int
{
	if(len sub == 0)
		return 0;
	for(i := 0; i + len sub <= len s; i++)
		if(s[i:i+len sub] == sub)
			return i;
	return -1;
}

kvint(s, key: string, dflt: int): int
{
	i := strindex(s, key + "=");
	if(i < 0)
		return dflt;
	i += len key + 1;
	neg := 0;
	if(i < len s && s[i] == '-'){
		neg = 1;
		i++;
	}
	v := 0;
	n := 0;
	while(i < len s){
		c := s[i];
		if(c < '0' || c > '9')
			break;
		v = v*10 + (c - '0');
		i++;
		n++;
	}
	if(n == 0)
		return dflt;
	if(neg)
		return -v;
	return v;
}

kvstr(s, key: string): string
{
	i := strindex(s, key + "=");
	if(i < 0)
		return nil;
	i += len key + 1;
	j := i;
	while(j < len s && s[j] != ' ' && s[j] != '\n' && s[j] != '\r')
		j++;
	if(j == i)
		return nil;
	return s[i:j];
}

readfile(path: string): string
{
	fd := sys->open(path, Sys->OREAD);
	if(fd == nil)
		return nil;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return nil;
	s := string buf[0:n];
	i := indexof(s, '\n');
	if(i >= 0)
		s = s[0:i];
	return trim(s);
}

#
# Le' o gauge para os campos de st.  Devolve 1 se a leitura e' valida.
# Sem o device (QEMU sem BQTEST) ou sem o chip (bqok=0) devolve 0 e a
# ficha mostra "sem bateria" -- nada e' inventado.
#
#
# Le' o gauge para os campos de st.  Devolve 1 se a leitura e' valida.
# Sem o device (QEMU sem BQTEST) ou sem o chip (bqok=0) devolve 0 e a
# ficha mostra "sem bateria" -- nada e' inventado.
#
# Round 85: a mesma leitura serve ao laco (via `ref Dados'), entao o
# parser escreve num `Dados' e o applydados copia para o State.
#
readbattery(st: ref State): int
{
	s := readfile("/dev/battery");
	if(s == nil){
		st.battok = 0;
		st.battst = "absent";
		return 0;
	}
	d := ref Dados;
	if(!parsebattery(s, d)){
		st.battok = 0;
		st.battst = "absent";
		return 0;
	}
	st.battok = 1;
	st.battmv = d.battmv;
	st.battma = d.battma;
	st.battpct = d.battpct;
	st.battrem = d.battrem;
	st.battfull = d.battfull;
	st.battdes = d.battdes;
	st.battemp = d.battemp;
	st.battflags = d.battflags;
	st.battst = d.battst;
	return 1;
}

parsebattery(s: string, d: ref Dados): int
{
	d.battmv = kvint(s, "voltage", 0);
	d.battma = kvint(s, "current", 0);
	d.battpct = kvint(s, "percent", 0);
	cap := kvstr(s, "capacity");
	if(cap != nil){
		i := indexof(cap, '/');
		if(i >= 0){
			d.battrem = atoi(cap[0:i]);
			d.battfull = atoi(cap[i+1:]);
		}
	}
	d.battdes = kvint(s, "design", 0);
	t := kvstr(s, "temp");
	if(t != nil){
		neg := 0;
		if(len t > 0 && t[0] == '-'){
			neg = 1;
			t = t[1:];
		}
		k := indexof(t, '.');
		if(k >= 0){
			ip := atoi(t[0:k]);
			fp := 0;
			if(k+1 < len t && t[k+1] >= '0' && t[k+1] <= '9')
				fp = (int t[k+1]) - '0';
			d.battemp = ip*10 + fp;
			if(neg)
				d.battemp = -d.battemp;
		}
	}
	d.battflags = kvint(s, "flags", 0);
	st := kvstr(s, "status");
	if(st == nil || st == "")
		st = "idle";
	d.battst = st;
	d.battok = 1;
	return 1;
}

#
# Anel de amostras do grafico (corrente e SoC), em ordem cronologica.  Uma
# amostra em menos de 1 s e' ignorada (abrir a ficha chama duas vezes).
#
samplebattery(st: ref State)
{
	now := nowms();
	if(st.lastsamp != 0 && now - st.lastsamp < 1000)
		return;
	st.lastsamp = now;
	if(!st.battok)
		return;
	i := (st.bhead + st.bn) % Nsamp;
	st.bsamp[i] = st.battma;
	st.bpct[i] = st.battpct;
	if(st.bn < Nsamp)
		st.bn++;
	else
		st.bhead = (st.bhead + 1) % Nsamp;
	if(st.plot != nil)
		redrawplot(st);
}

readprofile(st: ref State)
{
	s := readfile("/dev/power");
	if(s == nil){
		st.prof = nil;
		return;
	}
	p := kvstr(s, "profile");
	if(p != nil)
		st.prof = p;
	st.uptimems = kvint(s, "uptime", 0);
}

setprofile(st: ref State, i: int): int
{
	names := array[] of {"econômico", "equilibrado", "desempenho"};
	if(i < 0 || i >= len names)
		return 0;
	fd := sys->open("/dev/power", Sys->OWRITE);
	if(fd == nil){
		st.proferr = "sem /dev/power";
		sys->print("mesa: perfil: /dev/power: %r\n");
		return 0;
	}
	if(sys->fprint(fd, "%s", names[i]) < 0){
		st.proferr = "escrita falhou";
		return 0;
	}
	st.proferr = nil;
	st.prof = names[i];
	readprofile(st);
	statewrite(st);
	sys->print("mesa: perfil %s (cpu/beat/wake/quiet aplicados pelo kernel)\n", names[i]);
	return 1;
}

#
# Uptime legivel: "3h12" / "12min" / "45s".  Vem do kernel (ticks de
# 100 Hz), nao do RTC -- o RTC e' hora de parede e pode ser acertado.
#
uptimestr(ms: int): string
{
	s := ms / 1000;
	if(s < 0)
		s = 0;
	if(s >= 3600)
		return sys->sprint("%dh%.2d", s/3600, (s/60)%60);
	if(s >= 60)
		return sys->sprint("%dmin", s/60);
	return sys->sprint("%ds", s);
}

#
# Autonomia estimada: mAh restantes / corrente media do anel (so' amostras
# em descarga, |i| > 20 mA).  Carregando nao ha' autonomia a estimar; sem
# amostra devolve "-" (numero inventado num painel de energia e' pior que
# um travessao).
#
autonomiastr(st: ref State): string
{
	if(!st.battok)
		return "-";
	if(st.battst == "charging")
		return "carregando";
	sum := 0;
	n := 0;
	for(i := 0; i < st.bn; i++){
		ma := st.bsamp[(st.bhead + i) % Nsamp];
		if(ma < -20){
			sum += -ma;
			n++;
		}
	}
	if(n == 0 || st.battrem <= 0)
		return "-";
	avg := sum / n;
	if(avg <= 0)
		return "-";
	mins := st.battrem * 60 / avg;
	if(mins >= 60)
		return sys->sprint("~%dh%.2d", mins/60, mins%60);
	return sys->sprint("~%dmin", mins);
}

avgcurrent(st: ref State): (int, int)
{
	sum := 0;
	c := 0;
	for(i := 0; i < st.bn; i++){
		ma := st.bsamp[(st.bhead + i) % Nsamp];
		if(ma < -20){
			sum += -ma;
			c++;
		}
	}
	if(c == 0)
		return (0, 0);
	return (sum / c, c);
}

#
# Grafico de tendencia: barras de corrente em torno do eixo zero (para
# baixo = descarga, para cima = carga), desenhado num image fora da tela
# (PlotW x PlotH) e blitado pelo compose.  Assim o compose da ficha 09 nao
# paga as Nsamp barras -- so' o blit -- e o grafico so' e' remontado quando
# entra amostra nova.  O eixo zero e' L1 (estatico); as barras sao tinta
# L0, entao o parcial mono continua valendo.
#
redrawplot(st: ref State)
{
	img := st.plot;
	if(img == nil)
		return;
	img.draw(img.r, st.paper, nil, (0, 0));
	mid := PlotH/2;
	img.draw(Rect((0, mid), (PlotW, mid+1)), st.half, nil, (0, 0));
	if(st.bn == 0)
		return;
	maxa := 100;
	for(i := 0; i < st.bn; i++){
		a := st.bsamp[(st.bhead + i) % Nsamp];
		if(a < 0)
			a = -a;
		if(a > maxa)
			maxa = a;
	}
	slot := PlotW / Nsamp;
	if(slot < 2)
		slot = 2;
	for(j := 0; j < st.bn; j++){
		ma := st.bsamp[(st.bhead + j) % Nsamp];
		a := ma;
		if(a < 0)
			a = -a;
		h := (mid-1) * a / maxa;
		if(h < 1)
			h = 1;
		x := j*slot + 1;
		if(x + slot - 2 > PlotW)
			break;
		if(ma < 0)
			img.draw(Rect((x, mid), (x+slot-1, mid+h)), st.black, nil, (0, 0));
		else
			img.draw(Rect((x, mid-h), (x+slot-1, mid)), st.black, nil, (0, 0));
	}
}

isamb(st: ref State): int
{
	return st.view == ViewFicha && st.ws == 0;
}

#
# Contrato dos paineis (`visible(bool)`): ao mostrar uma ficha o laco avisa
# o kproc de conteudo pelo canal `subch' quais fontes passam a ser lidas;
# ao esconder, desassina.  Ficha invisivel = zero leitura e zero refresh.
#
SubAmb:		con 1;
SubEnergy:	con 2;

subscribe(st: ref State)
{
	m := 0;
	# a mesa tambem mostra ambiente (temperatura, data): assina com ela
	if(isamb(st) || st.view == ViewMesa)
		m |= SubAmb;
	if(isenergy(st))
		m |= SubEnergy;
	if(m == st.sub)
		return;
	st.sub = m;
	alt {
	st.subch <-= m =>
		;
	* =>
		;
	}
}

isenergy(st: ref State): int
{
	return st.view == ViewFicha && st.ws == EnergyWs;
}

logreader(fd: ref Sys->FD, ch: chan of string)
{
	buf := array[8192] of byte;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		ch <-= string buf[0:n];
	}
}

#
# --- conteudo vivo (round 83) ---------------------------------------------
#
# UM kproc faz o trabalho periodico e so' MANDA EVENTO; quem pinta e' o
# laco unico (alt) pelo throttle.  Assim nada aqui atropela um refresh em
# curso e a politica "1 refresh por janela" fica num lugar so'.
#
# Visibilidade (contrato dos paineis): este kproc so' LE a fonte quando a
# ficha esta' na tela -- o laco avisa pelo canal `subch' (isamb/isenergy).
# Ficha nao visivel = zero leitura e zero refresh.
#
#   relogio da regua   o minuto virou -> EvClock (parcial de 1 linha)
#   ficha 01           10 s com a ficha visivel -> EvAmb (rtc + th)
#   ficha 09           60 s com a ficha visivel -> EvEnergy (+ amostra)
#   fora da ficha 09   EvSample a cada 30 s (o grafico ganha historia)
#
#
# --- dados reais: quem le' e' o contentproc, nao o laco de UI ------------
#
# Round 85.  Antes o laco de eventos (o mesmo que compoe e commita) abria
# /dev/th, /dev/rtc, /dev/battery, /dev/power e /data/notas: cada open/read
# e' um syscall que BLOQUEIA no Dis e um I2C pode esperar (teto de 60 ms
# por transacao; 3 timeouts desativam o endereco).  Num toque que abre a
# ficha 09 isso entrava na conta do "toque" -- e um sensor ruim podia
# segurar a UI por segundos.  Agora o contentproc (kproc separado) le' e
# manda UM `ref Dados'; o laco so' copia e arma a repintura.
#
Dados: adt {
	battok:	int;
	battmv:	int;
	battma:	int;
	battpct: int;
	battrem: int;
	battfull: int;
	battdes: int;
	battemp: int;
	battflags: int;
	battst:	string;
	ambt:	string;
	ambc:	string;
	prof:	string;
	uptimems: int;
	mem:	string;		# "266/1182 KB" (ficha 06)
	mb:	string;		# "3 MB" (painel 06, estavel)
	note:	string;		# primeira linha da ultima nota
	notes:	string;		# "3 notas"
	n:	int;		# arquivos em /data/notas
	timens:	int;		# ms da leitura
};

# primeira linha de um arquivo de /data/notas (o readfile() para no \n)
noteline(path: string): string
{
	s := readfile(path);
	if(s == nil)
		return "";
	return s;
}

# Le' /data/notas: quantos arquivos e o texto do ultimo (nome maior).
# Nomes de nota sao numericos ("1", "2", ...): a ordem lexicografica nao
# e' a numerica, mas o maior NOME e' sempre a ultima nota criada porque
# notesave() usa mdn+1 e nunca reaproveita numero.
notesread(d: ref Dados)
{
	fd := sys->open("/data/notas", Sys->OREAD);
	if(fd == nil){
		d.n = 0;
		d.note = nil;
		d.notes = nil;
		return;
	}
	last := "";
	n := 0;
	for(;;){
		(nd, dirs) := sys->dirread(fd);
		if(nd <= 0)
			break;
		for(i := 0; i < nd; i++){
			if(dirs[i].name == nil)
				continue;
			n++;
			if(len last == 0 || len dirs[i].name > len last ||
			   (len dirs[i].name == len last && dirs[i].name > last))
				last = dirs[i].name;
		}
	}
	fd = nil;
	d.n = n;
	if(last != "")
		d.note = noteline("/data/notas/" + last);
	if(n == 1)
		d.notes = "1 nota";
	else if(n > 1)
		d.notes = sys->sprint("%d notas", n);
	else
		d.notes = "nenhuma nota";
}

# Um lote de leituras (roda no contentproc).
dataread(st: ref State): ref Dados
{
	d := ref Dados;
	d.timens = nowms();

	b := readfile("/dev/battery");
	if(b != nil && parsebattery(b, d))
		d.battok = 1;
	else{
		d.battok = 0;
		d.battst = "absent";
	}

	if(st.sub & SubAmb){
		t := readfile("/dev/th");
		if(t != nil)
			d.ambt = t;
		r := readfile("/dev/rtc");
		if(r != nil)
			d.ambc = r;
	}
	p := readfile("/dev/power");
	if(p != nil){
		q := kvstr(p, "profile");
		if(q != nil)
			d.prof = q;
		d.uptimems = kvint(p, "uptime", 0);
	}
	d.mem = memstr();
	d.mb = memmb();
	notesread(d);
	return d;
}

#
# Aplica o lote no laco unico: copia os campos, recalcula o retrato dos
# paineis (strings) e arma SO' a regiao que mudou.  Nada de leitura aqui.
#
applydados(st: ref State, d: ref Dados)
{
	st.mdlast = nowms();
	if(d.battok){
		st.battok = 1;
		st.battmv = d.battmv;
		st.battma = d.battma;
		st.battpct = d.battpct;
		st.battrem = d.battrem;
		st.battfull = d.battfull;
		st.battdes = d.battdes;
		st.battemp = d.battemp;
		st.battflags = d.battflags;
		st.battst = d.battst;
	}else{
		st.battok = 0;
		st.battst = "absent";
	}
	if(d.ambt != nil)
		st.ambt = d.ambt;
	if(d.ambc != nil)
		st.ambc = d.ambc;
	if(d.prof != nil)
		st.prof = d.prof;
	if(d.uptimems > 0)
		st.uptimems = d.uptimems;
	st.mdmem = d.mem;
	st.mdmb = d.mb;

	# painel 01: temperatura/umidade (SHT40), data (hora de parede) e
	# uptime.  Sem minutos: o relogio vivo e' o da REGUA (round 85); o
	# painel muda quando o DADO muda (dia, hora, temperatura).
	temp := "-";
	hum := "-";
	if(st.ambt != nil){
		f := fields(st.ambt);
		if(len f >= 1)
			temp = celsius(f[0]) + " °C";
		if(len f >= 2)
			hum = f[1] + " %UR";
	}
	st.mdtemp = temp;
	st.mdhum = hum;
	st.mduptime = upped(d.uptimems);
	st.mdupcoarse = upcoarse(d.uptimems);
	oldn := st.mdn;
	oldnote := st.mdnote;
	st.mdnote = d.note;
	st.mdnotes = d.notes;
	st.mdn = d.n;
	st.mdclock = st.clkstr;
	st.mddate = st.clkdate;

	# A assinatura e' SO' do que as superficies mostram: o relogio vivo e'
	# o da regua, entao o minuto NAO repinta a mesa (o painel 01 usa a
	# data); a ficha 09 entra com os campos do gauge e o perfil.
	#
	# A assinatura e' SO' do que a tela mostra E e' estavel:
	#   - datas/temperatura/uptime grosso (mudam por dia/hora);
	#   - a contagem de notas (muda quando o usuario grava);
	#   - o gauge e o perfil (ficha 09).
	# Fora dela: o POOL em MB (muda a cada lote de 10 s -- medido: o
	# painel 06 repintava a mesa a cada 10 s por causa dele) e o relogio
	# (o vivo e' o da regua).  O painel 02 (log) e' o retrato do ultimo
	# repaint: dado real, sem streaming na mesa.
	sig := sys->sprint("%s|%s|%s|%s|%d|%s|%d|%d|%d|%s|%s",
		st.mddate, st.mdtemp, st.mdhum, st.mdupcoarse,
		st.mdn, st.mdnotes,
		st.battpct, st.battma, st.battrem,
		st.battst, st.prof);
	changed := sig != st.mdsig;
	st.mdsig = sig;

	if(isamb(st) && changed)
		arm(st, Pamb);
	if(isnotes(st) && (d.n != oldn || d.note != oldnote))
		arm(st, Pnotes);
	if(isenergy(st) && changed && nowms() - st.lastenergy >= WinEnergy)
		arm(st, Penergy);
	if(st.view == ViewMesa && changed)
		arm(st, Pmesa);
	if(st.battok && abs(st.battpct - st.battdrawn) >= 5)
		arm(st, Pbatt);
}

# Uptime PRECISO ("45s"/"12min"/"1h02"): e' o da ficha 01/06, que repinta
# por decisao (abrir/tocar), nao por lote.
upped(ms: int): string
{
	s := ms / 1000;
	if(s >= 3600)
		return sys->sprint("%dh%.2d", s/3600, (s/60)%60);
	if(s >= 60)
		return sys->sprint("%dmin", s/60);
	return sys->sprint("%ds", s);
}

# Uptime GROSSO ("agora"/"3h"): o dos PAINEIS da mesa.  Com os segundos, o
# lote de 10 s mudava a string e a mesa repintava a cada 10 s -- era o
# "monte de refreshes" de novo, agora com dado real.
upcoarse(ms: int): string
{
	s := ms / 1000;
	if(s < 3600)
		return "agora";
	return sys->sprint("%dh", s/3600);
}

# /dev/memory: "cursize maxsize ..." -> os dois textos do pool principal.
#   memstr  "cur/max KB"  (ficha 06: o numero exato, repintada a pedido)
#   memmb   "N MB"        (painel 06: inteiro -- muda a cada ~20 min, nao
#                          a cada lote de 10 s)
memstr(): string
{
	s := readfile("/dev/memory");
	if(s == nil)
		return "-";
	f := fields(s);
	if(len f < 2)
		return "-";
	cur := atoi(f[0]);
	max := atoi(f[1]);
	if(max <= 0)
		return "-";
	return sys->sprint("%d/%d KB", (cur+512)/1024, (max+512)/1024);
}

memmb(): string
{
	s := readfile("/dev/memory");
	if(s == nil)
		return "-";
	f := fields(s);
	if(len f < 2)
		return "-";
	cur := atoi(f[0]);
	max := atoi(f[1]);
	if(max <= 0)
		return "-";
	cur = (cur + 512)/1024;
	if(cur < 1)
		cur = 1;
	return sys->sprint("%d MB", cur);
}

contentproc(st: ref State)
{
	n := 0;
	sub := 0;
	lastamb := 0;
	lastbig := 0;
	for(;;){
		# drena a assinatura (nao bloqueia: o laco manda UMA quando a
		# ficha visivel muda) e o pedido de leitura imediata (abrir a
		# ficha 09 pede o dado de agora sem bloquear o toque)
		imediato := 0;
		alt {
		m := <-st.subch =>
			sub = m;
		* =>
			;
		}
		alt {
		<-st.wakech =>
			imediato = 1;
		* =>
			;
		}
		sys->sleep(2000);
		n++;
		# relogio: /dev/time de 10 em 10 s (o commit so' quando o
		# MINUTO vira); o texto do relogio fica no st.clkstr
		if((n % 5) == 0){
			c := nowclock();
			if(c != st.clkstr)
				st.evch <-= Evento(EvClock, -1, RegClock, 1);
		}
		#
		# Fontes de leitura (round 85): tudo o que abre /dev ou /data
		# acontece AQUI.  O laco de UI so' recebe o `ref Dados'.
		#   a) 10 s: /dev/th + /dev/rtc + bateria + power -- com a ficha
		#      01, a ficha 09 ou a mesa na tela;
		#   b) 30 s: /dev/memory + /data/notas (tambem fora da mesa: o
		#      /mnt/mesa/status le' o mesmo retrato);
		#   c) imediato: o toque pediu (abrir a energia).
		if(imediato ||
		   ((n % 5) == 0 && (sub & (SubAmb|SubEnergy)) != 0 &&
		    nowms() - lastamb >= 8000)){
			lastamb = nowms();
			d := dataread(st);
			alt {
			st.datach <-= d =>
				;
			* =>
				;
			}
		}
		if((sub & SubEnergy) != 0)
			st.evch <-= Evento(EvSample, EnergyWs, 0, 1);
		if((n % 15) == 0 && nowms() - lastbig >= 25000){
			lastbig = nowms();
			d := dataread(st);
			alt {
			st.datach <-= d =>
				;
			* =>
				;
			}
			# amostra do grafico da ficha 09 (fora da ficha, de vez
			# em quando, para o grafico ter historia)
			if(!(sub & SubEnergy))
				st.evch <-= Evento(EvSample, -1, 0, 1);
		}
	}
}

# tick de 200 ms do throttle (canal de 1 slot: se o laco principal estiver
# ocupado o tick se perde e o proximo vem -- nao ha' fila)
tickerproc(st: ref State)
{
	for(;;){
		sys->sleep(TickMs);
		alt {
		st.tickch <-= 1 =>
			;
		* =>
			;
		}
	}
}

#
# --- estado ---------------------------------------------------------------
#

nowms(): int
{
	if(sys == nil)
		return 0;
	return sys->millisec();
}

isvisible(n: int): int
{
	return n == 0 || n == 1 || n == 2 || n == 5;
}

focusorder: array of int;

focusslot(n: int): int
{
	focusorder = array[] of {0, 1, 2, 5};
	for(i := 0; i < len focusorder; i++)
		if(focusorder[i] == n)
			return i;
	return -1;
}

clamp(v, lo, hi: int): int
{
	if(v < lo)
		return lo;
	if(v > hi)
		return hi;
	return v;
}

scrollmax(st: ref State): int
{
	if(st.view != ViewFicha || st.ws != 1)
		return 0;
	if(st.logn <= LogLines)
		return 0;
	return st.logn - LogLines;
}

setscroll(st: ref State, n: int)
{
	old := st.scroll[st.ws];
	n = clamp(n, 0, scrollmax(st));
	st.scroll[st.ws] = n;
	if(n != old)
		sys->print("mesa: log rolagem %d/%d\n", n, scrollmax(st));
}

openws(st: ref State, n: int)
{
	if(n < 0 || n >= Nslot)
		return;
	if(isvisible(n))
		st.mesafocus = n;
	st.view = ViewFicha;
	st.ws = n;
	subscribe(st);
	# Sem `fullnext': quem decide o regime e' o diff do commit (tinta e
	# < 40% -> parcial; qualquer cinza no destino -> grey full).  Antes
	# toda troca de ficha virava grey full (1,42 s no silicio) mesmo
	# quando so' texto mudava -- ver docs/port-plan.md §77.
	if(n == 5){
		# SISTEMA: o toggle segue o global do kernel (alguem pode
		# ter mexido por /dev/buttonsctl).
		st.sound = kernelgetsound();
	}
	if(n == EnergyWs){
		# ENERGIA (round 85): o lote de leitura roda a cada 10 s com a
		# mesa/ficha na tela, entao o dado que a ficha pinta ao abrir tem
		# no maximo ~10 s.  Armar o throttle AGORA evita o segundo
		# refresh logo depois de abrir (o relato "2 refreshes por toque").
		st.lastenergy = nowms();
	}
	sys->print("mesa: ficha %s %s\n", wsid(n), wsname(st, n));
}

closeficha(st: ref State)
{
	if(st.view != ViewFicha)
		return;
	st.view = ViewMesa;
	subscribe(st);
	st.focus = st.mesafocus;
	if(!isvisible(st.focus))
		st.focus = 0;
	# idem openws(): o diff decide (a volta para a mesa tem faixas cinza
	# nos cartoes, entao o proprio diff escolhe o grey full)
	sys->print("mesa: mesa (foco %s)\n", wsid(st.focus));
}

navws(st: ref State, dir: int): int
{
	if(st.view == ViewMesa){
		slot := focusslot(st.focus);
		if(slot < 0)
			slot = 0;
		nslot := clamp(slot + dir, 0, len focusorder - 1);
		if(nslot == slot)
			return 0;
		st.focus = focusorder[nslot];
		sys->print("mesa: foco %s %s\n", wsid(st.focus), wsname(st, st.focus));
		return 1;
	}
	n := clamp(st.ws + dir, 0, Ntab - 1);
	if(n == st.ws)
		return 0;
	openws(st, n);
	return 1;
}

#
# --- teclado virtual (ficha 03) -------------------------------------------
#
# O teclado nao e' um overlay: e' o estado de edicao da ficha 03.  O
# campo de 32 px fica no topo do palco (36..68) e a grade de 10x4 teclas
# de 38x32 ocupa 72..200, logo acima do carimbo -- o palco inteiro, sem
# cobrir a ficha nem a lombada (o design-language §4.9 so' deixa a gaveta
# de 40 px cobrir carimbo+lombada; um teclado de alvos de 32 px nao cabe
# ali, entao o vl-notas -- teclado dentro do corpo -- e' a referencia).
#
# Injecao: a tecla escreve UMA runa em /dev/kbdin; o devcons faz
# kbdputc(kbdq, runa) e a runa volta pelo /dev/keyboard (o mesmo kbdq do
# UART).  Quem aplica no campo e' kbdapply(), chamado pelo loop principal.
# Assim o dedo, o UART e o teste sintetico entram pelo mesmo caminho.
#

isnotes(st: ref State): int
{
	return st.view == ViewFicha && st.ws == 2;
}

kbdreader(fd: ref Sys->FD, ch: chan of int)
{
	buf := array[64] of byte;
	acc := array[300] of byte;
	accn := 0;
	for(;;){
		n := sys->read(fd, buf, len buf);
		if(n <= 0)
			break;
		for(i := 0; i < n; i++)
			acc[accn++] = buf[i];
		# decodifica as runas completas (Limbo: string e' de runas;
		# aqui o acumulador e' array de byte, entao o UTF-8 e' manual)
		x := 0;
		while(x < accn){
			(r, l) := utf8byte(acc, x, accn);
			if(l == 0)
				break;
			x += l;
			if(r >= 0)
				ch <-= r;
		}
		if(x > 0){
			for(i := 0; i < accn-x; i++)
				acc[i] = acc[x+i];
			accn -= x;
		}
		if(accn >= len acc)	# nunca: protege contra sequencia quebrada
			accn = 0;
	}
}

# runa em a[i] (array de byte): (runa, bytes).  (0,0) = faltam bytes;
# sequencia invalida devolve (-1, 1) para o chamador descartar 1 byte.
utf8byte(a: array of byte, i: int, n: int): (int, int)
{
	c := int a[i];
	if(c < 16r80)
		return (c, 1);
	need := 0;
	r := 0;
	if((c & 16rE0) == 16rC0){
		need = 2;
		r = c & 16r1F;
	}else if((c & 16rF0) == 16rE0){
		need = 3;
		r = c & 16r0F;
	}else if((c & 16rF8) == 16rF0){
		need = 4;
		r = c & 16r07;
	}else
		return (-1, 1);
	if(n-i < need)
		return (0, 0);
	for(k := 1; k < need; k++){
		b := int a[i+k];
		if((b & 16rC0) != 16r80)
			return (-1, 1);
		r = (r << 6) | (b & 16r3F);
	}
	return (r, need);
}

# tira a ultima runa (para o del); o string e' de runas, entao e' so'
# cortar um caractere
noteback(s: string): string
{
	if(len s == 0)
		return s;
	return s[0:len s-1];
}

# o campo so' aceita texto com o teclado aberto (R18: sem teclado nao ha'
# cursor); qualquer outra runa e' ignorada.
kbdapply(st: ref State, r: int)
{
	st.kbd0 = nowms();	# TapTrace: the rune reached Mesa
	# O terminal aceita a runa com o teclado virtual fechado tambem: no
	# UART (o mesmo kbdq) a pessoa digita olhando a saida, sem abrir a
	# grade -- o campo de 32 px continua mostrando o comando.  Na ficha
	# 03 o campo so' existe com o teclado aberto (R18), como antes.
	if(isterm(st)){
		termkey(st, r);
		return;
	}
	if(!isnotes(st) || !st.keyboard)
		return;
	case r {
	8 =>
		if(st.noten > 0){
			st.note = noteback(st.note);
			st.noten--;
			st.kbdmark = -1;
			redrawnotefield(st);
		}
	10 =>
		# retorno: grava a nota em /data/notas/N (round 85).  O create
		# e' um registro no log do #P (nao ha' append em arquivo que ja'
		# existe: o #P nao tem truncate); o nome e' o proximo numero.
		if(st.noten > 0 && notesave(st)){
			# fecha o teclado: o retorno CONFIRMA a nota, e a lista
			# de /data/notas volta ao palco (o texto novo aparece)
			kbdset(st, 0, "nota gravada");
			redraw(st, "nota");
		}
	* =>
		if(st.noten < KbMax){
			st.note += runestr(r);
			st.noten++;
			redrawnotefield(st);
		}
	}
}

#
# Grava o texto do campo numa nota nova (round 85).  Devolve 1 se gravou.
# O nome e' mdn+1: as notas sao numericas e nunca ha' reaproveitamento, o
# que mantem "a ultima" = o maior nome.  Falha (particao somente leitura)
# deixa o texto no campo -- nada se perde.
#
notesave(st: ref State): int
{
	b := array of byte st.note;
	for(k := 1; k <= 20; k++){
		name := sys->sprint("/data/notas/%d", st.mdn + k);
		# 8r666 (octal!): em Limbo um literal com 0 na frente e decimal
		fd := sys->create(name, Sys->OWRITE, 8r666);
		if(fd == nil)
			continue;
		if(sys->write(fd, b, len b) != len b){
			sys->print("mesa: nota: escrita em %s falhou\n", name);
			return 0;
		}
		fd = nil;
		sys->print("mesa: nota gravada em %s (%d bytes)\n", name, len b);
		st.note = "";
		st.noten = 0;
		st.kbdmark = -1;
		# pede um retrato novo (a lista muda)
		alt {
		st.wakech <-= 1 =>
			;
		* =>
			;
		}
		return 1;
	}
	sys->print("mesa: nota: sem nome livre em /data/notas\n");
	return 0;
}

# uma tecla: modo/shift sao estado local; o resto vira runa em /dev/kbdin
kbdpress(st: ref State, idx: int)
{
	r := idx / KbCols;
	c := idx % KbCols;
	(code, span) := kbdcell(st.kbdlayer, r, c);
	if(span <= 0)
		return;
	st.kbdmark = idx;
	if(code == Kshift){
		st.kbdshift = 1 - st.kbdshift;
		redraw(st, "kbd");
		return;
	}
	if(code == Kmode){
		st.kbdlayer = 1 - st.kbdlayer;
		redraw(st, "kbd");
		return;
	}
	if(st.kbdlayer == 0 && st.kbdshift && code >= 'a' && code <= 'z')
		code -= 32;
	kbdinject(st, code);
}

kbdinject(st: ref State, code: int)
{
	if(st.kbdfd == nil){
		sys->print("kbd: /dev/kbdin ausente; tecla %d perdida\n", code);
		redraw(st, "kbd");
		return;
	}
	b := array of byte runestr(code);
	if(sys->write(st.kbdfd, b, len b) < 0){
		sys->print("kbd: write /dev/kbdin: %r\n");
		redraw(st, "kbd");
	}
	# o campo e' atualizado quando a runa volta pelo /dev/keyboard
}

# abre/fecha o teclado.  Abrir leva a' ficha 03 (o campo): o teclado sem
# campo em foco nao teria onde escrever.
kbdset(st: ref State, on: int, why: string)
{
	if(on == st.keyboard)
		return;
	st.keyboard = on;
	if(on && !isnotes(st) && !isterm(st))
		openws(st, 2);
	onoff := "off";
	if(on)
		onoff = "on";
	sys->print("kbd: %s -> teclado %s\n", why, onoff);
	redraw(st, "kbd");
}

kbdgestproc(st: ref State)
{
	for(;;){
		sys->sleep(KbTickMs);
		st.gestch <-= 0;
	}
}

kbdgest(st: ref State)
{
	if(!st.gest || st.gestfired || !st.b5 || !st.b6)
		return;
	if(nowms() - st.gestt0 < KbHoldMs)
		return;
	st.gestfired = 1;
	kbdset(st, 1 - st.keyboard, "gesto 4s");
}

# layout: 10 colunas.  Devolve (codigo, span) da tecla que COMECA em c;
# span 0 = celula coberta por uma tecla larga (espaco, modo, del, retorno).
kbdcell(layer: int, r: int, c: int): (int, int)
{
	if(layer == 0){
		case r {
		0 =>
			# q w e r t y u i o p (nao sao contiguas em ASCII)
			case c {
			0 => return ('q', 1);
			1 => return ('w', 1);
			2 => return ('e', 1);
			3 => return ('r', 1);
			4 => return ('t', 1);
			5 => return ('y', 1);
			6 => return ('u', 1);
			7 => return ('i', 1);
			8 => return ('o', 1);
			9 => return ('p', 1);
			}
		1 =>
			# a s d f g h j k l ç
			case c {
			0 => return ('a', 1);
			1 => return ('s', 1);
			2 => return ('d', 1);
			3 => return ('f', 1);
			4 => return ('g', 1);
			5 => return ('h', 1);
			6 => return ('j', 1);
			7 => return ('k', 1);
			8 => return ('l', 1);
			9 => return (16rE7, 1);
			}
		2 =>
			case c {
			0 => return (Kshift, 1);
			1 => return ('z', 1);
			2 => return ('x', 1);
			3 => return ('c', 1);
			4 => return ('v', 1);
			5 => return ('b', 1);
			6 => return ('n', 1);
			7 => return ('m', 1);
			8 => return (Kdel, 2);
			}
		3 =>
			case c {
			0 => return (Kmode, 2);
			2 => return (Kspace, 5);
			7 => return ('.', 1);
			8 => return (Kenter, 2);
			}
		}
	}else{
		case r {
		0 =>
			if(c >= 0 && c < 10)
				return ('1' + c, 1);
		1 =>
			case c {
			0 => return ('-', 1);
			1 => return ('/', 1);
			2 => return (':', 1);
			3 => return (';', 1);
			4 => return ('(', 1);
			5 => return (')', 1);
			6 => return ('@', 1);
			7 => return ('"', 1);
			8 => return ('\'', 1);
			9 => return ('.', 1);
			}
		2 =>
			case c {
			0 => return (16rE1, 1);	# á
			1 => return (16rE9, 1);	# é
			2 => return (16rED, 1);	# í
			3 => return (16rF3, 1);	# ó
			4 => return (16rFA, 1);	# ú
			5 => return (16rE3, 1);	# ã
			6 => return (16rF5, 1);	# õ
			7 => return (16rE7, 1);	# ç
			8 => return (',', 1);
			9 => return ('!', 1);
			}
		3 =>
			case c {
			0 => return (Kmode, 2);
			2 => return (Kspace, 5);
			7 => return (Kdel, 1);
			8 => return (Kenter, 2);
			}
		}
	}
	return (0, 0);
}

kbdkeyrect(r: int, c: int, span: int): Rect
{
	x := KbX + c*KbKeyW;
	y := KbY + r*KbKeyH;
	return Rect((x, y), (x + span*KbKeyW, y + KbKeyH));
}

#
# --- ficha 08 (terminal) --------------------------------------------------
#
# A ficha 08 executa comandos com o sh completo do Inferno e mostra a
# saida na propria ficha.  O caminho (ver docs/port-plan.md §77):
#
#   Enter -> sh -c '{cmd} < /dev/null > /mnt/mesa/term >[2] /mnt/mesa/term'
#
# /mnt/mesa/term e' um file2chan servido pela Mesa: o sh abre o arquivo,
# escreve fd 1 e fd 2 nele e a Mesa recebe os bytes no laco principal.
# Nada de /tmp (o FS e' somente leitura) e nada de pipe(2) -- o kernel
# nao tinha o device #| ate' este round (§77.2).  O `{...}' faz a
# redirecao valer para todos os comandos da linha (inclusive `;' e `|').
#
# Estados, sem ambiguidade (design §4.10):
#   campo 1 px + saida        = teclado fechado; digitar no UART tambem
#                               cai no campo (Enter executa)
#   campo 2 px + caret + grade = teclado virtual aberto; a grade ocupa o
#                               lugar da saida (nunca overlay)
#   carimbo "· rodando"       = um comando esta' em curso
#   ↑/↓ (32x32)               = historico (16 comandos), sempre visiveis
#

isterm(st: ref State): int
{
	return st.view == ViewFicha && st.ws == TermWs;
}

termprompt(st: ref State): string
{
	return "› ";
}

# redraw da saida em curso: sem isso um `cat` longo so' apareceria no fim
termticker(st: ref State)
{
	for(;;){
		sys->sleep(2000);
		st.ttick <-= 1;
	}
}

# uma linha da saida (pode virar varias: quebra pela largura do mono)
termline(st: ref State, s: string)
{
	if(len s > 400)
		s = s[0:400];
	for(;;){
		part := s;
		if(st.fmono != nil && len s > 0 && st.fmono.width(s) > TermWidth){
			n := len s;
			while(n > 1 && st.fmono.width(s[0:n]) > TermWidth)
				n--;
			part = s[0:n];
			s = s[n:];
		}else
			s = "";
		termring(st, part);
		if(len s == 0)
			break;
	}
}

termring(st: ref State, s: string)
{
	if(st.tn < TermMax){
		st.tlines[(st.thead + st.tn) % TermMax] = s;
		st.tn++;
	}else{
		st.tlines[st.thead] = s;
		st.thead = (st.thead + 1) % TermMax;
	}
	st.scroll[TermWs] = 0;		# a saida segue a cauda
}

termat(st: ref State, i: int): string
{
	if(i < 0 || i >= st.tn)
		return "";
	return st.tlines[(st.thead + i) % TermMax];
}

# bytes do sh (string ja' decodificada do UTF-8 pelo cvtac do VM):
# acumula e entrega so' a linha completa.
termout(st: ref State, s: string)
{
	st.tpart += s;
	for(;;){
		i := indexof(st.tpart, '\n');
		if(i < 0)
			break;
		line := st.tpart[0:i];
		st.tpart = st.tpart[i+1:];
		if(len line > 0 && line[len line-1] == '\r')
			line = line[0:len line-1];
		termline(st, line);
	}
	if(len st.tpart > 2000)
		st.tpart = st.tpart[len st.tpart-2000:];
	st.tdirty = 1;
	# o throttle junta a saida do comando numa janela so' (1 refresh por
	# janela, com o texto mais novo): o sh imprime rapido e sem isso cada
	# linha virava uma imagem
	if(isterm(st))
		arm(st, Pterm);
}

termdone(st: ref State)
{
	if(st.tpart != ""){
		termline(st, st.tpart);
		st.tpart = "";
	}
	st.tbusy = 0;
	st.tdirty = 0;
	if(isterm(st))
		arm(st, Pterm);
}

histadd(st: ref State, cmd: string)
{
	if(st.thn > 0 && st.thist[(st.thn-1) % TermHist] == cmd)
		return;
	st.thist[st.thn % TermHist] = cmd;
	st.thn++;
}

# dir -1 = ↑ (mais antigo), +1 = ↓ (mais novo).  thpos 0 = linha nova.
histnav(st: ref State, dir: int)
{
	if(dir < 0){
		if(st.thpos < st.thn && st.thpos < TermHist)
			st.thpos++;
	}else if(st.thpos > 0)
		st.thpos--;
	if(st.thpos == 0){
		st.tin = "";
		st.tinn = 0;
	}else{
		st.tin = st.thist[(st.thn - st.thpos) % TermHist];
		st.tinn = len st.tin;
	}
	sys->print("term: historico %d/%d: %s\n", st.thpos, st.thn, st.tin);
}

# uma runa no campo do terminal (UART e teclado virtual caem aqui)
termkey(st: ref State, r: int)
{
	case r {
	8 or 127 =>
		if(st.tinn > 0){
			st.tin = noteback(st.tin);
			st.tinn--;
			st.thpos = 0;
			redrawtermfield(st);
		}
	10 =>
		termstart(st, st.tin);
	* =>
		if(r < 32 || st.tinn >= TermCmdMax)
			return;
		st.tin += runestr(r);
		st.tinn++;
		st.thpos = 0;
		redrawtermfield(st);
	}
}

# executa cmd na ficha 08.  Chamado pelo Enter (laco principal) e pelo
# `term' do /mnt/mesa/ctl (termctlsrv).
termstart(st: ref State, cmd: string)
{
	cmd = trim(cmd);
	if(cmd == "")
		return;
	if(st.tbusy){
		termline(st, "… ocupado: aguarde o comando atual");
		if(isterm(st))
			redraw(st, "term");
		return;
	}
	histadd(st, cmd);
	termline(st, termprompt(st) + cmd);
	st.tin = "";
	st.tinn = 0;
	st.thpos = 0;
	st.tbusy = 1;
	st.tdirty = 0;
	st.keyboard = 0;	# retorno fecha o teclado: a saida aparece
	st.scroll[TermWs] = 0;
	sys->print("term: exec %s\n", cmd);
	spawn termexec(cmd, st.termch, st.shch);
	if(isterm(st))
		redraw(st, "term");
}

# Prog separado: carrega /dis/sh.dis, roda o comando e avisa o fim.  A
# saida (fd 1 e fd 2) vai para o file2chan; a Mesa nao ve' o processo.
termexec(cmd: string, ch: chan of string, done: chan of int)
{
	line := "{" + cmd + "} < /dev/null > " + TermPath + " >[2] " + TermPath;
	sh := load Sh Sh->PATH;
	if(sh == nil){
		ch <-= "mesa: nao carrega " + Sh->PATH + "\n";
		done <-= 1;
		return;
	}
	err := "";
	{
		s := sh->system(nil, line);
		if(s != nil)
			err = s;
	} exception e {
	"fail:*" =>
		err = e;
	}
	if(err != "")
		ch <-= err + "\n";
	done <-= 1;
}

# servidor do /mnt/mesa/term (thread proprio, como o ctlserver): cada
# write do sh vira uma linha no anel; a resposta so' sai depois que o
# laco recebeu os bytes (o sh nao termina antes da ultima linha entrar).
termserver(fio: ref Sys->FileIO, ch: chan of string)
{
	for(;;){
		alt {
		(off, d, fid, rc) := <-fio.write =>
			if(rc != nil){
				if(d != nil && len d > 0)
					ch <-= string d[0:];
				rc <-= (len d, nil);
			}
		(off, cnt, fid, rc) := <-fio.read =>
			# arquivo de escrita: a leitura devolve EOF (o tamanho e'
			# 0; devolver o anel faria o `cat' do proprio terminal
			# entrar em laco, como o ctl do §77 do log)
			if(rc != nil)
				rc <-= (array[0] of byte, nil);
		}
	}
}

# --- desenho da ficha 08 -------------------------------------------------
#
# O CAMPO do terminal, isolado (round 85).  Digitar uma tecla muda so' o
# campo: repinta-lo sozinho custa ~5 draws em vez dos ~30 do corpo
# inteiro, e o commit fica em 304x32 (era 400x184).  O `redraw("term")`
# continua para o que muda a saida (o sh imprimindo).
#
termfieldrect(): Rect
{
	return Rect((TFieldX, TFieldY), (TFieldX+TFieldW, TFieldY+TFieldH));
}

drawtermfield(st: ref State)
{
	# campo de comando: 1 px parado, 2 px com o teclado aberto (o mesmo
	# "foco" da ficha 03)
	fr := termfieldrect();
	st.frame.draw(fr, st.paper, nil, (0, 0));
	if(st.keyboard)
		st.frame.border(fr, 2, st.black, (0, 0));
	else
		st.frame.border(fr, 1, st.black, (0, 0));

	# o chevron do prompt e' desenhado (design: controle nao depende de
	# glifo); o "›" da linha de comando na saida e' texto
	cx := fr.min.x + 9;
	cy := fr.min.y + 16;
	st.frame.line(Point(cx, cy-5), Point(cx+4, cy),
		Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
	st.frame.line(Point(cx+4, cy), Point(cx, cy+5),
		Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));

	tx := fr.min.x + 20;
	tw := fr.max.x - 4 - tx;
	cx2 := tx;
	if(st.tinn == 0){
		# o caret fica em tx; o placeholder comeca depois dele
		text(st, Point(tx+10, fr.min.y+9), st.black, st.f13, "digite um comando");
	}else{
		vis := kbdtail(st.f19, st.tin, tw);
		text(st, Point(tx, fr.min.y+6), st.black, st.f19, vis);
		if(st.f19 != nil)
			cx2 = tx + st.f19.width(vis);
	}
	# caret estatico (2x16): o campo e' sempre o foco de texto da ficha
	if(cx2 > fr.max.x-6)
		cx2 = fr.max.x-6;
	st.frame.draw(Rect((cx2, fr.min.y+8), (cx2+2, fr.min.y+24)),
		st.black, nil, (0, 0));
}

# TapTrace (baseline probe): the key latency the delivery image keeps
# quiet.  kbd0 is stamped in kbdapply() (the rune reached Mesa); tdown is
# the finger, so `dedo' includes the touch round trip and `campo' is the
# Mesa apply+draw.  The epd line that follows closes the panel half.
keyreport(st: ref State, where: string)
{
	dedo, total: int;

	if(!TapTrace || st.kbd0 <= 0)
		return;
	dedo = -1;
	total = -1;
	if(st.tdown > 0 && st.kbd0 >= st.tdown){
		dedo = st.kbd0 - st.tdown;
		if(dedo <= 5000)
			total = nowms() - st.tdown;
	}
	sys->print("mesa: tecla %s dedo=%d campo=%d total=%dms\n",
		where, dedo, nowms() - st.kbd0, total);
	st.kbd0 = 0;
}

redrawtermfield(st: ref State)
{
	r := termfieldrect();
	st.frame.draw(r, st.paper, nil, (0, 0));
	drawtermfield(st);
	commitrect(st, r, "term");
	keyreport(st, "term");
}

drawterminal(st: ref State, r: Rect, ws: ref Workspace)
{
	drawtermfield(st);

	drawhist(st, Rect((THistX, TFieldY), (THistX+THistW, TFieldY+TFieldH)), -1);
	x2 := THistX + THistW + THistGap;
	drawhist(st, Rect((x2, TFieldY), (x2+THistW, TFieldY+TFieldH)), 1);

	st.frame.line(Point(8, TOutY-2), Point(8+TOutW, TOutY-2),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));

	if(st.keyboard){
		# a grade toma o lugar da saida (nunca ha' overlay)
		drawkbd(st);
		return;
	}
	if(st.tn == 0){
		# dica da saida vazia (a ficha 08 e' embutida, nao vem do YAML)
		y := TOutY + 2;
		hints := array[] of {
			"digite um comando (toque no campo)",
			"enter executa · ↑/↓ historico",
			"swipe/botoes rolam a saida",
		};
		for(i := 0; i < len hints; i++){
			text(st, Point(8, y), st.black, st.fmono, fit(st.fmono, hints[i], TOutW));
			y += 13;
		}
		return;
	}
	maxscroll := scrollmax(st);
	sc := clamp(st.scroll[TermWs], 0, maxscroll);
	st.scroll[TermWs] = sc;
	first := st.tn - TermLines - sc;
	if(first < 0)
		first = 0;
	y := TOutY;
	for(i := first; i < st.tn && y+13 <= TOutY1; i++){
		s := termat(st, i);
		text(st, Point(8, y), st.black, st.fmono, fit(st.fmono, s, TOutW));
		y += 13;
	}
}

# botao de historico de 32x32: seta desenhada (haste + 2 diagonais)
drawhist(st: ref State, r: Rect, dir: int)
{
	st.frame.draw(r, st.paper, nil, (0, 0));
	st.frame.border(r, 1, st.black, (0, 0));
	cx := r.min.x + r.dx()/2;
	cy := r.min.y + r.dy()/2;
	if(dir < 0){
		st.frame.line(Point(cx, cy+6), Point(cx, cy-6),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(cx-5, cy-1), Point(cx, cy-6),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(cx, cy-6), Point(cx+5, cy-1),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
	}else{
		st.frame.line(Point(cx, cy-6), Point(cx, cy+6),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(cx-5, cy+1), Point(cx, cy+6),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(cx, cy+6), Point(cx+5, cy+1),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
	}
}


hittarget(st: ref State, p: Point): (int, int)
{
	# A arvore (o quadrado preto da regua, 32x32) e' o "inicio": na
	# ficha ela volta para a mesa.  Antes ela caia em TgtNone (nada
	# acontecia) e o toque parecia travado -- a regra e' que TODO toque
	# tem destino definido.
	if(p.x < RulerH && p.y < RulerH)
		return (TgtTree, 0);
	# O icone da bateria na regua e' um alvo de 40x32 (o icone em si tem
	# 24x10): alvo pequeno em tinta eletronica nao se acerta.  Vale em
	# qualquer view -- e' o caminho rapido para a ficha 09 sem passar pela
	# mesa.
	if(st.cfg.battery && Rect((BatTgtX, 0), (BatTgtX+BatTgtW, RulerH)).contains(p))
		return (TgtBattery, 0);
	if(p.y >= LombadaY){
		if(st.view == ViewFicha && p.x < TabX0)
			return (TgtBack, 0);
		if(p.x >= TabX0 && p.x < TabX0 + Ntab*TabW)
			return (TgtTab, (p.x - TabX0) / TabW);
		return (TgtNone, 0);
	}
	if(st.view == ViewMesa){
		for(i := 0; i < len focusorder; i++){
			k := focusorder[i];
			r := panelrect(k);
			if(r.contains(p))
				return (TgtPanel, k);
		}
		return (TgtNone, 0);
	}
	if(st.view == ViewFicha && st.ws == EnergyWs && p.y >= ProfY && p.y < ProfY+ProfBtnH){
		for(i := 0; i < 3; i++)
			if(profbtnrect(i).contains(p))
				return (TgtProfile, i);
	}
	if(p.y < StageY1){
		# ficha 08 (terminal): campo 304x32, botoes ↑/↓ de 32x32 e o
		# resto (a saida) e' o alvo que abre o teclado -- todos os
		# alvos >= 32 px do design.
		if(isterm(st)){
			if(Rect((TFieldX, TFieldY), (TFieldX+TFieldW, TFieldY+TFieldH)).contains(p))
				return (TgtTermField, 0);
			if(Rect((THistX, TFieldY), (THistX+THistW, TFieldY+TFieldH)).contains(p))
				return (TgtTermUp, 0);
			x2 := THistX + THistW + THistGap;
			if(Rect((x2, TFieldY), (x2+THistW, TFieldY+TFieldH)).contains(p))
				return (TgtTermDown, 0);
			# com o teclado aberto a grade ocupa o lugar da saida:
			# as teclas de 38x32 sao o alvo (o downi e' r*KbCols+c)
			if(st.keyboard){
				for(r := 0; r < KbRows; r++)
					for(c := 0; c < KbCols; c++){
						(code, span) := kbdcell(st.kbdlayer, r, c);
						if(span > 0 && kbdkeyrect(r, c, span).contains(p))
							return (TgtKey, r*KbCols + c);
					}
				return (TgtContent, 0);
			}
			return (TgtContent, 0);
		}
		# ficha 06: cada linha de 32 px e' o alvo (alvo pleno de
		# 384 x 32 >= 32 px do design).  A linha 0 e' o som e a 3 o
		# "sobre"; as linhas 1 e 2 sao de leitura (bateria/memoria).
		if(issystem(st)){
			r := ficharect();
			if(r.contains(p))
				return (TgtRow, (p.y - r.min.y) / SysRowH);
		}
		# ficha 03: campo e teclas (alvos de 38x32; o modo/shift sao
		# estado local, mas o alvo e' a tecla inteira).
		if(isnotes(st)){
			fr := Rect((KbFieldX, KbFieldY), (KbFieldX+KbFieldW, KbFieldY+KbFieldH));
			if(fr.contains(p))
				return (TgtField, 0);
			if(st.keyboard){
				for(r := 0; r < KbRows; r++)
					for(c := 0; c < KbCols; c++){
						(code, span) := kbdcell(st.kbdlayer, r, c);
						if(span > 0 && kbdkeyrect(r, c, span).contains(p))
							return (TgtKey, r*KbCols + c);
					}
			}
		}
		return (TgtContent, 0);
	}
	return (TgtNone, 0);
}

panelrect(k: int): Rect
{
	x0 := Margin;
	y0 := RulerH + Margin;
	x1 := x0 + Col1;
	y1 := y0 + Row1;
	x2 := x1 + Gutter;
	x3 := x2 + Col2;
	y2 := y1 + Gutter;
	y3 := y2 + Row2;
	case k {
	0 => return Rect((x0, y0), (x1, y1));		# 01
	1 => return Rect((x2, y0), (x3, y1));		# 02
	2 => return Rect((x0, y2), (x1, y3));		# 03
	5 => return Rect((x2, y2), (x3, y3));		# 06
	}
	return Rect((0, 0), (0, 0));
}

handleptr(st: ref State, p: ref Pointer)
{
	if(p == nil)
		return;
	b := p.buttons & 1;
	# Log dos primeiros eventos (round 76): separa "o down chegou e a Mesa
	# pintou o ack" de "o up nunca chegou".  Depois dos 12 primeiros fica
	# silencioso.
	if(st.ptrev++ < 12)
		sys->print("mesa: ptr downb=%d b=%d %d,%d t=%dms\n",
			st.downb, b, p.xy.x, p.xy.y, nowms());
	if(b && !st.downb){
		st.downb = 1;
		st.down = p.xy;
		st.downms = p.msec;
		st.moved = 0;
		st.tdown = nowms();
		(k, i) := hittarget(st, p.xy);
		st.thit = nowms();
		st.downkind = k;
		st.downi = i;
		st.ackkind = TgtNone;
		st.kbdack = -1;
		#
		# Round 83 (P1): o DOWN NAO PEDE REFRESH.
		#
		# Antes a lombada invertia no down e commitava na hora: era o
		# primeiro dos DOIS refreshes de um toque na pestana (ack, e
		# depois a ficha).  No silicio o ack custava ~3,3 s (o wave do
		# parcial + os planos do epd) e o segundo refresh ainda esperava
		# o primeiro terminar -- o toque inteiro levava 6-8 s.
		#
		# Agora o down so' marca o alvo e o ack entra na MESMA composicao
		# do destino: a pestana de destino ja' nasce invertida na ficha
		# nova (e' o ack visual), a tecla do teclado ja' nasce invertida
		# no frame da nota, e nada e' commitado antes do up.  Um toque =
		# um compose + um refresh.
		#
		# O ack de banda fica so' para o caso "toquei onde ja' estava":
		# ali o release pinta a lombada (uma faixa), que e' o unico
		# refresh daquele toque.
		if(k == TgtTab || k == TgtBack){
			st.ackkind = k;
			st.acki = i;
		}else if(k == TgtKey){
			st.kbdack = i;
		}
		return;
	}
	if(b && st.downb){
		if(abs(p.xy.x - st.down.x) > TapPx || abs(p.xy.y - st.down.y) > TapPx)
			st.moved = 1;
		return;
	}
	if(!b && st.downb){
		st.downb = 0;
		release(st, p);
	}
}

release(st: ref State, p: ref Pointer)
{
	st.trel = nowms();
	dx := p.xy.x - st.down.x;
	dy := p.xy.y - st.down.y;
	dur := 0;
	if(p.msec >= st.downms)
		dur = p.msec - st.downms;
	ak := st.ackkind;

	# borda inferior ↑: o segundo caminho para o teclado (o primeiro e'
	# o gesto 5+6 de 4 s).  Tem precedencia sobre a pestana embaixo.
	if(st.down.y >= H - 8 && dy <= -ScrollPx){
		st.ackkind = TgtNone;
		kbdset(st, 1 - st.keyboard, "borda");
		return;
	}

	# swipe horizontal: anterior/proximo
	if(abs(dx) >= SwipePx && abs(dx) > abs(dy)){
		dir := 1;
		if(dx > 0)
			dir = -1;
		st.ackkind = TgtNone;
		if(navws(st, dir)){
			tick(st);
			redraw(st, "swipe");
			return;
		}
		sys->print("mesa: swipe horizontal no limite\n");
		return;
	}

	# swipe vertical: rolagem da ficha (log, terminal, energia)
	if(abs(dy) >= ScrollPx && abs(dy) > abs(dx)){
		st.ackkind = TgtNone;
		if(st.view == ViewFicha && (st.ws == 1 || st.ws == TermWs || st.ws == EnergyWs)){
			old := st.scroll[st.ws];
			if(dy < 0)
				setscroll(st, old - ScrollLines);
			else
				setscroll(st, old + ScrollLines);
			if(st.scroll[st.ws] != old){
				tick(st);
				redraw(st, "swipe");
				return;
			}
		}
		return;
	}

	# tap
	if(!st.moved && dur <= TapMs){
		did := 0;
		# o ack so' sobrevive quando o destino NAO muda (ver ackband)
		st.ackkind = TgtNone;
		case st.downkind {
		TgtBattery =>
			openws(st, EnergyWs);
			did = 1;
		TgtPanel =>
			openws(st, st.downi);
			did = 1;
		TgtTab =>
			openws(st, st.downi);
			did = 1;
		TgtBack =>
			closeficha(st);
			did = 1;
		TgtProfile =>
			# o kernel aplica cpu/beat/wake/quiet na hora; a ficha
			# repinta o botao ativo e o uptime
			setprofile(st, st.downi);
			did = 1;
		TgtTree =>
			# a arvore e' o "inicio": na ficha, volta para a mesa;
			# na mesa nao ha' o que pintar (e nada bloqueia)
			if(st.view == ViewFicha){
				closeficha(st);
				did = 1;
			}
		TgtContent =>
			# ficha 03: tocar o corpo abre o campo/teclado (o
			# campo de 32 px e' o alvo; o resto e' o mesmo gesto).
			# ficha 08: tocar a saida reabre o teclado (a saida
			# so' aparece com o teclado fechado).
			if(isnotes(st)){
				kbdset(st, 1, "tap no campo");
				return;
			}
			if(isterm(st)){
				if(!st.keyboard)
					kbdset(st, 1, "tap na saida");
				return;
			}
			# toque na ficha do log = reimprime o retrato do anel
			if(islog(st))
				did = 1;
		TgtField =>
			# o campo ja' esta' em foco quando o teclado esta'
			# aberto; fechado, o toque abre o teclado
			if(!st.keyboard){
				kbdset(st, 1, "tap no campo");
				return;
			}
		TgtTermField =>
			# ficha 08: o campo so' mostra o texto; o toque abre
			# o teclado (fechado) ou o mantem (já aberto)
			if(!st.keyboard){
				kbdset(st, 1, "tap no campo do terminal");
				return;
			}
		TgtTermUp =>
			histnav(st, -1);
			did = 1;
		TgtTermDown =>
			histnav(st, 1);
			did = 1;
		TgtKey =>
			# aplica a tecla; o ack (1 linha) e' apagado aqui e a
			# runa nova entra na MESMA composicao
			st.kbdack = -1;
			kbdpress(st, st.downi);
		TgtRow =>
			# ficha 06: som (linha 0) alterna o global do kernel
			# na hora; sobre (linha 2) abre a ficha 07.
			if(systemtap(st, st.downi))
				did = 1;
		}
		if(did){
			tick(st);
			statewrite(st);
			redraw(st, "tap");
			return;
		}
		# nada mudou: o toque na pestana corrente (ou no "‹ mesa" ja'
		# na mesa, ou numa linha de leitura) ganha o ack de banda -- um
		# refresh parcial da lombada, nao o compose inteiro.
		if(ak != TgtNone && !isnoopack(st, ak)){
			st.ackkind = ak;
			st.acki = st.downi;
			ackband(st);
		}
		return;
	}
	# gesto que nao virou tap nem swipe: nada a pintar (nada foi pintado
	# no down -- antes era um commit de "cancel" que o up so' apagava)
	st.ackkind = TgtNone;
	st.kbdack = -1;
	if(dur > TapMs)
		sys->print("mesa: long-press sem acao\n");
}

# 1 = o ack de banda nao faz sentido (nao ha' o que inverter)
isnoopack(st: ref State, ak: int): int
{
	if(ak == TgtTab)
		return st.downi < 0 || st.downi >= Ntab;
	if(ak == TgtBack)
		return st.view != ViewFicha;
	return 1;
}

#
# Ack de banda: quando o toque NAO muda a ficha (pestana que ja' esta'
# aberta, "< mesa" estando na mesa), a unica resposta possivel e' inverter
# a pestana no mesmo lugar.  Recompõe SO' a lombada -- nao o compose
# inteiro -- e commita so' aquela faixa: e' o unico refresh do toque.
#
ackband(st: ref State)
{
	if(st.view == ViewFicha)
		drawlombada(st, 1);
	else
		drawlombada(st, 0);
	if(st.ackkind == TgtTab)
		drawack(st);
	commitrect(st, Rect((0, LombadaY-1), (W, H)), "ack");
}

tick(st: ref State)
{
	if(!st.sound)
		return;
	fd := sys->open("/dev/buzzer", Sys->OWRITE);
	if(fd == nil)
		return;
	sys->fprint(fd, "2000 20");
}

islog(st: ref State): int
{
	return st.view == ViewFicha && st.ws == 1;
}

#
# A ficha 06 e' "SISTEMA" pelo id do YAML (buildwstab indexa por id-1, entao
# o indice 5 e' o "06").  Testar o id e nao o indice mantem a ficha certa
# mesmo se o YAML mudar de ordem.
#
issystem(st: ref State): int
{
	ws := wsat(st, st.ws);
	return st.view == ViewFicha && ws != nil && ws.id == "06";
}

#
# Acao da linha i da ficha 06 (round 83: 3 linhas -- a "bateria" saiu, o
# dado vive na ficha 09): 0 = som, 1 = memoria (so' leitura), 2 = sobre.
# Devolve 1 se o release deve commitar.
#
systemtap(st: ref State, i: int): int
{
	case i {
	0 =>
		# relê o kernel antes de alternar: o estado exibido e' o
		# estado real, mesmo se alguem mexeu por /dev/buttonsctl.
		st.sound = kernelgetsound();
		if(kernelsetsound(st, 1 - st.sound) != 0)
			return 0;
		statewrite(st);
		return 1;
	2 =>
		openws(st, 6);		# ficha 07 "sobre"
		return 1;
	}
	return 0;
}

handlebtn(st: ref State, s: string)
{
	f := fields(s);
	if(len f < 2)
		return;
	gpio := atoi(f[0]);
	ev := f[1];
	changed := 0;

	# gesto ↑+↓: 5 e 6 juntos por 4 s alternam o teclado.  O Power (4)
	# nunca entra no gesto.  Enquanto o teclado esta' aberto, ↑/↓ nao
	# navegam (o campo e' o unico foco); e o segundo botao do acorde
	# tambem nao dispara a acao, para o gesto nao rolar a ficha antes
	# de completar os 4 s.
	if(gpio == 5 || gpio == 6){
		if(ev == "down"){
			if(gpio == 5)
				st.b5 = 1;
			else
				st.b6 = 1;
			if(st.b5 && st.b6 && !st.gest){
				st.gest = 1;
				st.gestfired = 0;
				st.gestt0 = nowms();
				sys->print("kbd: ↑+↓ pressionados; 4 s alternam o teclado\n");
			}
		}else if(ev == "up"){
			if(gpio == 5)
				st.b5 = 0;
			else
				st.b6 = 0;
			if(!(st.b5 && st.b6)){
				st.gest = 0;
				st.gestfired = 0;
			}
		}
		if(st.b5 && st.b6)
			return;
		if(st.keyboard && ev != "up")
			return;
	}

	case gpio {
	4 =>
		if(ev == "down"){
			if(st.view == ViewMesa){
				openws(st, st.focus);
				changed = 1;
			}else{
				closeficha(st);
				changed = 1;
			}
		}else if(ev == "long"){
			if(st.view == ViewFicha){
				closeficha(st);
				changed = 1;
			}else
				sys->print("mesa: Power longo (indice e' fase 3)\n");
		}
	5 =>
		if(ev == "long")
			changed = scrolljump(st, 1);
		else if(ev == "down" || ev == "repeat")
			changed = scrollstep(st, -1, ev == "down");
	6 =>
		if(ev == "long")
			changed = scrolljump(st, -1);
		else if(ev == "down" || ev == "repeat")
			changed = scrollstep(st, 1, ev == "down");
	}
	if(changed)
		redraw(st, "button");
}

scrollstep(st: ref State, dir: int, fresh: int): int
{
	if(st.view == ViewMesa){
		if(dir < 0)
			return navws(st, -1);
		return navws(st, 1);
	}
	if(islog(st) || isterm(st)){
		old := st.scroll[st.ws];
		setscroll(st, old + dir*LogStep);
		if(st.scroll[st.ws] != old)
			return 1;
		if(fresh && dir < 0 && st.scroll[st.ws] >= scrollmax(st)){
			# no terminal, ↑ no fim da saida NAO fecha a ficha: o
			# campo continua o foco (so' a lombada sai)
			if(isterm(st))
				return 0;
			closeficha(st);
			return 1;
		}
		return 0;
	}
	if(fresh && dir < 0){
		closeficha(st);
		return 1;
	}
	return 0;
}

scrolljump(st: ref State, dir: int): int
{
	if(st.view == ViewMesa)
		return 0;
	if(!islog(st) && !isterm(st))
		return 0;
	old := st.scroll[st.ws];
	if(dir > 0)
		setscroll(st, scrollmax(st));
	else
		setscroll(st, 0);
	return st.scroll[st.ws] != old;
}

#
# --- entrada de log -------------------------------------------------------
#

logadd(st: ref State, s: string)
{
	st.logpart += s;
	for(;;){
		i := indexof(st.logpart, '\n');
		if(i < 0)
			break;
		line := st.logpart[0:i];
		st.logpart = st.logpart[i+1:];
		if(len line > 0 && line[len line-1] == '\r')
			line = line[0:len line-1];
		if(len line > 0)
			logline(st, line);
	}
	if(len st.logpart > 4096)
		st.logpart = st.logpart[len st.logpart-4096:];
	# A ficha 02 e' um retrato do anel no momento em que abre (ou de um
	# toque nela): auto-tail durante a leitura imprimiria a propria linha
	# "mesa: refresh ..." no /dev/log e entraria em laco.  O streaming
	# 1x/1,5 s do design fica para a rodada do log ao vivo.
}

logline(st: ref State, s: string)
{
	if(len s > 200)
		s = s[0:200];
	if(st.logn < MaxLog){
		st.logbuf[(st.loghead + st.logn) % MaxLog] = s;
		st.logn++;
	}else{
		st.logbuf[st.loghead] = s;
		st.loghead = (st.loghead + 1) % MaxLog;
	}
	#
	# Ficha 02 ao vivo (round 83): linha nova agenda UM refresh, que o
	# throttle junta na janela (WinInk).  Duas exclusoes, as duas
	# necessarias:
	#
	#  - "epd: " e "mesa: ": sao as linhas que o PROPRIO refresh imprime.
	#    Sem o filtro, pintar o log geraria 3 linhas novas ("epd: r#..",
	#    "epd: r#..", "mesa: log +N ...") que gerariam outro refresh --
	#    um laco a 1 refresh por janela, para sempre.
	#  - ficha 02 nao visivel: nada a pintar (o anel continua sendo lido;
	#    ao abrir, o compose pinta o retrato de agora, sem idade).
	#
	if(!islog(st))
		return;
	if(hasprefix(s, "epd: ") || hasprefix(s, "mesa: "))
		return;
	st.coal++;
	arm(st, Plog);
}

hasprefix(s, p: string): int
{
	if(len s < len p)
		return 0;
	return s[0:len p] == p;
}

logat(st: ref State, i: int): string
{
	if(i < 0 || i >= st.logn)
		return "";
	return st.logbuf[(st.loghead + i) % MaxLog];
}

#
# --- pagina ---------------------------------------------------------------
#

redraw(st: ref State, reason: string)
{
	t0 := nowms();
	compose(st);
	tc := nowms();
	commit(st, reason);
	tn := nowms();
	tapreport(st, reason, t0, tc, tn);
}

#
# --- throttle (round 83) --------------------------------------------------
#
# REGRA: um commit por janela, com o conteudo mais novo.
#
# O pedido foi "atualize o dado, nao a idade dele": o carimbo que dizia
# "ha N s" saiu e cada superficie se repinta quando o dado MUDA.  O risco
# de um painel de tinta e' virar fila de refreshes (o /dev/log imprime
# dezenas de linhas; o sh da ficha 08 imprime rapido) e o epd nao recusa:
# cada flush vira uma imagem.  Entao a politica e' do CLIENTE:
#
#   WinInk     piso entre dois commits (500 ms).  Um parcial mono ja'
#              custa ~0,3-0,9 s de vidro.
#   WinAmb     ficha 01 (ambiente) no maximo a cada 10 s.
#   WinEnergy  ficha 09 no maximo a cada 60 s.
#   relogio    quando o minuto vira (<= 60 s), so' a faixa do relogio.
#
# Nada e' perdido: o que chega na janela fica em st.pend e as LINHAS de
# log/terminal sao contadas em st.coal.  O proximo commit pinta o estado
# mais novo e o `coalesced=M' do epd mostra no log do kernel quantos
# flushes entraram na mesma imagem.
#
# "Nunca refresh concorrente": o epd serializa (um kproc, um refresh por
# vez) e o commit da Mesa BLOQUEIA no draw; a janela garante que nao ha'
# FILA -- no maximo um commit por vez e o proximo so' depois de WinInk.
# Toque do usuario tem prioridade: release() chama redraw() direto.
#
arm(st: ref State, kind: int)
{
	st.pend |= kind;
}

handleevent(st: ref State, e: Evento)
{
	case e.tipo {
	EvClock =>
		# o texto do relogio e' escrito SO' aqui (o compose le' st.clkstr
		# sem syscall e sem corrida com o kproc de conteudo).  A data do
		# painel sai do mesmo epoch (round 85).
		clocktick(st);
		arm(st, Pclock);
	EvAmb =>
		if(isamb(st)){
			st.ambt = readfile("/dev/th");
			st.ambc = readfile("/dev/rtc");
			arm(st, Pamb);
		}
	EvEnergy =>
		if(isenergy(st))
			arm(st, Penergy);
	EvSample =>
		# so' o anel de amostras (o lote ja' leu o gauge; round 85)
		samplebattery(st);
	}
}

# Devolve 1 se pintou alguma coisa.
flushpending(st: ref State): int
{
	now := nowms();
	if(st.pend == 0)
		return 0;
	if(now - st.lastcommit < WinInk)
		return 0;
	if(st.pend & Plog){
		st.pend &= ~Plog;
		n := st.coal;
		st.coal = 0;
		st.ncoal++;
		redrawficha(st, "log");
		if(st.ncoal <= 4)
			sys->print("mesa: log +%d linha(s) -> 1 refresh (janela %d ms)\n",
				n, WinInk);
		return 1;
	}
	if(st.pend & Pterm){
		st.pend &= ~Pterm;
		st.tdirty = 0;
		redrawficha(st, "term");
		return 1;
	}
	if(st.pend & Pclock){
		st.pend &= ~Pclock;
		redrawclock(st);
		return 1;
	}
	if(st.pend & Pamb){
		st.pend &= ~Pamb;
		if(isamb(st)){
			st.lastamb = now;
			redrawficha(st, "ambiente");
		}
		return 1;
	}
	if(st.pend & Penergy){
		st.pend &= ~Penergy;
		if(isenergy(st)){
			st.lastenergy = now;
			redrawficha(st, "energia");
		}
		return 1;
	}
	if(st.pend & Pmesa){
		st.pend &= ~Pmesa;
		if(st.view == ViewMesa){
			r := Rect((0, RulerH), (W, StageY1));
			st.frame.draw(r, st.paper, nil, (0, 0));
			drawbody(st);
			commitrect(st, r, "mesa");
		}
		return 1;
	}
	if(st.pend & Pnotes){
		st.pend &= ~Pnotes;
		if(isnotes(st))
			redrawficha(st, "notas");
		return 1;
	}
	if(st.pend & Pbatt){
		st.pend &= ~Pbatt;
		statusline(st);
		commitrect(st, Rect((ClockX0, 0), (ClockX1, RulerH-1)), "bateria");
		return 1;
	}
	st.pend = 0;
	return 0;
}

#
# Atualizacao de uma faixa: o relogio (1 linha na regua) e o corpo da ficha
# (log/terminal/ambiente/energia).  Cada uma apaga so' o que vai repintar e
# commita so' aquele retangulo -- o epd escolhe parcial mono pelo que MUDOU,
# nao pela area do commit.
#
#
# Atualizacao do minuto: a faixa do relogio (e o nivel da bateria) e, com
# a ficha 01 aberta, o corpo dela (que tambem mostra a hora) no MESMO
# commit -- um refresh por minuto, nao dois.
#
statusline(st: ref State)
{
	st.frame.draw(Rect((ClockX0, 0), (ClockX1, 24)), st.paper, nil, (0, 0));
	if(st.cfg.clock)
		textright(st, 344, 8, st.black, st.f15, st.clkstr);
	if(st.cfg.battery){
		# o separador e o contorno do icone foram cobertos pelo papel
		st.frame.line(Point(354, 9), Point(354, 23),
			Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
		drawbattery(st, 364, 11);
	}
}

redrawclock(st: ref State)
{
	statusline(st);
	if(isamb(st)){
		r := Rect((0, RulerH), (W, StageY1));
		st.frame.draw(r, st.paper, nil, (0, 0));
		drawficha(st);
		commitrect(st, Rect((0, 0), (W, StageY1)), "clock");
		return;
	}
	commitrect(st, Rect((ClockX0, 0), (ClockX1, RulerH-1)), "clock");
}

redrawficha(st: ref State, reason: string)
{
	r := Rect((0, RulerH), (W, StageY1));
	st.frame.draw(r, st.paper, nil, (0, 0));
	drawficha(st);
	commitrect(st, r, reason);
}

#
# Uma linha por toque, nos 8 primeiros e em qualquer toque acima de 2 s:
# o silicio diz onde o tempo vai (dedo -> hit -> handler -> compose ->
# commit).  Cada print custa ~0,16-0,33 s no silicio; por isso nao entra
# em todo toque.
#
tapreport(st: ref State, reason: string, t0, tc, tn: int)
{
	if(reason != "tap" && reason != "swipe" && reason != "nota"){
		# as outras repinturas (clock/amb/log/term) nao tem down; so'
		# interessam quando estouram o teto de 2 s
		if(tn - t0 < 2000)
			return;
		sys->print("mesa: lento %s compose=%d commit=%d total=%dms\n",
			reason, tc - t0, tn - tc, tn - t0);
		return;
	}
	st.taps++;
	total := tn - st.tdown;
	if(st.taps > 8 && total < 2000)
		return;
	sys->print("mesa: toque %s #%d tgt=%d dedo=%d hit=%d handler=%d compose=%d commit=%d total=%dms\n",
		reason, st.taps, st.downkind, st.trel - st.tdown, st.thit - st.tdown,
		t0 - st.trel, tc - t0, tn - tc, total);
}
compose(st: ref State)
{
	# marcas de fase do compose (sessao de performance): qual pedaco custa
	# o primeiro frame.  So' imprime nos 3 primeiros (o log e' caro).
	# Round 83: a regua e a lombada sao bases cacheadas (1 draw cada) e o
	# papel so' cobre o palco -- a faixa do carimbo nao existe mais.
	t := nowms();
	st.frame.draw(Rect((0, RulerH), (W, StageY1)), st.paper, nil, (0, 0));
	t0 := nowms();
	if(st.commits < 3)
		sys->print("mesa: papel t=%dms (+%d)\n", t0, t0 - t);
	drawruler(st);
	t1 := nowms();
	if(st.commits < 3)
		sys->print("mesa: regua t=%dms (+%d)\n", t1, t1 - t0);
	if(st.view == ViewMesa){
		drawbody(st);
		t2 := nowms();
		drawlombada(st, 0);
		t3 := nowms();
		if(st.commits < 3)
			sys->print("mesa: compose papel=%d regua=%d corpo=%d lombada=%d\n",
				t0-t, t1-t0, t2-t1, t3-t2);
	}else{
		drawficha(st);
		t2 := nowms();
		drawlombada(st, 1);
		t3 := nowms();
		if(st.commits < 3)
			sys->print("mesa: compose papel=%d regua=%d ficha=%d lombada=%d\n",
				t0-t, t1-t0, t2-t1, t3-t2);
	}
	if(st.ackkind == TgtTab)
		drawack(st);
}

#
# --- commit e refresh por diferenca ---------------------------------------
#

commit(st: ref State, reason: string)
{
	commitrect(st, Rect((0, 0), (W, H)), reason);
}

#
# Commit de um retangulo so' (round 83): copia do frame fora da tela para a
# tela apenas a faixa que mudou.  Antes o commit copiava SEMPRE os 96.000
# pixels (um draw de 400x240 = ~150-350 ms no silicio) mesmo quando o
# relogio mudava 5 caracteres; agora o relogio copia 56x31 e o log 400x184.
# Quem decide parcial/full continua sendo o epd, comparando os pixels que
# mudaram -- a area do commit so' poupa o memcpy e o RPC.
#
# Sem `readframe'/`diff' no caminho (§77.14): o epd decide pelo `monoable'
# em C; o diff em Limbo custava ~14 s por commit.
#
commitrect(st: ref State, r: Rect, reason: string)
{
	st.commits++;
	st.changed = -1;
	st.percent = -1;
	st.lastbands = -1;
	st.lastrect = "-";
	if(!st.direct)
		st.img.draw(r, st.frame, nil, r.min);
	st.regime = Rdraw;
	st.forcerefresh = 0;
	st.fullnext = 0;
	st.haveprev = 1;
	st.lastcommit = nowms();
	# o ack (linha invertida na pestana) ja' foi pintado neste frame: some
	# do estado para nao reaparecer no compose seguinte
	if(st.ackkind != TgtNone && reason != "ack")
		st.ackkind = TgtNone;
	if(Verbose && st.commits <= 8)
		sys->print("mesa: commit #%d [%d %d %d %d] (%s)\n", st.commits,
			r.min.x, r.min.y, r.max.x, r.max.y, reason);
}

readframe(st: ref State)
{
	full := Rect((0, 0), (W, H));
	if(st.frame.readpixels(full, st.cur) < 0){
		# nao da' para ler: assume tudo mudou
		for(i := 0; i < len st.cur; i++){
			if((i % W) == 0)
				st.cur[i] = byte 0;
			else
				st.cur[i] = byte 255;
		}
	}
}

swapbuf(st: ref State)
{
	t := st.prev;
	st.prev = st.cur;
	st.cur = t;
}

# (nchg, inkonly, bands, nband, x0, y0, x1, y1)
diff(st: ref State, sy0, sy1: int): (int, int, array of Rect, int, int, int, int, int)
{
	bands := array[MaxBands] of Rect;
	if(sy0 < 0)
		sy0 = 0;
	if(sy1 > H || sy1 <= sy0)
		sy1 = H;
	nband := 0;
	inband := 0;
	bx0 := 0; by0 := 0; bx1 := 0; by1 := 0;
	nchg := 0;
	ink := 1;
	ux0 := W; uy0 := H; ux1 := 0; uy1 := 0;
	y: int;
	for(y = sy0; y < sy1; y++){
		row := y*st.bpl;
		minx := W;
		maxx := 0;
		for(x := 0; x < W; x++){
			c := int st.cur[row+x];
			p := int st.prev[row+x];
			if(c == p)
				continue;
			nchg++;
			if(c != L0 && c != L3)
				ink = 0;
			if(x < minx)
				minx = x;
			if(x > maxx)
				maxx = x;
			if(x < ux0)
				ux0 = x;
			if(x > ux1)
				ux1 = x;
			if(y < uy0)
				uy0 = y;
			if(y > uy1)
				uy1 = y;
		}
		if(minx == W){
			if(inband){
				bands[nband] = Rect((bx0, by0), (bx1, by1+1));
				nband++;
				inband = 0;
			}
			continue;
		}
		if(!inband){
			if(nband >= MaxBands){
				# muitos pedacos: devolve a tela inteira (full)
				one := array[1] of Rect;
				one[0] = Rect((0, 0), (W, H));
				return (nchg, ink, one, 1, 0, 0, W, H);
			}
			bx0 = minx; bx1 = maxx + 1;
			by0 = y; by1 = y;
			inband = 1;
		}else{
			if(minx < bx0)
				bx0 = minx;
			if(maxx + 1 > bx1)
				bx1 = maxx + 1;
			by1 = y;
		}
	}
	if(inband){
		bands[nband] = Rect((bx0, by0), (bx1, by1+1));
		nband++;
	}
	if(nband == 0)
		return (0, 1, bands, 0, 0, 0, 0, 0);
	return (nchg, ink, bands, nband, ux0, uy0, ux1+1, uy1+1);
}




#
# --- regua ---------------------------------------------------------------
#

# --- regua ---------------------------------------------------------------
#
# Round 83: a regua e a lombada sao montadas UMA vez em image (fora da
# tela) e o compose so' faz o blit da base + o que muda (numero da ficha,
# titulo, relogio, nivel da bateria).  Motivo medido: cada chamada
# st.frame.X() e' um RPC ao /dev/draw e no silicio custa dezenas de ms; a
# regua tinha ~12 (a arvore sozinha eram ~30 draws de 1 linha) e a lombada
# ~30 (numeros + divisores + rotulo).  A soma passava do corpo da ficha.
#

# Faixa do relogio (para o parcial de 1 linha): o titulo e' truncado em
# 344-40-w(clk)-12, entao com 5 caracteres de relogio ele termina em 292;
# apagar a partir de 296 nao encosta no titulo.
# Round 85: a faixa vai ate' 396 e inclui o icone da bateria -- o NIVEL
# entra no mesmo parcial do minuto (o separador em 354 e o contorno do
# icone sao redesenhados aqui, porque o apagao de papel os cobre).
ClockX0:	con 296;
ClockX1:	con 396;

drawruler(st: ref State)
{
	r := Rect((0, 0), (W, RulerH));
	v := 0;
	if(st.view == ViewFicha)
		v = 1;
	if(st.rb != nil && st.rb[v] != nil)
		st.frame.draw(r, st.rb[v], nil, (0, 0));
	else{
		# reserva (sem as bases): o desenho direto de antes
		st.frame.draw(r, st.paper, nil, (0, 0));
		st.frame.draw(Rect((0, 0), (RulerH, RulerH)), st.black, nil, (0, 0));
		if(st.view == ViewMesa)
			drawtree(st);
	}

	if(st.view == ViewFicha){
		if(st.ws == EnergyWs)
			# a ficha energia nao tem numero: o endereco e' o simbolo
			batglyph(st, 5, 10, 21, 12, st.paper);
		else{
			# pestana numerada: o endereco e' a identidade da ficha
			num := wsid(st.ws);
			w := 0;
			if(st.fmono != nil)
				w = st.fmono.width(num);
			text(st, Point((RulerH-w)/2, 8), st.paper, st.fmono, num);
		}
	}

	clk := st.clkstr;
	if(clk == nil)
		clk = "";
	maxw := 248;
	if(st.cfg.clock && st.f15 != nil){
		m := 344 - 40 - st.f15.width(clk) - 12;
		if(m < maxw)
			maxw = m;
	}
	if(maxw < 0)
		maxw = 0;
	title := st.cfg.title;
	if(st.view == ViewFicha)
		title = wsname(st, st.ws);
	text(st, Point(40, 8), st.black, st.f15, fit(st.f15, title, maxw));

	if(st.cfg.clock)
		textright(st, 344, 8, st.black, st.f15, clk);
	if(st.cfg.battery)
		drawbattery(st, 364, 11);
}

# Icone da bateria: o contorno e o polo estao na base (estaticos) e o NIVEL
# e' uma barra interna de 1 draw.  Antes eram 3 barras fixas, decorativas --
# um icone que nao dizia nada.  Sem leitura do gauge a barra fica vazia, que
# e' honesto.
drawbattery(st: ref State, x, y: int)
{
	w := 18;
	n := 0;
	if(st.battok)
		n = (w*clamp(st.battpct, 0, 100) + 50) / 100;
	# limpa o interior (o nivel PODE encolher) e redesenha o contorno: a
	# funcao e' idempotente porque a faixa do relogio e' repintada por
	# cima do papel a cada minuto.
	st.frame.draw(Rect((x+1, y+1), (x+21, y+9)), st.paper, nil, (0, 0));
	st.frame.border(Rect((x, y), (x+22, y+10)), 1, st.black, (0, 0));
	st.frame.draw(Rect((x+22, y+3), (x+24, y+7)), st.black, nil, (0, 0));
	if(n > 0)
		st.frame.draw(Rect((x+2, y+2), (x+2+n, y+8)), st.black, nil, (0, 0));
	st.battdrawn = st.battpct;
}

# Simbolo de bateria na cor pedida (o "numero" da ficha energia na regua).
batglyph(st: ref State, x, y, w, h: int, col: ref Image)
{
	st.frame.border(Rect((x, y), (x+w, y+h)), 1, col, (0, 0));
	st.frame.draw(Rect((x+w, y+h/2-2), (x+w+3, y+h/2+2)), col, nil, (0, 0));
	n := 0;
	if(st.battok)
		n = ((w-6)*clamp(st.battpct, 0, 100) + 50) / 100;
	if(n > 0)
		st.frame.draw(Rect((x+2, y+2), (x+2+n, y+h-2)), col, nil, (0, 0));
}

battchrome(st: ref State, x, y: int)
{
	st.frame.border(Rect((x, y), (x+22, y+10)), 1, st.black, (0, 0));
	st.frame.draw(Rect((x+22, y+3), (x+24, y+7)), st.black, nil, (0, 0));
}

#
# Bases cacheadas (round 83).  Uma vez, antes do primeiro frame: regua
# 400x32 em 2 variantes (arvore / quadrado vazio) e lombada 400x24 em 2
# ("indice" / "< mesa").  ~30 KB no pool.
#
mkbases(st: ref State)
{
	st.rb = array[2] of ref Image;
	st.lb = array[2] of ref Image;

	for(v := 0; v < 2; v++){
		r := Rect((0, 0), (W, RulerH));
		img := st.display.newimage(r, Draw->GREY8, 0, Draw->White);
		if(img != nil){
			img.draw(r, st.paper, nil, (0, 0));
			img.draw(Rect((0, 0), (RulerH, RulerH)), st.black, nil, (0, 0));
			st.rb[v] = img;
		}
		l := Rect((0, 0), (W, H-LombadaY));
		limg := st.display.newimage(l, Draw->GREY8, 0, Draw->White);
		if(limg != nil){
			limg.draw(l, st.paper, nil, (0, 0));
			st.lb[v] = limg;
		}
	}
	r0 := st.rb[0];
	if(r0 != nil){
		# a arvore em papel, por cima do quadrado preto (como sempre foi)
		olde := st.frame;
		st.frame = r0;
		drawtree(st);
		st.frame = olde;
		r0.line(Point(354, 9), Point(354, 23), Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
		olde = st.frame;
		st.frame = r0;
		battchrome(st, 364, 11);
		st.frame = olde;
		r0.draw(Rect((0, RulerH-1), (W, RulerH)), st.black, nil, (0, 0));
	}
	r1 := st.rb[1];
	if(r1 != nil){
		r1.line(Point(354, 9), Point(354, 23), Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
		olde := st.frame;
		st.frame = r1;
		battchrome(st, 364, 11);
		st.frame = olde;
		r1.draw(Rect((0, RulerH-1), (W, RulerH)), st.black, nil, (0, 0));
	}

	for(w := 0; w < 2; w++){
		img := st.lb[w];
		if(img == nil)
			continue;
		olde2 := st.frame;
		st.frame = img;
		st.lbview = w;
		drawlombadabase(st);
		st.frame = olde2;
	}
	st.lbview = 0;
	if(st.plot == nil)
		st.plot = st.display.newimage(Rect((0, 0), (PlotW, PlotH)), Draw->GREY8, 0, Draw->White);
}

drawtree(st: ref State)
{
	if(drawiconat(st, 1, 0, st.paper))
		return;
	# fallback: arvore 1-bit desenhada com triangulos
	tri(st, array[] of {Point(17, 3), Point(9, 14), Point(25, 14)}, st.paper);
	tri(st, array[] of {Point(17, 9), Point(7, 20), Point(27, 20)}, st.paper);
	tri(st, array[] of {Point(17, 15), Point(5, 26), Point(29, 26)}, st.paper);
}

drawiconat(st: ref State, x0, y0: int, col: ref Image): int
{
	if(!st.treetried){
		st.treetried = 1;
		fd := sys->open("/icons/tk/vitasmall.bit", Sys->OREAD);
		if(fd != nil){
			st.treeicon = st.display.readimage(fd);
			fd = nil;
		}
	}
	icon := st.treeicon;
	if(icon == nil)
		return 0;
	w := icon.r.dx();
	h := icon.r.dy();
	if(w <= 0 || h <= 0)
		return 0;
	bpl := draw->bytesperline(icon.r, icon.depth);
	if(bpl <= 0)
		return 0;
	buf := array[bpl*h] of byte;
	if(icon.readpixels(icon.r, buf) < 0)
		return 0;
	for(y := 0; y < h && y0+y < H; y++){
		x := 0;
		while(x < w && x0+x < W){
			if(!iconon(icon, buf, bpl, x, y)){
				x++;
				continue;
			}
			xs := x;
			while(x < w && x0+x < W && iconon(icon, buf, bpl, x, y))
				x++;
			st.frame.draw(Rect((x0+xs, y0+y), (x0+x, y0+y+1)), col, nil, (0, 0));
		}
	}
	return 1;
}

iconon(icon: ref Image, buf: array of byte, bpl, x, y: int): int
{
	if(icon.depth >= 8)
		return int buf[y*bpl + x] >= 128;
	return (int buf[y*bpl + (x>>3)] >> (7-(x&7))) & 1;
}

tri(st: ref State, p: array of Point, col: ref Image)
{
	st.frame.fillpoly(p, ~0, col, (0, 0));
}

#
# --- corpo: mosaico 2x2 ---------------------------------------------------
#

# acumuladores do perfil do corpo (sessao de performance)
dbgfind := 0;
dbgchrome := 0;
dbgtxt := 0;
dbgtiles := 0;
dbgfit := 0;		# custo de f.width() dentro de fit()
dbgutf8 := 0;		# custo do utf8() (cobertura)
dbgdraw := 0;		# custo do st.frame.text()
dbgn := 0;		# chamadas de text()

drawbody(st: ref State)
{
	y0 := RulerH + Margin;		# 40
	y1 := y0 + Row1;		# 132
	y2 := y1 + Gutter;		# 136
	y3 := y2 + Row2;		# 208
	x0 := Margin;			# 8
	x1 := x0 + Col1;		# 244
	x2 := x1 + Gutter;		# 248
	x3 := x2 + Col2;		# 392

	dbgfind = dbgchrome = dbgtxt = dbgtiles = 0;
	dbgfit = dbgutf8 = dbgdraw = dbgn = 0;
	t := nowms();
	drawpanel(st, Rect((x0, y0), (x1, y1)), "01", st.focus == 0);
	t1 := nowms();
	if(st.commits < 3)
		sys->print("mesa: body 01=+%dms t=%dms\n", t1 - t, t1);
	drawpanel(st, Rect((x2, y0), (x3, y1)), "02", st.focus == 1);
	t2 := nowms();
	if(st.commits < 3)
		sys->print("mesa: body 02=+%dms t=%dms\n", t2 - t1, t2);
	drawpanel(st, Rect((x0, y2), (x1, y3)), "03", st.focus == 2);
	t3 := nowms();
	if(st.commits < 3)
		sys->print("mesa: body 03=+%dms t=%dms\n", t3 - t2, t3);
	drawpanel(st, Rect((x2, y2), (x3, y3)), "06", st.focus == 5);
	t4 := nowms();
	if(st.commits < 3)
		sys->print("mesa: body 01=%d 02=%d 03=%d 06=%d | find=%d chrome=%d txt=%d tiles=%d fit=%d utf8=%d draw=%d n=%d\n",
			t1-t, t2-t1, t3-t2, t4-t3,
			dbgfind, dbgchrome, dbgtxt, dbgtiles,
			dbgfit, dbgutf8, dbgdraw, dbgn);
}

drawpanel(st: ref State, r: Rect, id: string, focus: int)
{
	x0 := r.min.x;
	y0 := r.min.y;
	x1 := r.max.x;
	y1 := r.max.y;

	tf := nowms();
	ws := mesa->find(st.cfg, id);
	dbgfind += nowms() - tf;

	st.frame.draw(r, st.paper, nil, (0, 0));
	st.frame.draw(Rect((x0, y0), (x1, y0+BandH)), st.grey, nil, (0, 0));

	cut := array[] of {Point(x1-Chamfer, y0), Point(x1, y0), Point(x1, y0+Chamfer)};
	st.frame.fillpoly(cut, ~0, st.paper, (0, 0));

	if(focus)
		st.frame.border(r, 2, st.black, (0, 0));
	else
		st.frame.border(r, 1, st.black, (0, 0));

	st.frame.fillpoly(cut, ~0, st.paper, (0, 0));
	st.frame.line(Point(x1-Chamfer, y0), Point(x1, y0+Chamfer),
		Draw->Endsquare, Draw->Endsquare, focus, st.black, (0, 0));

	tc := nowms();
	top := y0+1;
	if(focus)
		top = y0+2;
	name := "-";
	if(ws != nil)
		name = upper(ws.name);
	maxw := (x1-8) - (x0+7) - 24;
	if(st.f13 != nil){
		maxw -= st.f13.width(id);
		if(maxw < 0)
			maxw = 0;
		text(st, Point(x0+7, top), st.black, st.f13, fit(st.f13, name, maxw));
	}
	textright(st, x1-8, top, st.black, st.fmono, id);
	dbgtxt += nowms() - tc;
	dbgchrome += tc - tf;

	pad := 6;
	if(focus){
		st.frame.draw(Rect((x0+2, y0+BandH), (x0+6, y1-1)), st.black, nil, (0, 0));
		pad = 8;
	}

	c := Rect((x0+pad, y0+BandH+2), (x1-5, y1-2));
	if(ws == nil){
		text(st, Point(c.min.x, c.min.y+4), st.black, st.f13, "sem configuracao");
		return;
	}
	tt := nowms();
	drawtiles(st, c, ws);
	dbgtiles += nowms() - tt;
}

#
# Nome do perfil de energia (o que o kernel devolve em /dev/power).
profname(st: ref State): string
{
	if(st.prof == nil || st.prof == "")
		return "-";
	return st.prof;
}

# Texto REAL de um tile da mesa.  O YAML continua dono da ESTRUTURA
# (tipos/spans/nomes); o DADO e' do runtime.  `i' e' o indice do tile.
#
livesrc(st: ref State, id: string, i: int, dflt: string): string
{
	case id {
	"01" =>
		if(i == 0)
			return st.mdtemp + "|" + st.mdhum;
		if(i == 1)
			return st.mddate + "|ligado " + st.mdupcoarse;
	"02" =>
		# as 3 ultimas linhas do anel do /dev/log
		s := "";
		n := 0;
		for(k := st.logn - 1; k >= 0 && n < 3; k--){
			l := logat(st, k);
			if(l == nil || l == "")
				continue;
			if(s != "")
				s = l + ";" + s;
			else
				s = l;
			n++;
		}
		if(s != "")
			return s;
	"03" =>
		if(i == 0){
			if(st.mdnote != nil && st.mdnote != "")
				return st.mdnote + "|" + st.mdnotes;
			return "-|" + st.mdnotes;
		}
	"06" =>
		if(i == 0)
			return st.mdupcoarse + "|perfil " + profname(st);
	}
	return dflt;
}
drawtiles(st: ref State, r: Rect, ws: ref Workspace)
{
	n := 0;
	total := 0;
	for(l0 := ws.tiles; l0 != nil; l0 = tl l0){
		n++;
		total += (hd l0).span;
	}
	if(n == 0 || total <= 0){
		text(st, Point(r.min.x, r.min.y+4), st.black, st.f13, "-");
		return;
	}
	gap := 4;
	avail := r.dx() - gap*(n-1);
	if(avail <= n*8){
		text(st, Point(r.min.x, r.min.y+4), st.black, st.f13, "-");
		return;
	}
	x := r.min.x;
	i := 0;
	for(l := ws.tiles; l != nil; l = tl l){
		t := hd l;
		w := avail * t.span / total;
		tr := Rect((x, r.min.y), (x+w, r.max.y));
		old := st.frame.clipr;
		st.frame.clipr = tr;
		drawtile(st, tr, t, ws.id, i);
		st.frame.clipr = old;
		x += w;
		if(i < n-1){
			lx := x + gap/2;
			st.frame.line(Point(lx, r.min.y+4), Point(lx, r.max.y-4),
				Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
			x += gap;
		}
		i++;
	}
}

drawtile(st: ref State, r: Rect, t: ref Tile, id: string, i: int)
{
	# o dado e' do RUNTIME (livesrc); o YAML so' da' a forma (round 85)
	src := livesrc(st, id, i, t.source);
	case t.ctype {
	"metric" =>
		drawmetric(st, r, src);
	"log" =>
		drawlog(st, r, src);
	"panel" or "statusbar" or "index" or "confirm" =>
		drawpaneltext(st, r, src);
	"reader" =>
		drawreader(st, r, src);
	"row" =>
		drawrow(st, r, src);
	"toggle" =>
		drawtoggle(st, r, src);
	"action" =>
		drawaction(st, r, src);
	"progress" =>
		drawprogress(st, r, src);
	"header" =>
		drawheader(st, r, src);
	"photo" =>
		drawphoto(st, r, src);
	* =>
		drawpaneltext(st, r, src);
	}
}

#
# --- tiles ----------------------------------------------------------------
#

drawmetric(st: ref State, r: Rect, src: string)
{
	(main, rest) := splitfirst(src, '|');
	main = trim(main);
	rest = trim(rest);
	y := r.min.y;
	if(r.dy() >= 60)
		y += 2;
	used := 0;
	if(main != ""){
		f := st.f26;
		if(f != nil && f.width(main) > r.dx()-2)
			f = st.f19;
		if(f != nil){
			text(st, Point(r.min.x + 2, y), st.black, f, fit(f, main, r.dx()-4));
			used = 1;
			if(f == st.f26)
				y += 26;
			else if(f == st.f19)
				y += 21;
			else
				y += 13;
		}
	}
	if(rest != ""){
		for(l := splitall(rest, ';'); l != nil && y+13 <= r.max.y; l = tl l){
			s := trim(hd l);
			if(s == "")
				continue;
			text(st, Point(r.min.x + 2, y), st.black, st.f13, fit(st.f13, s, r.dx()-4));
			y += 13;
			used = 1;
		}
	}
	if(!used)
		text(st, Point(r.min.x+2, r.min.y+4), st.black, st.f13, "-");
}

drawpaneltext(st: ref State, r: Rect, src: string)
{
	y := r.min.y + 6;
	first := 1;
	for(l := splitall(src, '|'); l != nil && y < r.max.y; l = tl l){
		s := trim(hd l);
		if(s == "")
			continue;
		if(first){
			text(st, Point(r.min.x+2, y), st.black, st.f19, fit(st.f19, s, r.dx()-4));
			y += 21;
			first = 0;
		}else{
			text(st, Point(r.min.x+2, y), st.black, st.f13, fit(st.f13, s, r.dx()-4));
			y += 13;
		}
	}
	if(first)
		text(st, Point(r.min.x+2, r.min.y+4), st.black, st.f13, "-");
}

drawreader(st: ref State, r: Rect, src: string)
{
	y := r.min.y + 4;
	first := 1;
	for(l := splitall(src, '|'); l != nil && y+13 <= r.max.y; l = tl l){
		s := trim(hd l);
		if(s == ""){
			y += 14;
			continue;
		}
		f := st.f19;
		if(!first)
			f = st.f13;
		text(st, Point(r.min.x+2, y), st.black, f, fit(f, s, r.dx()-4));
		if(first){
			y += 21;
			first = 0;
		}else
			y += 13;
	}
}

drawlog(st: ref State, r: Rect, src: string)
{
	y := r.min.y + 4;
	for(l := splitall(src, ';'); l != nil && y+13 <= r.max.y; l = tl l){
		s := trim(hd l);
		text(st, Point(r.min.x+2, y), st.black, st.fmono, fit(st.fmono, s, r.dx()-4));
		y += 13;
	}
}

drawrow(st: ref State, r: Rect, src: string)
{
	(label, value) := splitfirst(src, '|');
	label = trim(label);
	value = trim(value);
	y := r.min.y + 4;
	text(st, Point(r.min.x+2, y), st.black, st.f15, fit(st.f15, label, r.dx()-40));
	textright(st, r.max.x-2, y, st.black, st.f13, fit(st.f13, value, r.dx()/2));
	st.frame.line(Point(r.min.x, r.max.y-1), Point(r.max.x, r.max.y-1),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
}

drawtoggle(st: ref State, r: Rect, src: string)
{
	y := r.min.y + 4;
	label := trim(src);
	text(st, Point(r.min.x+2, y+2), st.black, st.f15, fit(st.f15, label, r.dx()-28));
	bx := r.max.x - 20;
	st.frame.border(Rect((bx, y), (bx+16, y+16)), 1, st.black, (0, 0));
	st.frame.line(Point(bx+3, y+8), Point(bx+6, y+12), Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
	st.frame.line(Point(bx+6, y+12), Point(bx+13, y+3), Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
}

drawaction(st: ref State, r: Rect, src: string)
{
	label := trim(src);
	br := Rect((r.min.x+2, r.min.y+2), (r.min.x+2+96, r.min.y+2+32));
	if(br.max.x > r.max.x)
		br.max.x = r.max.x;
	if(br.max.y > r.max.y)
		br.max.y = r.max.y;
	st.frame.border(br, 2, st.black, (0, 0));
	textright(st, br.max.x-6, br.min.y+8, st.black, st.f15, fit(st.f15, label, br.dx()-12));
}

drawprogress(st: ref State, r: Rect, src: string)
{
	(step, total) := splitfirst(src, '|');
	total = trim(total);
	n := atoi(trim(step));
	m := atoi(total);
	if(m < 1)
		m = 1;
	if(m > 4)
		m = 4;
	if(n < 0)
		n = 0;
	if(n > m)
		n = m;
	x := r.min.x + 2;
	y := r.min.y + 4;
	for(i := 0; i < m; i++){
		if(i < n)
			st.frame.draw(Rect((x+i*14, y), (x+i*14+12, y+5)), st.black, nil, (0, 0));
		else
			st.frame.border(Rect((x+i*14, y), (x+i*14+12, y+5)), 1, st.black, (0, 0));
	}
	text(st, Point(r.min.x+2, y+10), st.black, st.f13,
		sys->sprint("%d de %d", n, m));
}

drawheader(st: ref State, r: Rect, src: string)
{
	s := upper(trim(src));
	text(st, Point(r.min.x+2, r.min.y+2), st.black, st.f15, fit(st.f15, s, r.dx()-4));
	st.frame.line(Point(r.min.x+2, r.min.y+19), Point(r.max.x-2, r.min.y+19),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
}

drawphoto(st: ref State, r: Rect, src: string)
{
	fr := Rect((r.min.x+2, r.min.y+2), (r.max.x-2, r.max.y-2));
	st.frame.fillpoly(array[] of {
		Point(fr.min.x, fr.min.y),
		Point(fr.max.x, fr.min.y),
		Point(fr.max.x, fr.max.y),
		Point(fr.min.x, fr.max.y),
	}, ~0, st.half, (0, 0));
	in := fr.inset(6);
	st.frame.draw(in, st.paper, nil, (0, 0));
	text(st, Point(in.min.x+2, in.min.y+2), st.black, st.f13, fit(st.f13, trim(src), in.dx()-4));
}

#
# --- ficha aberta ---------------------------------------------------------
#

ficharect(): Rect
{
	return Rect((Margin, RulerH+4), (W-Margin, StageY1-5));
}

drawficha(st: ref State)
{
	r := ficharect();
	ws := wsat(st, st.ws);
	# A ficha 08 (terminal) e' embutida: o validador do schema
	# (/dis/lib/mesaschema.dis, sem fonte nesta arvore) aceita 7
	# workspaces, entao o terminal nao entra no mesa.yaml -- ele e' um
	# programa, nao um painel de conteudo (como a ficha 04 e' um app).
	# Por isso vem ANTES do "sem configuracao".
	if(st.ws == TermWs){
		drawterminal(st, r, ws);
		return;
	}
	if(st.ws == EnergyWs){
		# programa, nao painel do YAML (como o terminal)
		drawenergy(st, r);
		return;
	}
	if(ws == nil){
		text(st, Point(r.min.x, r.min.y+4), st.black, st.f13, "sem configuracao");
		return;
	}
	case ws.id {
	"01" =>
		drawamb(st, r);
	"02" =>
		drawlogficha(st, r, ws);
	"03" =>
		drawnotes(st, r, ws);
	"06" =>
		drawsystem(st, r, ws);
	"07" =>
		drawabout(st, r, ws);
	"05" =>
		text(st, Point(r.min.x, r.min.y+2), st.black, st.f19, "calculadora");
		text(st, Point(r.min.x, r.min.y+27), st.black, st.f13, "sem teclado fisico na fase 2");
	* =>
		drawtiles(st, r, ws);
	}
}

drawlogficha(st: ref State, r: Rect, ws: ref Workspace)
{
	# fase 2: a ficha 02 mostra o anel de /dev/log (o painel da mesa
	# continua o resumo estatico do YAML -- "retido").
	total := st.logn;
	if(total == 0){
		y := r.min.y + 4;
		for(l := ws.tiles; l != nil; l = tl l)
			for(sl := splitall((hd l).source, ';'); sl != nil; sl = tl sl){
				s := trim(hd sl);
				if(s == "")
					continue;
				text(st, Point(r.min.x+2, y), st.black, st.fmono, fit(st.fmono, s, r.dx()-4));
				y += 13;
			}
		if(y == r.min.y+4)
			text(st, Point(r.min.x+2, r.min.y+4), st.black, st.f13, "log vazio");
		return;
	}
	maxscroll := scrollmax(st);
	sc := clamp(st.scroll[st.ws], 0, maxscroll);
	st.scroll[st.ws] = sc;
	first := total - LogLines - sc;
	if(first < 0)
		first = 0;
	y := r.min.y + 2;
	for(i := first; i < total && y+13 <= r.max.y; i++){
		s := logat(st, i);
		text(st, Point(r.min.x+2, y), st.black, st.fmono, fit(st.fmono, s, r.dx()-4));
		y += 13;
	}
}

drawabout(st: ref State, r: Rect, ws: ref Workspace)
{
	field := Rect((r.min.x, r.min.y), (r.max.x, r.min.y+64));
	st.frame.draw(field, st.half, nil, (0, 0));
	drawiconat(st, field.min.x+8, field.min.y+8, st.paper);
	text(st, Point(field.min.x+48, field.min.y+8), st.black, st.f26, "inferno");
	text(st, Point(field.min.x+48, field.min.y+40), st.black, st.f13, "vita nuova · NEW EDITION");

	ver := "";
	for(l := ws.tiles; l != nil; l = tl l)
		ver = (hd l).source;
	textright(st, field.max.x-8, field.max.y-18, st.black, st.f13, fit(st.f13, trim(ver), 120));

	text(st, Point(r.min.x, field.max.y+8), st.black, st.f19, "a tela é um estado.");
	text(st, Point(r.min.x, field.max.y+34), st.black, st.f13,
		"4 tons; toda impressao e' um estado retido.");
}

#
# --- ficha 03 (anotacoes) e teclado --------------------------------------
#
# O teclado vive no corpo da ficha 03, como no vl-notas: campo de 32 px
# no topo do palco e grade de 38x32 abaixo (72..200).  Com o teclado
# fechado o campo continua (borda 1, sem caret) e o resumo das notas
# ocupa o resto; tocar o campo abre o teclado.  Com o teclado aberto o
# campo ganha borda 2 + caret (foco inequivoco, R18) e a grade toma o
# lugar do resumo -- nunca ha' overlay: o palco e' recomposto.
#

notefieldrect(): Rect
{
	return Rect((KbFieldX, KbFieldY), (KbFieldX+KbFieldW, KbFieldY+KbFieldH));
}

# so' o campo da nota (round 85): uma tecla muda o texto e o caret, nao o
# teclado -- ~4 draws e um commit de 384x32 em vez do palco inteiro.
redrawnotefield(st: ref State)
{
	r := notefieldrect();
	st.frame.draw(r, st.paper, nil, (0, 0));
	drawfield(st);
	commitrect(st, r, "nota");
	keyreport(st, "nota");
}

drawfield(st: ref State)
{
	fr := notefieldrect();
	st.frame.draw(fr, st.paper, nil, (0, 0));
	if(st.keyboard)
		st.frame.border(fr, 2, st.black, (0, 0));
	else
		st.frame.border(fr, 1, st.black, (0, 0));

	vis := st.note;
	if(len vis == 0){
		text(st, Point(fr.min.x+16, fr.min.y+9), st.black, st.f13, "escreva uma nota");
		vis = "";
	}else{
		vis = kbdtail(st.f19, vis, KbFieldW-16);
		text(st, Point(fr.min.x+7, fr.min.y+6), st.black, st.f19, vis);
	}
	if(st.keyboard){
		cx := fr.min.x+7+st.f19.width(vis);
		if(cx > fr.max.x-6)
			cx = fr.max.x-6;
		# caret estatico 2x16 (design §4.7: nao pisca)
		st.frame.draw(Rect((cx, fr.min.y+8), (cx+2, fr.min.y+24)),
			st.black, nil, (0, 0));
	}
}

# cauda de s que cabe em maxw, preservando runas inteiras (o caret fica
# no fim; o "…" avisa que o comeco saiu)
kbdtail(f: ref Font, s: string, maxw: int): string
{
	if(f == nil)
		return s;
	if(f.width(s) <= maxw)
		return s;
	for(i := 1; i <= len s; i++)
		if(f.width("…" + s[i:]) <= maxw)
			return "…" + s[i:];
	return "…";
}

drawnotes(st: ref State, r: Rect, ws: ref Workspace)
{
	drawfield(st);
	if(st.keyboard){
		drawkbd(st);
		return;
	}
	# Lista REAL de /data/notas (round 85): a ultima nota, a contagem e a
	# dica.  Antes eram os tiles estaticos do YAML ("✓ comprar café").
	y := KbFieldY+KbFieldH+8;
	if(st.mdn > 0 && st.mdnote != nil && st.mdnote != ""){
		text(st, Point(r.min.x+2, y), st.black, st.f19,
			fit(st.f19, st.mdnote, r.dx()-4));
		y += 21;
	}else
		text(st, Point(r.min.x+2, y), st.black, st.f13, "nenhuma nota");
	if(st.mdnotes != nil && st.mdnotes != ""){
		text(st, Point(r.min.x+2, y), st.black, st.f13,
			st.mdnotes + " em /data/notas");
		y += 13;
	}
	if(y + 13 <= r.max.y)
		text(st, Point(r.min.x+2, y), st.black, st.f13,
			"toque no campo para escrever");
}

drawkbd(st: ref State)
{
	# grade de 1 px compartilhado (nao e' uma colecao de botoes); o
	# fundo ja' e' papel, so' as linhas e os rotulos sao tinta L0.
	full := Rect((KbX, KbY), (KbX+KbCols*KbKeyW, KbY+KbRows*KbKeyH));
	st.frame.border(full, 1, st.black, (0, 0));
	for(row := 1; row < KbRows; row++){
		y := KbY + row*KbKeyH;
		st.frame.line(Point(KbX, y), Point(KbX+KbCols*KbKeyW, y),
			Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
	}
	for(rw := 0; rw < KbRows; rw++)
		for(c := 0; c < KbCols; c++){
			(code, span) := kbdcell(st.kbdlayer, rw, c);
			if(span <= 0)
				continue;
			kr := kbdkeyrect(rw, c, span);
			if(c > 0)
				st.frame.line(Point(kr.min.x, kr.min.y), Point(kr.min.x, kr.max.y),
					Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
			drawkey(st, rw*KbCols+c, kr, code);
		}
}

drawkey(st: ref State, i: int, kr: Rect, code: int)
{
	cx := kr.min.x + kr.dx()/2;
	# ack do down: 1 linha invertida na base (o "pressionado" do
	# teclado virtual, 2 px); depois do release fica a marca 10x2 da
	# ultima tecla (design §4.7).
	if(i == st.kbdack)
		st.frame.draw(Rect((kr.min.x+1, kr.max.y-2), (kr.max.x-1, kr.max.y)),
			st.black, nil, (0, 0));
	else if(i == st.kbdmark)
		st.frame.draw(Rect((cx-5, kr.max.y-4), (cx+5, kr.max.y-2)),
			st.black, nil, (0, 0));

	if(code == Kshift){
		# shift: chevron + haste desenhados (sem depender de glifo);
		# ativo = tecla invertida (estado inequivoco)
		col := st.black;
		if(st.kbdshift){
			st.frame.draw(Rect((kr.min.x+1, kr.min.y+1), (kr.max.x-1, kr.max.y-1)),
				st.black, nil, (0, 0));
			col = st.paper;
		}
		y0 := kr.min.y+16;
		st.frame.line(Point(cx-5, y0-2), Point(cx, y0-7),
			Draw->Endsquare, Draw->Endsquare, 1, col, (0, 0));
		st.frame.line(Point(cx, y0-7), Point(cx+5, y0-2),
			Draw->Endsquare, Draw->Endsquare, 1, col, (0, 0));
		st.frame.line(Point(cx, y0-6), Point(cx, y0+6),
			Draw->Endsquare, Draw->Endsquare, 1, col, (0, 0));
		return;
	}

	lab := "";
	f := st.f15;
	off := 11;		# teclas de 36 px (round 83): rotulo centrado
	case code {
	Kmode =>
		lab = "123";
		if(st.kbdlayer == 1)
			lab = "abc";
	Kspace =>
		lab = "espaço";
	Kenter =>
		lab = "retorno";
	Kdel =>
		lab = "del";
	* =>
		ch := code;
		if(st.kbdlayer == 0 && st.kbdshift && ch >= 'a' && ch <= 'z')
			ch -= 32;
		lab = runestr(ch);
		f = st.f19;
		off = 8;
	}
	w := f.width(lab);
	text(st, Point(cx - w/2, kr.min.y+off), st.black, f, lab);
}

#
# --- ficha 09 (ENERGIA) e ficha 01 (AMBIENTE) ao vivo ---------------------
#
# As duas nasceram do pedido "mostre o presente, nao a idade do passado":
# o carimbo saiu do layout e o dado passou a se atualizar sozinho, sob o
# throttle do topo.  A ficha 01 e' do YAML (dois metric), mas o conteudo e'
# lido de /dev/rtc e /dev/th quando ela esta' visivel; a ficha 09 e' um
# programa (como a 08): o YAML nao tem gauge nem perfil.
#

#
# --- ficha 01: ambiente ao vivo ---
#
# O desenho segue os dois "metric" do YAML (valor grande + detalhe), mas o
# valor vem de /dev/rtc e /dev/th.  Sem sensor mostra "-" -- nao inventa.
#
drawamb(st: ref State, r: Rect)
{
	# 1. relogio + data (do RTC; o relogio da regua vem do /dev/time)
	text(st, Point(r.min.x+2, r.min.y+4), st.black, st.f26, fit(st.f26, clockof(st.clkstr), r.dx()-4));
	s := st.clkdate;
	if(s == nil || s == ""){
		if(st.ambc != nil)
			s = datestr(st.ambc);
	}
	text(st, Point(r.min.x+2, r.min.y+36), st.black, st.f13, fit(st.f13, s, r.dx()-4));
	st.frame.line(Point(r.min.x+2, r.min.y+54), Point(r.max.x-2, r.min.y+54),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));

	# 2. temperatura e umidade (SHT40)
	temp := "-";
	hum := "-";
	if(st.ambt != nil){
		f := fields(st.ambt);
		if(len f >= 1)
			temp = celsius(f[0]) + " °C";
		if(len f >= 2)
			hum = f[1] + " %UR";
	}
	text(st, Point(r.min.x+2, r.min.y+66), st.black, st.f26, fit(st.f26, temp, r.dx()-4));
	text(st, Point(r.min.x+2, r.min.y+98), st.black, st.f13, fit(st.f13, hum, r.dx()-4));
	st.frame.line(Point(r.min.x+2, r.min.y+116), Point(r.max.x-2, r.min.y+116),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));

	# 3. rodape honesto: de onde vem e de quanto em quanto tempo
	text(st, Point(r.min.x+2, r.min.y+124), st.black, st.f13,
		fit(st.f13, "rtc " + onoffsens(st.ambc) + " · th " + onoffsens(st.ambt)
			+ " · 10 s", r.dx()-4));
}

onoffsens(s: string): string
{
	if(s == nil || s == "")
		return "ausente";
	return "ok";
}

# "23.5" -> "23,5" (virgula decimal, como o resto da lingua)
celsius(s: string): string
{
	i := indexof(s, '.');
	if(i < 0)
		return s;
	return s[0:i] + "," + s[i+1:];
}

# "2026-11-29 18:22:03" -> "sáb, 29 nov"
datestr(s: string): string
{
	if(len s < 10)
		return s;
	y := atoi(s[0:4]);
	mo := atoi(s[5:7]);
	d := atoi(s[8:10]);
	w := weekday(y, mo, d);
	names := array[] of {"dom", "seg", "ter", "qua", "qui", "sex", "sáb"};
	months := array[] of {"jan", "fev", "mar", "abr", "mai", "jun", "jul",
		"ago", "set", "out", "nov", "dez"};
	wn := "?";
	if(w >= 0 && w < len names)
		wn = names[w];
	mn := "?";
	if(mo >= 1 && mo <= len months)
		mn = months[mo-1];
	return sys->sprint("%s, %d %s", wn, d, mn);
}

# Sakamoto: 0 = domingo
weekday(y, m, d: int): int
{
	t := array[] of {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
	if(m < 1 || m > 12)
		return 0;
	if(m < 3)
		y--;
	return (y + y/4 - y/100 + y/400 + t[m-1] + d) % 7;
}

clockof(s: string): string
{
	if(s == nil || s == "")
		return "--:--";
	return s;
}

#
# --- ficha 09: energia ---
#
# Grade 2x2 da lingua (Col1/Row1 em cima, Col2/Row2 embaixo), com os quatro
# paineis do dado: bateria, tendencia, autonomia e perfil.  Cada painel tem
# a banda de rotulo em L1 (estrutura), o corpo em tinta L0 sobre papel L3,
# e o grafico usa L1 so' no eixo zero (que nao muda), para o parcial mono
# continuar valendo quando entra amostra nova.
#
statchrome(st: ref State, r: Rect, label: string, right: string)
{
	st.frame.draw(r, st.paper, nil, (0, 0));
	st.frame.draw(Rect((r.min.x, r.min.y), (r.max.x, r.min.y+BandH)), st.grey, nil, (0, 0));
	cut := array[] of {Point(r.max.x-Chamfer, r.min.y), Point(r.max.x, r.min.y),
		Point(r.max.x, r.min.y+Chamfer)};
	st.frame.fillpoly(cut, ~0, st.paper, (0, 0));
	st.frame.border(r, 1, st.black, (0, 0));
	st.frame.fillpoly(cut, ~0, st.paper, (0, 0));
	st.frame.line(Point(r.max.x-Chamfer, r.min.y), Point(r.max.x, r.min.y+Chamfer),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
	text(st, Point(r.min.x+7, r.min.y+1), st.black, st.f13, label);
	if(right != nil && right != "")
		textright(st, r.max.x-8, r.min.y+1, st.black, st.f13, fit(st.f13, right, r.dx()-40));
}

rowrect(k: int): Rect
{
	# a mesma grade da mesa: A e B em cima, C e D embaixo
	x0 := Margin;
	x1 := x0 + Col1;
	x2 := x1 + Gutter;
	x3 := x2 + Col2;
	y0 := RulerH + Margin;
	y1 := y0 + Row1;
	y2 := y1 + Gutter;
	y3 := y2 + Row2;
	case k {
	0 => return Rect((x0, y0), (x1, y1));
	1 => return Rect((x2, y0), (x3, y1));
	2 => return Rect((x0, y2), (x1, y3));
	3 => return Rect((x2, y2), (x3, y3));
	}
	return Rect((0, 0), (0, 0));
}

profbtnrect(i: int): Rect
{
	x := 252 + i*(ProfBtnW + 4);
	return Rect((x, ProfY), (x+ProfBtnW, ProfY+ProfBtnH));
}

statustxt(st: ref State): string
{
	case st.battst {
	"charging" => return "carregando";
	"discharging" => return "descarregando";
	"full" => return "cheia";
	"idle" => return "repouso";
	}
	return "ausente";
}

signedstr(v: int): string
{
	if(v > 0)
		return sys->sprint("+%d", v);
	return sys->sprint("%d", v);
}

drawenergy(st: ref State, r: Rect)
{
	a := rowrect(0);
	b := rowrect(1);
	c := rowrect(2);
	d := rowrect(3);

	# ---- A: bateria ---------------------------------------------------
	statchrome(st, a, "bateria", statustxt(st));
	# O estado ja' esta' escrito na banda ("descarregando"); a seta
	# desenhada em cima do rotulo encostava no texto (round 85).

	if(!st.battok){
		text(st, Point(a.min.x+7, a.min.y+BandH+8), st.black, st.f19, "sem bateria");
		text(st, Point(a.min.x+7, a.min.y+BandH+32), st.black, st.f13,
			"BQ27220 ausente em 0x55");
		text(st, Point(a.min.x+7, a.min.y+BandH+46), st.black, st.f13,
			"o resto da Mesa segue igual");
	}else{
		text(st, Point(a.min.x+7, a.min.y+BandH+2), st.black, st.f26,
			sys->sprint("%d%%", st.battpct));
		text(st, Point(a.min.x+7, a.min.y+BandH+32), st.black, st.f15,
			sys->sprint("%d / %d mAh", st.battrem, st.battfull));
		tenth := st.battemp % 10;
		if(tenth < 0)
			tenth = -tenth;
		text(st, Point(a.min.x+7, a.min.y+BandH+50), st.black, st.f13,
			fit(st.f13, sys->sprint("%d,%02d V · %s mA · %d,%d °C",
				st.battmv/1000, (st.battmv%1000)/10, signedstr(st.battma),
				st.battemp/10, tenth), a.dx()-14));
		text(st, Point(a.min.x+7, a.min.y+BandH+66), st.black, st.f13,
			fit(st.f13, sys->sprint("design %d mAh · flags 0x%.4x",
				st.battdes, st.battflags), a.dx()-14));
	}

	# ---- B: tendencia -------------------------------------------------
	(avg, n) := avgcurrent(st);
	bright := "";
	if(st.bn > 0)
		bright = sys->sprint("%d amostra", st.bn);
		if(st.bn != 1)
			bright += "s";
	statchrome(st, b, "tendência", bright);
	if(st.plot != nil){
		pr := Rect((PlotX, PlotY), (PlotX+PlotW, PlotY+PlotH));
		st.frame.draw(pr, st.plot, nil, (0, 0));
	}
	maxa := 0;
	for(i := 0; i < st.bn; i++){
		v := st.bsamp[(st.bhead + i) % Nsamp];
		if(v < 0)
			v = -v;
		if(v > maxa)
			maxa = v;
	}
	label := "sem amostras ainda";
	if(st.bn > 0)
		label = sys->sprint("pico %d mA · eixo 0", maxa);
	text(st, Point(b.min.x+7, b.min.y+BandH+PlotH+4), st.black, st.f13,
		fit(st.f13, label, b.dx()-14));

	# ---- C: autonomia -------------------------------------------------
	statchrome(st, c, "autonomia", nil);
	text(st, Point(c.min.x+7, c.min.y+BandH+2), st.black, st.f19, autonomiastr(st));
	if(n > 0)
		text(st, Point(c.min.x+7, c.min.y+BandH+26), st.black, st.f13,
			fit(st.f13, sys->sprint("média -%d mA em %d amostras", avg, n), c.dx()-14));
	else
		text(st, Point(c.min.x+7, c.min.y+BandH+26), st.black, st.f13,
			fit(st.f13, "sem corrente média (gauge ausente)", c.dx()-14));
	text(st, Point(c.min.x+7, c.min.y+BandH+42), st.black, st.f13,
		fit(st.f13, "ligado há " + uptimestr(st.uptimems), c.dx()-14));

	# ---- D: perfil ----------------------------------------------------
	prof := st.prof;
	if(prof == nil)
		prof = "?";
	statchrome(st, d, "perfil", prof);
	names := array[] of {"eco", "equil", "desem"};
	for(k := 0; k < 3; k++){
		br := profbtnrect(k);
		active := 0;
		if(st.prof != nil && st.prof == fullname(k))
			active = 1;
		if(active)
			st.frame.draw(br, st.black, nil, (0, 0));
		else
			st.frame.border(br, 1, st.black, (0, 0));
		col := st.black;
		if(active)
			col = st.paper;
		w := 0;
		if(st.f13 != nil)
			w = st.f13.width(names[k]);
		text(st, Point(br.min.x+(ProfBtnW-w)/2, br.min.y+10), col, st.f13, names[k]);
	}
	hint := "cpu · beat · wake · refresh";
	if(st.proferr != nil)
		hint = st.proferr;
	text(st, Point(d.min.x+7, ProfY+ProfBtnH+4), st.black, st.f13,
		fit(st.f13, hint, d.dx()-14));
}

profidx(name: string): int
{
	for(i := 0; i < 3; i++)
		if(fullname(i) == name)
			return i;
	if(name == "eco" || name == "economico")
		return 0;
	if(name == "equil" || name == "bal" || name == "equilibrado")
		return 1;
	if(name == "desem" || name == "perf" || name == "desempenho")
		return 2;
	return -1;
}

fullname(i: int): string
{
	names := array[] of {"econômico", "equilibrado", "desempenho"};
	if(i < 0 || i >= len names)
		return "";
	return names[i];
}

#
# --- ficha 06 (SISTEMA) ---------------------------------------------------
#
# A lista de ajustes do design (out/vl-sistema.png): som, bateria,
# memoria e sobre em linhas de 32 px -- o alvo e' a linha inteira,
# 384x32 >= 32 px.  So' "som" e "sobre" tem acao; bateria e memoria sao
# linhas de leitura, como o RTC do mockup.  "orientacao" e "escala" ainda
# nao tem consumidor: ficam no rodape como "em breve", sem alvo.
#
# Tudo em L0 sobre L3: o toggle e' um parcial de tinta (caixa 16x16 +
# marca).  Ligado = caixa invertida (cheia) com a marca em papel e o
# texto "ligado"; desligado = caixa vazia e "desligado" (R18: o estado
# nao depende so' da posicao de um switch nem do som).
#
sysrowrect(r: Rect, i: int): Rect
{
	y := r.min.y + i*SysRowH;
	return Rect((r.min.x, y), (r.max.x, y+SysRowH));
}

sysrowline(st: ref State, rr: Rect)
{
	st.frame.line(Point(rr.min.x, rr.max.y-1), Point(rr.max.x, rr.max.y-1),
		Draw->Endsquare, Draw->Endsquare, 0, st.black, (0, 0));
}

drawsystem(st: ref State, r: Rect, ws: ref Workspace)
{
	# 1. som: caixa de marca + texto.  A linha inteira alterna (4.6).
	rr := sysrowrect(r, 0);
	sysrowline(st, rr);
	text(st, Point(rr.min.x+2, rr.min.y+8), st.black, st.f15, "som");
	on := st.sound != 0;
	bx := r.max.x - 18;
	by := rr.min.y + 8;
	if(st.f13 != nil)
		textright(st, bx-8, rr.min.y+9, st.black, st.f13, onoffstr(st.sound));
	if(on){
		st.frame.draw(Rect((bx, by), (bx+16, by+16)), st.black, nil, (0, 0));
		st.frame.line(Point(bx+4, by+4), Point(bx+12, by+12),
			Draw->Endsquare, Draw->Endsquare, 1, st.paper, (0, 0));
		st.frame.line(Point(bx+12, by+4), Point(bx+4, by+12),
			Draw->Endsquare, Draw->Endsquare, 1, st.paper, (0, 0));
	}else
		st.frame.border(Rect((bx, by), (bx+16, by+16)), 1, st.black, (0, 0));

	# 2. memoria (do YAML; o painel 06 da mesa continua o resumo)
	rr = sysrowrect(r, 1);
	sysrowline(st, rr);
	text(st, Point(rr.min.x+2, rr.min.y+8), st.black, st.f15, "memória");
	textright(st, r.max.x-2, rr.min.y+9, st.black, st.f13,
		fit(st.f13, st.mdmem + " · ligado " + st.mduptime, 280));

	# 3. sobre: abre a ficha 07; o chevron e' desenhado, nao glifo
	rr = sysrowrect(r, 2);
	sysrowline(st, rr);
	text(st, Point(rr.min.x+2, rr.min.y+8), st.black, st.f15, "sobre");
	cx := r.max.x - 10;
	cy := rr.min.y + 16;
	st.frame.line(Point(cx-4, cy-5), Point(cx, cy),
		Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
	st.frame.line(Point(cx, cy), Point(cx-4, cy+5),
		Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
	textright(st, cx-10, rr.min.y+9, st.black, st.f13, fit(st.f13, aboutver(st), 60));

	# rodape: a ficha "energia" e' DO ICONE da bateria, nao da lombada
	# (round 85); nada de "pestana 09".
	text(st, Point(r.min.x+2, r.min.y + SysRows*SysRowH + 4), st.black, st.f13,
		fit(st.f13, sys->sprint("orientação %s · escala %s · energia: ícone da régua",
			cfgdef(st.orientacao, "retrato"), cfgdef(st.escala, "1.0")), r.dx()-4));
}

sysmem(ws: ref Workspace): string
{
	for(l := ws.tiles; l != nil; l = tl l){
		(main, rest) := splitfirst((hd l).source, '|');
		rest = trim(rest);
		if(rest == "")
			continue;
		out := "";
		for(sl := splitall(rest, ';'); sl != nil; sl = tl sl){
			if(out != "")
				out += " · ";
			out += trim(hd sl);
		}
		if(out != "")
			return out;
	}
	return "-";
}

aboutver(st: ref State): string
{
	ws := wsat(st, 6);	# ficha 07 "sobre"
	if(ws == nil)
		return "-";
	v := "";
	for(l := ws.tiles; l != nil; l = tl l)
		v = (hd l).source;
	v = trim(v);
	if(v == "")
		return "-";
	return v;
}


#
# --- lombada 24 -----------------------------------------------------------
#

# A base da lombada (round 83): papel, "indice" ou "< mesa", os divisores
# e os numeros das 9 pestanas.  Montada uma vez em image (400x24) e blitada
# no compose; a pestana corrente invertida e' desenhada por cima em 3 draws.
# Antes eram ~30 draws por compose.
drawlombadabase(st: ref State)
{
	st.frame.draw(Rect((0, 0), (W, 1)), st.black, nil, (0, 0));
	if(st.lbview == 0){
		for(j := 0; j < 3; j++)
			st.frame.draw(Rect((8, 6+j*3), (20, 8+j*3)), st.black, nil, (0, 0));
		text(st, Point(26, 4), st.black, st.f15, "índice");
	}else{
		# voltar NOMEIA o destino: "‹ mesa" (o chevron e' desenhado,
		# nao depende de glifo na fonte)
		st.frame.line(Point(13, 4), Point(7, 12),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(7, 12), Point(13, 20),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		text(st, Point(19, 4), st.black, st.f15, "mesa");
	}
	for(k := 0; k < Ntab; k++){
		x := TabX0 + k*TabW;
		num := sys->sprint("%.2d", k+1);
		w := 12;
		if(st.fmono != nil)
			w = st.fmono.width(num);
		text(st, Point(x + (TabW-w)/2, 5), st.black, st.fmono, num);
	}
	for(i := 0; i <= Ntab; i++){
		x := TabX0 + i*TabW;
		if(x > W)
			break;
		st.frame.draw(Rect((x, 2), (x+1, 24)), st.black, nil, (0, 0));
	}
}

drawlombada(st: ref State, inficha: int)
{
	r := Rect((0, LombadaY), (W, H));
	if(st.lb != nil && inficha >= 0 && inficha < len st.lb && st.lb[inficha] != nil)
		st.frame.draw(r, st.lb[inficha], nil, (0, 0));
	else{
		# reserva (sem as bases): o desenho direto
		st.frame.draw(Rect((0, LombadaY-1), (W, LombadaY)), st.black, nil, (0, 0));
		st.frame.draw(r, st.paper, nil, (0, 0));
		drawlombadaold(st, inficha);
	}

	# pestana corrente: invertida (2 draws + o numero em papel)
	cur := st.focus;
	if(st.view == ViewFicha)
		cur = st.ws;
	if(cur >= 0 && cur < Ntab){
		x := TabX0 + cur*TabW;
		st.frame.draw(Rect((x+1, LombadaY), (x+TabW, H)), st.black, nil, (0, 0));
		num := sys->sprint("%.2d", cur+1);
		w := 12;
		if(st.fmono != nil)
			w = st.fmono.width(num);
		text(st, Point(x + (TabW-w)/2, LombadaY+5), st.paper, st.fmono, num);
	}
	if(st.ackkind == TgtBack)
		st.frame.draw(Rect((19, LombadaY+21), (19+st.f15.width("mesa"), LombadaY+23)),
			st.black, nil, (0, 0));
}

# O desenho antigo da lombada (reserva, sem as bases cacheadas).
drawlombadaold(st: ref State, inficha: int)
{
	if(!inficha){
		for(j := 0; j < 3; j++)
			st.frame.draw(Rect((8, LombadaY+6+j*3), (20, LombadaY+8+j*3)), st.black, nil, (0, 0));
		text(st, Point(26, LombadaY+4), st.black, st.f15, "índice");
	}else{
		st.frame.line(Point(13, LombadaY+4), Point(7, LombadaY+12),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		st.frame.line(Point(7, LombadaY+12), Point(13, LombadaY+20),
			Draw->Endsquare, Draw->Endsquare, 1, st.black, (0, 0));
		text(st, Point(19, LombadaY+4), st.black, st.f15, "mesa");
	}
	for(k := 0; k < Ntab; k++){
		x := TabX0 + k*TabW;
		num := sys->sprint("%.2d", k+1);
		w := 12;
		if(st.fmono != nil)
			w = st.fmono.width(num);
		text(st, Point(x + (TabW-w)/2, LombadaY+5), st.black, st.fmono, num);
	}
	for(i := 0; i <= Ntab; i++){
		x := TabX0 + i*TabW;
		if(x > W)
			break;
		st.frame.draw(Rect((x, LombadaY+2), (x+1, H-1)), st.black, nil, (0, 0));
	}
}

drawack(st: ref State)
{
	# a pestana pressionada inverte uma linha (R18).  Selecionada e'
	# preta: a linha e' papel; nao selecionada e' papel: a linha e'
	# preta.  Nos dois casos o destino e' L0/L3 (parcial).
	k := st.acki;
	if(k < 0 || k >= Ntab)
		return;
	cur := st.focus;
	if(st.view == ViewFicha)
		cur = st.ws;
	x := TabX0 + k*TabW;
	if(k == cur)
		st.frame.draw(Rect((x+5, H-5), (x+TabW-5, H-3)), st.paper, nil, (0, 0));
	else
		st.frame.draw(Rect((x+5, H-5), (x+TabW-5, H-3)), st.black, nil, (0, 0));
}

#
# --- /mnt/mesa ------------------------------------------------------------
#

mkctl(st: ref State)
{
	if(sys->bind("#s", "/mnt/mesa", Sys->MBEFORE) < 0){
		sys->fprint(sys->fildes(2), "mesa: bind #s /mnt/mesa: %r (sem ctl)\n");
		return;
	}
	fstatus := sys->file2chan("/mnt/mesa", "status");
	fctl := sys->file2chan("/mnt/mesa", "ctl");
	fterm := sys->file2chan("/mnt/mesa", "term");
	if(fstatus == nil || fctl == nil || fterm == nil){
		sys->fprint(sys->fildes(2), "mesa: file2chan /mnt/mesa: %r\n");
		return;
	}
	st.termio = fterm;
	spawn ctlserver(fstatus, fctl, st.ctlch, st.statch);
	# a saida do comando do terminal chega por /mnt/mesa/term: o sh
	# redireciona fd 1 e fd 2 para ca' (o kernel nao tem #|, ver §77)
	spawn termserver(fterm, st.termch);
}

ctlserver(fstatus, fctl: ref Sys->FileIO, ctlch: chan of (string, chan of string),
	statch: chan of (chan of string))
{
	for(;;){
		alt {
		(off, count, nil, rc) := <-fstatus.read =>
			if(rc != nil){
				req := chan of string;
				statch <-= req;
				s := <-req;
				d := array of byte s;
				if(off > len d)
					d = nil;
				else
					d = d[off:];
				if(len d > count)
					d = d[0:count];
				rc <-= (d, nil);
			}
		(nil, nil, nil, rc) := <-fstatus.write =>
			if(rc != nil)
				rc <-= (0, "read only");
		(off, nil, nil, rc) := <-fctl.read =>
			if(rc != nil){
				# so' a primeira leitura devolve o ajuda; senao o
				# `cat /mnt/mesa/ctl` (arquivo de tamanho 0) leria
				# em laco e inundaria o console.
				if(off == 0)
					rc <-= (array of byte "mesa ctl: escreva um comando (workspace N, next, previous, reload, keyboard, sound, refresh)\n", nil);
				else
					rc <-= (nil, nil);
			}
		(nil, d, nil, wc) := <-fctl.write =>
			if(wc != nil){
				req := chan of string;
				ctlch <-= (string d, req);
				e := <-req;
				if(e != nil)
					wc <-= (0, e);
				else
					wc <-= (len d, nil);
			}
		}
	}
}

docmd(st: ref State, cmd: string): string
{
	for(;;){
		i := indexof(cmd, '\n');
		if(i < 0)
			break;
		line := trim(cmd[0:i]);
		cmd = cmd[i+1:];
		if(line != ""){
			e := docmd1(st, line);
			if(e != nil)
				return e;
		}
	}
	cmd = trim(cmd);
	if(cmd == "")
		return nil;
	return docmd1(st, cmd);
}

docmd1(st: ref State, c: string): string
{
	f := fields(c);
	if(len f == 0)
		return nil;
	verb := f[0];
	case verb {
	"workspace" =>
		if(len f < 2)
			return "mesa: workspace exige 1..9";
		n := atoi(f[1]);
		if(n < 1 || n > Nslot)
			return "mesa: workspace fora de 1..9";
		openws(st, n-1);
		redraw(st, "ctl");
		return nil;
	"next" =>
		if(navws(st, 1))
			redraw(st, "ctl");
		return nil;
	"previous" =>
		if(navws(st, -1))
			redraw(st, "ctl");
		return nil;
	"open" or "ficha" =>
		n := st.focus;
		if(st.view == ViewFicha)
			n = st.ws;
		openws(st, n);
		redraw(st, "ctl");
		return nil;
	"close" or "mesa" =>
		closeficha(st);
		redraw(st, "ctl");
		return nil;
	"focus" =>
		if(len f < 2)
			return "mesa: focus exige 01..09";
		n := atoi(f[1]);
		if(n < 1 || n > Ntab || !isvisible(n-1))
			return "mesa: focus so' 01, 02, 03 ou 06";
		st.focus = n-1;
		st.mesafocus = n-1;
		redraw(st, "ctl");
		return nil;
	"reload" =>
		(cfg, err) := mesa->readconfig("/etc/mesa.yaml");
		if(err != nil){
			sys->fprint(sys->fildes(2), "mesa: reload: %s (mantendo a anterior)\n", err);
			return "mesa: reload falhou: " + err;
		}
		st.cfg = cfg;
		buildwstab(st);
		if(wsat(st, st.ws) == nil && st.ws != TermWs)
			st.ws = 0;
		if(!isvisible(st.focus))
			st.focus = 0;
		if(!isvisible(st.mesafocus))
			st.mesafocus = 0;
		st.reloads++;
		st.fullnext = 1;
		sys->print("mesa: reload ok (%d workspaces)\n", st.nws);
		redraw(st, "reload");
		return nil;
	"keyboard" =>
		kbdset(st, 1 - st.keyboard, "ctl");
		return nil;
	"term" =>
		# executa na ficha 08 pelo ctl (sem toque):
		#   echo 'term cat /dev/time' > /mnt/mesa/ctl
		i := indexof(c, ' ');
		if(i < 0)
			return "mesa: term <comando>";
		rest := trim(c[i+1:]);
		if(rest == "")
			return "mesa: term <comando>";
		openws(st, TermWs);
		termstart(st, rest);
		return nil;
	"sound" =>
		if(len f < 2)
			return "mesa: sound on|off";
		on := -1;
		if(f[1] == "on")
			on = 1;
		else if(f[1] == "off")
			on = 0;
		else
			return "mesa: sound on|off";
		# o som e' o global do kernel: o ctl e a ficha 06 escrevem
		# no mesmo lugar (/dev/buttonsctl), nao num estado da Mesa.
		if(kernelsetsound(st, on) < 0)
			return "mesa: /dev/buttonsctl indisponivel";
		statewrite(st);		# round 84: o ctl tambem persiste no /data
		if(issystem(st))
			redraw(st, "ctl");
		return nil;
	"profile" or "perfil" =>
		if(len f < 2){
			readprofile(st);
			return "mesa: perfil " + st.prof;
		}
		if(!setprofile(st, profidx(f[1])))
			return "mesa: perfil desconhecido (eco|equilibrado|desempenho)";
		redraw(st, "ctl");
		return nil;
	"energy" or "energia" =>
		openws(st, EnergyWs);
		redraw(st, "ctl");
		return nil;
	"refresh" or "full" =>
		st.forcerefresh = 1;
		redraw(st, "ctl");
		return nil;
	"stats" =>
		sys->print("mesa: %s", statusstr(st));
		return nil;
	}
	return "mesa: comando desconhecido: " + c;
}

statusstr(st: ref State): string
{
	ws := st.ws;
	if(st.view == ViewMesa)
		ws = st.focus;
	reg := "2 tons";
	w := wsat(st, ws);
	if(w != nil){
		if(w.id == "07")
			reg = "4 tons";
		for(l := w.tiles; l != nil; l = tl l)
			if((hd l).ctype == "photo")
				reg = "4 tons";
	}
	disp := "none";
	if(st.regime == RdPartial)
		disp = "partial";
	else if(st.regime == RdFull)
		disp = "full";
	else if(st.regime == Rdraw)
		disp = "epd";		# quem decide o parcial/full e' o epd.c
	viewname := "ficha";
	if(st.view == ViewMesa)
		viewname = "mesa";
	bok := "ausente";
	if(st.battok)
		bok = "ok";
	stt := "";
	if(st.battst != nil)
		stt = st.battst;
	pn := "";
	if(st.prof != nil)
		pn = st.prof;
	return sys->sprint(
		"workspace %s\nname %s\nfocus %s\nview %s\ndisplay %s\nregime %s\n" +
		"changed -\nbands -\nrect -\npartials -\ncommits %d\n" +
		"keyboard %d\nsound %d\npointer %d\nbuttons %d\nlog %d\n" +
		"scroll %d/%d\nclock %s\nconfig /etc/mesa.yaml\nreloads %d\n" +
		"kbdlayer %d\nkbdshift %d\nnote %d/%d\nnota %s\n" +
		"term %d/%d busy %d cmd %d/%d hist %d/%d scroll %d\ntermcmd %s\n" +
		"bateria %s pct %d mv %d ma %d cap %d/%d design %d temp %d flags 0x%.4x\n" +
		"bateria_status %s amostras %d\nperfil %s uptime %dms saved %d\n" +
		"pend %d coalesced_total %d janela %d\n",
		wsid(ws), wsname(st, ws), wsid(st.focus),
		viewname, disp, reg, st.commits,
		st.keyboard, st.sound, st.pointer, st.buttons, st.logok,
		st.scroll[st.ws], scrollmax(st), nowclock(), st.reloads,
		st.kbdlayer, st.kbdshift, st.noten, KbMax, st.note,
		st.tn, TermMax, st.tbusy, st.tinn, TermCmdMax, st.thpos, st.thn,
		st.scroll[TermWs], st.tin,
		bok, st.battpct, st.battmv, st.battma,
		st.battrem, st.battfull, st.battdes, st.battemp, st.battflags,
		stt, st.bn, pn, st.uptimems, st.saved,
		st.pend, st.ncoal, WinInk);
}

#
# --- texto e utilidades ---------------------------------------------------
#

covered(st: ref State, f: ref Font, r: int): int
{
	# ASCII imprimivel: coberto POR CONSTRUCAO nos /fonts/mesa/* (as fontes
	# da lingua sao geradas junto com a Mesa).  Sondar cada rune custava um
	# readpixels de 64x32 por (fonte,rune) -- e readpixels e' uma chamada
	# que BLOQUEIA no port (release/acquire do Dis: ~20 ms no silicio), o
	# que fazia o primeiro frame gastar segundos so' em cobertura.  O probe
	# fica para r >= 0x80, que e' onde um glifo pode faltar de verdade
	# (acentos, °, ⚙, ✓, ‹, ↑) e onde o aviso de U+FFFD importa.
	if(r >= 16r20 && r < 16r7F)
		return 1;		# st.nrune quem conta e' o utf8()
	h := (r*7 + len f.name) & (Ncov-1);
	k := -1;
	for(i := 0; i < Ncov; i++){
		j := (h + i) & (Ncov-1);
		if(st.covo[j] == 0){
			k = j;
			break;
		}
		if(st.covr[j] == r && st.covf[j] == f.name)
			return st.covo[j] == 1;
	}
	ok := testrune(st, f, r);
	st.probes++;
	if(k >= 0){
		st.covf[k] = f.name;
		st.covr[k] = r;
		st.covo[k] = 1 + (1-ok);
	}
	return ok;
}

testrune(st: ref State, f: ref Font, r: int): int
{
	if(st.probe == nil){
		st.probe = st.display.newimage(Rect((0,0),(64,32)), Draw->GREY8, 0, Draw->White);
		if(st.probe == nil)
			return 1;
	}
	st.probe.draw(st.probe.r, st.display.white, nil, (0, 0));
	refs := runestr(16r10FFFE);
	one := runestr(r);
	st.probe.text(Point(0, 0), st.display.black, (0, 0), f, refs);
	st.probe.text(Point(32, 0), st.display.black, (0, 0), f, one);
	bpl := draw->bytesperline(st.probe.r, st.probe.depth);
	buf := array[bpl*32] of byte;
	if(st.probe.readpixels(st.probe.r, buf) < 0)
		return 1;
	for(y := 0; y < 32; y++)
		for(x := 0; x < 32; x++)
			if(buf[y*bpl+x] != buf[y*bpl+32+x])
				return 1;
	return 0;
}

seen(st: ref State, r: int): int
{
	for(l := st.seen; l != nil; l = tl l)
		if(hd l == r)
			return 1;
	return 0;
}

runestr(c: int): string
{
	s := "";
	s[len s] = c;
	return s;
}

utf8(st: ref State, f: ref Font, s: string, where: string): string
{
	if(s == nil || len s == 0)
		return s;
	# Caminho rapido: se todo byte tem glifo, devolve a PROPRIA string --
	# nada de montar `out' byte a byte (era uma alocacao por caractere em
	# cada texto de cada frame).
	bad := 0;
	for(i := 0; i < len s; i++){
		st.nrune++;
		if(!covered(st, f, int s[i]))
			bad = 1;
	}
	if(!bad)
		return s;
	out := "";
	for(j := 0; j < len s; j++){
		r := int s[j];
		if(covered(st, f, r)){
			out[len out] = r;
			continue;
		}
		st.nmiss++;
		if(!seen(st, r)){
			st.seen = r :: st.seen;
			sys->fprint(sys->fildes(2), "mesa: %s: U+%.4ux ausente em %s; usando U+FFFD\n",
				where, r, f.name);
		}
		out[len out] = 16rFFFD;
	}
	return out;
}

text(st: ref State, p: Point, col: ref Image, f: ref Font, s: string)
{
	if(f == nil || s == nil || len s == 0)
		return;
	t0 := nowms();
	u := utf8(st, f, s, "texto");
	t1 := nowms();
	st.frame.text(p, col, (0, 0), f, u);
	dbgutf8 += t1 - t0;
	dbgdraw += nowms() - t1;
	dbgn++;
}

textright(st: ref State, x, y: int, col: ref Image, f: ref Font, s: string)
{
	if(f == nil || s == nil || len s == 0)
		return;
	s = utf8(st, f, s, "texto");
	st.frame.text(Point(x - f.width(s), y), col, (0, 0), f, s);
}

fit(f: ref Font, s: string, maxw: int): string
{
	if(f == nil || s == nil)
		return "";
	if(maxw <= 0)
		return "";
	t0 := nowms();
	w := f.width(s);
	dbgfit += nowms() - t0;
	if(w <= maxw)
		return s;
	n := len s;
	while(n > 0){
		n--;
			if(f.width(s[0:n] + "...") <= maxw)
			return s[0:n] + "...";
	}
	return "";
}

upper(s: string): string
{
	if(s == nil)
		return "";
	out := "";
	for(i := 0; i < len s; i++){
		c := int s[i];
		if(c >= 'a' && c <= 'z')
			c -= 32;
		else if(c >= 16rE0 && c <= 16rFE && c != 16rF7)
			c -= 32;
		out[len out] = c;
	}
	return out;
}

trim(s: string): string
{
	i := 0;
	while(i < len s && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
		i++;
	n := len s;
	while(n > i && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r'))
		n--;
	return s[i:n];
}

fields(s: string): array of string
{
	out := array[8] of string;
	n := 0;
	i := 0;
	while(i < len s && n < len out){
		while(i < len s && (s[i] == ' ' || s[i] == '\t'))
			i++;
		if(i >= len s)
			break;
		j := i;
		while(j < len s && s[j] != ' ' && s[j] != '\t')
			j++;
		out[n++] = s[i:j];
		i = j;
	}
	return out[0:n];
}

indexof(s: string, c: int): int
{
	for(i := 0; i < len s; i++)
		if(int s[i] == c)
			return i;
	return -1;
}

splitfirst(s: string, sep: int): (string, string)
{
	for(i := 0; i < len s; i++)
		if(int s[i] == sep)
			return (s[0:i], s[i+1:len s]);
	return (s, "");
}

splitall(s: string, sep: int): list of string
{
	l: list of string;
	start := 0;
	for(i := 0; i <= len s; i++){
		if(i == len s || int s[i] == sep){
			part := s[start:i];
			if(part != "")
				l = appendstr(l, part);
			start = i+1;
		}
	}
	return l;
}

appendstr(l: list of string, s: string): list of string
{
	if(l == nil)
		return s :: nil;
	return hd l :: appendstr(tl l, s);
}

atoi(s: string): int
{
	i := 0;
	neg := 0;
	if(i < len s && (s[i] == '-' || s[i] == '+')){
		neg = s[i] == '-';
		i++;
	}
	v := 0;
	for(; i < len s; i++){
		if(s[i] < '0' || s[i] > '9')
			break;
		v = v*10 + (s[i]-'0');
	}
	if(neg)
		v = -v;
	return v;
}

#
# --- hora de parede e data (round 85) -------------------------------------
#
# O relogio da regua vem do /dev/time, que o kernel acerta pelo PCF8563 no
# boot (rtcsetclock, round 85).  Sem RTC valido o /dev/time fica no uptime
# (epoch ~0): nesse caso a regua mostra "--:--" em vez de 00:00 -- um
# relogio que diz a hora errada e' pior que um travessao.  A data dos
# paineis e' derivada do MESMO epoch (sem I2C no compose).
#
ClkMin:		con 1577836800;	# 2020-01-01: abaixo disso nao e' hora de parede

nowepoch(): int
{
	fd := sys->open("/dev/time", Sys->OREAD);
	if(fd == nil)
		return -1;
	buf := array[64] of byte;
	n := sys->read(fd, buf, len buf);
	if(n <= 0)
		return -1;
	v := big 0;
	digits := 0;
	for(i := 0; i < n && i < len buf; i++){
		c := int buf[i];
		if(c < '0' || c > '9')
			break;
		v = v*big 10 + big (c - '0');
		digits++;
	}
	if(digits == 0)
		return -1;
	sec := int (v / big 1000000);
	if(sec < ClkMin)
		return -1;
	return sec;
}

hmof(sec: int): string
{
	return sys->sprint("%.2d:%.2d", (sec/3600)%24, (sec/60)%60);
}

nowclock(): string
{
	sec := nowepoch();
	if(sec < 0)
		return "--:--";
	return hmof(sec);
}

# Le' o relogio UMA vez e atualiza os dois textos (hora e data).  Chamado
# no init e quando o minuto vira (EvClock); o compose so' le'.
clocktick(st: ref State)
{
	sec := nowepoch();
	if(sec < 0){
		st.clkstr = "--:--";
		st.clkdate = nil;
		st.clkvalid = 0;
		return;
	}
	st.clkstr = hmof(sec);
	st.clkdate = datesecstr(sec);
	st.clkvalid = 1;
}

# civil from days (Hinnant): epoch -> (ano, mes, dia)
dateof(sec: int): (int, int, int)
{
	z := sec / 86400 + 719468;
	era := z / 146097;
	doe := z - era*146097;
	yoe := (doe - doe/1460 + doe/36524 - doe/146096) / 365;
	y := yoe + era*400;
	doy := doe - (365*yoe + yoe/4 - yoe/100);
	mp := (5*doy + 2) / 153;
	d := doy - (153*mp + 2)/5 + 1;
	mo := mp + 3;
	if(mp >= 10)
		mo = mp - 9;
	if(mo <= 2)
		y++;
	return (y, mo, d);
}

# "sáb, 29 nov" a partir do epoch
datesecstr(sec: int): string
{
	(y, mo, d) := dateof(sec);
	names := array[] of {"dom", "seg", "ter", "qua", "qui", "sex", "sáb"};
	months := array[] of {"jan", "fev", "mar", "abr", "mai", "jun", "jul",
		"ago", "set", "out", "nov", "dez"};
	wn := "?";
	w := weekday(y, mo, d);
	if(w >= 0 && w < len names)
		wn = names[w];
	mn := "?";
	if(mo >= 1 && mo <= len months)
		mn = months[mo-1];
	return sys->sprint("%s, %d %s", wn, d, mn);
}

abs(v: int): int
{
	if(v < 0)
		return -v;
	return v;
}
