#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "version.h"

#define	MAXCONF	32
#define	IRAM_TOP		0x403E0000
/* 64 KB no topo do D/IRAM, abaixo do cache de dados (ver mem.h) */

/*
 * Modulo Dis inicial.  O shell e' o alvo do bring-up no silicio; o wm
 * (que hoje para no bug conhecido do about/spawn) pode ser iniciado a
 * mao do shell:  wm
 * Para voltar ao demo grafico no boot, compile com
 *   make image INITMOD=\"/dis/wm/wm.dis\"
 */
#ifndef INITMOD
#define	INITMOD	"/dis/sh.dis"
#endif

/*
 * O bootloader da IDF exige um esp_app_desc_t (256 bytes, magic 0xABCD5432)
 * no inicio do primeiro segmento da imagem.
 */
typedef struct {
	ulong	magic_word;
	ulong	secure_version;
	ulong	reserv1[2];
	char		version[32];
	char		project_name[32];
	char		time[16];
	char		date[16];
	char		idf_ver[32];
	uchar		app_elf_sha256[32];
	ulong	reserv2[20];
} esp_app_desc_t;

__attribute__((section(".app_desc"), used))
static const esp_app_desc_t app_desc = {
	.magic_word = 0xABCD5432,
	.version = "inferno-esp32s3",
	.project_name = "inferno",
	.time = "00:00:00",
	.date = "Nov 05 2026",
	.idf_ver = "v5.5.6",
};

Mach	Mach0;
Mach	*m = (Mach*)MACHADDR;
Proc	*up = 0;
Conf	conf;

char	*confname[MAXCONF];
char	*confval[MAXCONF];
int	nconf;

ulong	kerndate = 0;

static void
poolsizeinit(void)
{
	ulong nb;
	int chunk;

	nb = conf.npage*BY2PG;
	chunk = psramok ? 64*1024 : 16*1024;
	poolsize(mainmem, nb, 0);
	if(!psramok){
		/* DRAM apertada (~148 KB): um pool so', como antes.  Separar
		 * mainmem/heapmem aqui estoura a memoria (cada pool guarda os
		 * seus chunks e nao ha compactacao entre pools: "no free
		 * Blocks").  O preco e' o GC poder varrer alocacoes do kernel
		 * (o bug abaixo), que so' aparece com draw/wm -- e sem PSRAM
		 * nao ha memoria para o wm mesmo. */
		heapmem = mainmem;
		poolsize(imagmem, 64*1024, 0);
		poolsetchunk(mainmem, 16*1024);
		poolsetchunk(imagmem, 16*1024);
		return;
	}
	/* O heap do Dis precisa de um Pool PROPRIO.  O GC (libinterp/gc.c:
	 * rungc) percorre todos os blocos de heapmem e trata cada um como
	 * um Heap (Type* em +8), chamando t->free(h, 1) nos que estao na
	 * cor do sweep.  Com `heapmem = mainmem' ele varria tambem as
	 * pilhas do Dis, Prog, Chan e nomes do kernel, cujo conteudo nao e'
	 * um Heap: o "Type" era lixo e o callx0 saltava para 0xff ->
	 * EXCCAUSE 20 (fetch proibido pelo atributo de cache).  Era o crash
	 * que aparecia no wm/about (docs/port-plan.md §52).
	 *
	 * mainmem e heapmem disputam o mesmo xalloc; cada um pode chegar ao
	 * total, como antes (o teto e' so' um limite de arena por pool). */
	poolsize(heapmem, nb, 0);
	/* Com PSRAM sobra memoria: o imagmem (memimage/Draw) pode passar dos
	 * 64 KB que bastavam para o console. */
	poolsize(imagmem, 2*1024*1024, 0);
	/* Chunks pequenos demais fazem o pool crescer em pedacos de xalloc e
	 * fragmentam; grandes demais pegam espaco de uma vez.  Com 8 MB de
	 * PSRAM, 64 KB. */
	poolsetchunk(mainmem, chunk);
	poolsetchunk(heapmem, chunk);
	poolsetchunk(imagmem, 16*1024);
}

/* tamanho de cada banco em bytes (xinit() reescreve npage0/npage1 com o
 * endereco final, entao guardamos os tamanhos para o print do boot) */
ulong	bank0bytes, bank1bytes;

void
confinit(void)
{
	extern char end[];
	ulong base;

	/*
	 * Pools do Dis.  A PSRAM (quando o init deu certo) vira o banco
	 * grande; a DRAM continua como banco menor.  xinit() soma os dois
	 * (um xhole por banco) e o alocador enxerga tudo como um pool so'.
	 *
	 * Sem PSRAM cai no arranjo antigo: um unico banco na janela D do
	 * D/IRAM (0x3FC88000-0x3FCF0000), com o framebuffer fixo logo
	 * abaixo da pilha.
	 *
	 * A janela I (0x40378000-0x403E0000) e' o MESMO silicio com offset
	 * 0x6F0000: somar as duas contagens duplica memoria e joga o pool
	 * em cima do .data/.bss (ver docs/port-plan.md §45.2).  Acima de
	 * 0x3FCF0000 esta' o cache de dados de 64 KB, tambem fora do pool.
	 */
	base = PGROUND((ulong)end);

	if(psramok){
		/* banco 0: DRAM livre (o framebuffer foi para a PSRAM) */
		conf.base0 = base;
		conf.npage0 = (DRAM_TOP - KSTACK_RESERVE - base)/BY2PG;
		/* banco 1: PSRAM, depois dos 128 KB do framebuffer */
		conf.base1 = PSRAM_POOL_BASE;
		conf.npage1 = PSRAM_POOL_SIZE/BY2PG;
		conf.topofmem = PSRAM_MAP_BASE + PSRAM_MAP_SIZE;
	}else{
		conf.base0 = 0;
		conf.npage0 = 0;
		conf.base1 = base;
		conf.npage1 = (DRAM_TOP - KSTACK_RESERVE - screenmemsize() - base)/BY2PG;
		conf.topofmem = DRAM_TOP;
	}

	bank0bytes = conf.npage0*BY2PG;
	bank1bytes = conf.npage1*BY2PG;
	conf.npage = conf.npage0 + conf.npage1;
	conf.ialloc = (conf.npage*BY2PG)/100;
	/*
	 * Procs: cada um custa sizeof(Proc) (~3 KB, quase tudo errlab[30])
	 * no pool, mais KSTACK (8 KB) quando criado.  Com PSRAM ha' folga
	 * para o wm, o kproc do touch e os `spawn` dos clientes; sem PSRAM
	 * o pool de ~148 KB mal cabe o console e fica em 8, como antes.
	 *
	 * O valor 8 estourava com o touch: o kproc a mais esgotava a tabela
	 * e o `newproc` do startinput do wm travava em "no procs" (o wm tem
	 * varios spawns: ptrproc/wptrproc/kbdproc), congelando o boot --
	 * ver docs/port-plan.md §57.
	 *
	 * 16 -> 32 (consolidacao): com a Mesa o boot ja' gasta 13 slots (o
	 * VM da Mesa, uart, power, epd, beat, lateinit, touch e as maquinas
	 * do Dis que o `release()' cria e deixa em `isched.idlevmq'), e cada
	 * comando da ficha 08 (terminal) pede mais 1-2 maquinas -- com 16 a
	 * tabela enchia no 3o comando e o `newproc' dormia em "no procs",
	 * congelando o sh e a Mesa (medido no QEMU: 13 -> 15 -> 16/16 e o
	 * laco parado).  O beat passa a mostrar `procs=N/16' para quem
	 * quiser conferir.  32 slots = ~96 KB de Proc + 8 KB de pilha por
	 * proc criado, no PSRAM que tem 8 MB.
	 */
	conf.nproc = psramok ? 32 : 8;
	conf.nmach = 1;
}


int	consoleprint = 1;
int	kprintmute;		/* 1 = print do kernel so' no anel (perf) */
char	*eve = "inferno";

extern ulong _stack_top;
/* escolhe as tabelas do devroot: FS completo do DROM ou console na DRAM */
extern void rootfsinit(void);
extern void quotefmtinstall(void);
int	cflag;
int	keepbroken;
ulong	bootps;			/* PS com que o bootloader/ROM entregou o app */



void
archreset(void)
{
}

void
archconfinit(void)
{
}

void
machinit(void)
{
	memset(m, 0, sizeof(Mach));
}

void
main(void)
{
	/*
	 * Interrupcoes mascaradas durante o boot inteiro: quem liga e' o
	 * primeiro processo (kproctramp faz rsil 0), depois que o kernel
	 * esta' de pe -- o contrario deixaria um tick do SYSTIMER entrar no
	 * meio do init da PSRAM/epd.  O valor devolvido e' o PS que a
	 * ROM/bootloader deixou; e' ele que diz se a WOE (window overflow
	 * enable) veio ligada (ver docs/port-plan.md §69).
	 */
	bootps = splhi();
	/*
	 * PRIMEIRA coisa: assumir o latch de energia (PWR_HOLD=GPIO45,
	 * PWR_LOCK=GPIO46).  Na bateria o trilho de 3,3 V so' fica de pe'
	 * enquanto o usuario segura o Power; o latch tem que ser fechado
	 * antes dele soltar o botao.  Sem delay() nem print(): o clock e o
	 * console ainda nao existem (ver power.c e docs/port-plan.md §71).
	 */
	powerhold();
	/*
	 * A marca do main() e' a primeira coisa depois do latch: o SYSTIMER
	 * do SoC conta desde o reset, entao este numero inclui ROM +
	 * bootloader de 2o estagio -- o "reset -> app" que o bootloader da
	 * IDF mede so' em parte (ver docs/port-plan.md §77).
	 */
	perfmark("app");
	memset(m, 0, sizeof(Mach));
	conf.nmach = 1;

	uartputc('[');
	/* DROM do app: DROM_BASE e' o esp_app_desc_t do segmento 0; o
	 * segmento esta' no offset 0x20 da imagem, entao a pagina 1 do
	 * flash (app em 0x10000).  A MMU do cache e' compartilhada entre os
	 * barramentos I e D: por isso o DROM mora na entrada 64 (0x3C400020)
	 * e nao em 0x3C010020, que colide com a 2a pagina do IROM.  O
	 * bootloader mapeia o DROM, mas reescrevemos a entrada (inofensivo
	 * se ja' estiver certa) para nao depender da ordem dos mapeamentos
	 * -- ver docs/port-plan.md §50. */
	*(volatile ulong*)(0x600C5000 + 4*(DROM_BASE>>16 & 0x1ff)) = 1;
	uartputc(*(volatile uchar*)DROM_BASE == 0x32 ? 'Y' : 'N');
	/* NAO ler bytes da IRAM: 0x4037xxxx so' aceita acesso de 4 bytes.
	 * (O entry agora e' _startup na IRAM; ler *(uchar*)_startup da'
	 * LoadStoreError -- foi o fault de 0x40378004 no Sticky.) */
	uartputc('I');
	/* (sonda de alias D/IRAM removida: lia 0x40390000, janela IRAM --
	 * acesso de dado la' e' arriscado no silicio.) */
	uartputc(']');
	/* desarma os watchdogs que o ROM/bootloader deixa armados */
	*(volatile ulong*)(0x60008000 + 0xB0) = 0x50D83AA1;	/* RTC WDT wprotect */
	*(volatile ulong*)(0x60008000 + 0x98) = 0;		/* RTC WDTCONFIG0 */
	*(volatile ulong*)(0x6001F000 + 0x64) = 0x50D83AA1;	/* TIMG0 WDT wprotect */
	*(volatile ulong*)(0x6001F000 + 0x48) = 0;		/* TIMG0 WDTCONFIG0 */
	uartputc('1'); uartputc('\n');
	print("stack_top=%p sp~%p\n", _stack_top, &conf);
	print("ps: %p (INTLEVEL=%lud EXCM=%d WOE=%d UM=%d)%s\n",
		bootps, bootps&0xf, (bootps>>4)&1, (bootps>>18)&1, (bootps>>5)&1,
		((bootps>>18)&1) ? "" : " -- WOE=0! forca em _startup");

	/* Vetores de excecao ANTES de mexer na PSRAM: se o init (ou o teste)
	 * faultar, o nosso handler imprime causa/epc/vaddr em vez de deixar
	 * o PC cair no vetor da ROM.  `print' ainda e' silencioso (falta o
	 * uartinstall), mas uartputc dos marcadores funciona. */
	trapinit();
	/* tabela de handlers de interrupcao vazia e INTENABLE=0 (nenhum
	 * driver liga nada ate' o clockinit) */
	intrinit();
	uartputc('P');
	psraminit();
	uartputc('p'); uartputc('\n');
	perfmark("psram");

	confinit();
	uartputc('2'); uartputc('\n');
	xinit();
	uartputc('3'); uartputc('\n');
	perfmark("mem");
	poolinit();
	poolsizeinit();
	uartputc('4'); uartputc('\n');
	uartinstall();
	uartputs("A", 1);
	print("X");
	uartputs("B", 1);
	printinit();
	/*
	 * Console adiado (perf): daqui ate' o primeiro refresh o UART fica
	 * calado e o texto vai so' para o anel do /dev/log; o klogconsole(1)
	 * do epd.c despeja tudo em ordem quando o vidro ja' tem a Mesa.  So'
	 * o diagnostico muda de hora -- ~0,6 s de UART saem do caminho
	 * critico do primeiro pixel.
	 */
	/* klogconsole(0); -- console adiado DESLIGADO nesta rodada: 0,6 s de
	 * UART nao valem esconder o log do que ainda esta' sendo depurado */
	/* %q/%Q do print: o wmclient/wm mandam "!reshape ... %q" e sem isto
	 * o %q sai literal e o wm recusa o pedido ("unkown placement
	 * method"), deixando a janela do cliente sem mapear.  O emu chama
	 * quotefmtinstall() no main (emu/port/main.c); o kernel nao chamava. */
	quotefmtinstall();
	uartputc('5'); uartputc('\n');
	clockinit();
	clockdump();
	clockdiag();
	/*
	 * Perfil de energia (round 83, profile.c): aplica CPU (80/160 MHz),
	 * periodo do beat, intervalo do wake do touch e janela de silencio
	 * do epd.  O default e' "equilibrado" = 160 MHz -- o silicio desta
	 * unidade ja' rodou a 160 no round 63 e o interpretador Limbo, os
	 * lacos do epd e o caminho de desenho inteiro escalam com a CPU.
	 * ANTES do Dis e antes do primeiro frame, que e' onde o ganho
	 * aparece (o boot tambem encurta).
	 */
	profinit();
#ifdef CPUMHZ
	/* knob antigo, mantido para comparar: CPUMHZ=1 nao muda nada
	 * (cpuset so' aceita 80/160) -- era o bug do .imgconf antigo. */
	cpuset(CPUMHZ);
#endif
	print("cpu: %d MHz (flash 80 / psram 40 intocados)\n", clockmhz);
	uartputc('6'); uartputc('\n');
	perfmark("clock");
#ifdef WINTEST
	/* teste sintetico de janela de registrador: 24 call8 aninhados por
	 * cima do psram_romcall (com o relogio mascarado ainda).
	 * WINTEST=2 pula o teste do boot (depuracao do caso do kproc). */
#if WINTEST != 2
	{
		int r = wintestrun();
		print("wintest: boot %s (24 call8, r=%d)\n", r == 0 ? "ok" : "FALHOU", r);
	}
#endif
#endif

#ifdef WIFI
	/* Shim do WiFi (round 71, ver docs/port-plan.md §70): monta a vtable
	 * dos 120 slots, registra no blob e chama uma funcao pura do blob.
	 * WIFI=2 vai alem e chama esp_wifi_init_internal.  Nada aqui liga
	 * interrupcao nem toca no radio: e' o teste de link/ABI. */
	wifishiminit();
#endif

	print("\nInferno\n");
	if(psramok)
		print("esp32s3: %lud KB livres (%lud KB DRAM + %lud KB PSRAM), %d paginas\n",
			conf.npage*BY2PG/1024, bank0bytes/1024, bank1bytes/1024, conf.npage);
	else
		print("esp32s3: %lud KB livres (%lud KB DRAM, sem PSRAM), %d paginas\n",
			conf.npage*BY2PG/1024, bank1bytes/1024, conf.npage);
	print("psram: %s %s\n", psramstatus, psramdetail);
	print("psram: clk core=%d flash=%d psram=%d init=%d mr0=%2.2ux mr1=%2.2ux mr2=%2.2ux mr8=%2.2ux\n",
		psramclkcore, psramclkflash, psramclkpsram, psramclkinit,
		psrammr0, psrammr1, psrammr2, psrammr8);
	if(!psramok && psramnbad){
		print("psram: %d erros, 1o em %p (esperado %p, lido %p)\n",
			psramnbad, psrambadaddr, psrambadexp, psrambadgot);
	}
	print("drom[%p]=%p (esperado ABCD5432)\n", DROM_BASE, *(volatile ulong*)DROM_BASE);
	/* le' a string version[] do app_desc BYTE a byte: e' o mesmo tipo de
	 * acesso que o devroot faz nos arquivos do root FS (agora na janela
	 * da flash, 0x3D000000 -- ver flash.c). */
	print("drom: version=\"%s\" base=%p\n", (char*)(DROM_BASE + 16), DROM_BASE);
	/* Monta o root FS da particao `rootfs' (janela da MMU do cache,
	 * flash.c) e valida o cabecalho 'RFS1' + a soma dos dados; se a
	 * particao nao estiver la' (imagem/tabela antiga) cai no FS de
	 * console que vive na DRAM.  Ver rootsel.c e docs/port-plan.md §67. */
	rootfsinit();
	perfmark("rootfs");
	print("hello %s %d %c\n", "mundo", 42, 'x');

	/*
	 * Escrita na particao `data' (round 78): o flashwr.c acha a particao
	 * na tabela (que o flashinit/rootfsinit ja' mapeou), mapeia a janela
	 * propria (0x3DF00000) e prepara o SPI1.  Falha nao e' fatal: sem a
	 * particao o /data simplesmente nao existe (o /tmp e' RAM).
	 */
	flashwrinit();
#ifdef FLASHWRTEST
	flashwrprobe();
#endif
	/*
	 * BUGFIX round 81: o flashwr mexe em PS/SPI1; imprime o estado das
	 * interrupcoes no ponto em que ele termina.  `islo()' le o INTLEVEL
	 * do PS: 1 = interrupcoes abertas (o normal daqui para a frente).
	 */
	print("boot: apos flashwr (int=%d ok=%d)\n", islo(), flashwrok);

	uartputc('7'); uartputc('\n');
	links();
	procinit();
	uartputc('8'); uartputc('\n');
	perfmark("proc");
	print("proc: criando processo\n");
	userinit();
	print("proc: schedinit\n");
	schedinit();
}

void
exit(int inpanic)
{
	USED(inpanic);
	for(;;)
		;
}

void
reboot(void)
{
	for(;;)
		;
}

void
halt(void)
{
	for(;;)
		;
}

void
dumpstack(void)
{
}

/*
 * Dump automatico do framebuffer (RLE) depois do boot.
 *
 * DESLIGADO por padrao (FBDUMPMS=0): este port ainda nao tem interrupcao
 * de timer (clock.c), entao nao ha tsleep -- o atraso e' um laco
 * delay()+sched() que come CPU e atrasa o boot (no QEMU, muito).  O
 * gatilho normal e' Ctrl-P no console (uart.c), que despeja na hora.
 * Para um dump automatico:
 *   make image INITMOD=/dis/wm/wm.dis FBDUMPMS=20000
 */
#ifndef FBDUMPMS
#define FBDUMPMS 0
#endif

static void
fbdumpkproc(void *arg)
{
	int i;

	USED(arg);
	for(i = 0; i < FBDUMPMS/10; i++){
		delay(10);
		sched();
	}
	fbdump();
}

/*
 * Injecao sintetica de ponteiro, para validar no QEMU o caminho
 * kernel -> #m/devpointer -> wm (o QEMU nao emula o GT911):
 *
 *   make image INITMOD=/dis/wm/wm.dis TOUCHTEST=1
 *
 * Cinco segundos depois do boot (o wm ja' desenhou), "arrasta" o
 * ponteiro de (120,60) a (240,120) e solta.  Com o debug de touch do
 * wm.b, o wm pinta a marca 7x7 em cada ponto e o epd faz o refresh; o
 * log do kernel mostra os mesmos eventos que o GT911 vai produzir no
 * silicio.
 */
#ifdef TOUCHTEST
static void
touchtestkproc(void *arg)
{
	static int px[] = {120, 150, 180, 210, 240};
	static int py[] = {60, 75, 90, 105, 120};
	int i;

	USED(arg);
	for(i = 0; i < 500; i++){
		delay(10);
		sched();
	}
	print("touch: TESTE sintetico (TOUCHTEST) sem GT911\n");
	mousetrack(1, px[0], py[0], 0);
	for(i = 1; i < nelem(px); i++){
		delay(20);
		sched();
		mousetrack(1, px[i], py[i], 0);
	}
	delay(20);
	sched();
	mousetrack(0, px[nelem(px)-1], py[nelem(px)-1], 0);
	print("touch: TESTE sintetico terminou\n");
	/* kproc nao pode retornar: kproctramp faz `j 1b` e a CPU fica presa */
	for(;;){
		delay(100);
		sched();
	}
}
#endif

#ifdef MESATEST
/*
 * Roteiro sintetico de toques da Mesa, SO' para o QEMU (o QEMU nao emula o
 * GT911).  Chama mousetrack() direto -- o mesmo caminho que o driver do
 * touch usa -- com os gestos que o /dis/mesa.dis precisa validar:
 * tap numa ficha, tap numa pestana, swipe vertical no log, tap em
 * "mesa", tap na pestana 03, swipe horizontal e a ficha 07 (4 tons).
 *
 * Espera 6 s (Mesa desenhou e abriu /dev/pointer), separa cada gesto por
 * 3,5 s (o refresh do epd no QEMU leva ~1 s) e imprime o roteiro.
 *   make image INITMOD=/dis/mesa.dis MESATEST=1 FBDUMPMS=0
 */
static void
testwait(int ms)
{
	/*
	 * tsleep de verdade: delay() e' calibrado no silicio e no QEMU roda
	 * ~70x mais rapido, entao o roteiro inteiro cabia antes da Mesa
	 * abrir /dev/pointer.  Com o tick de 100 Hz do round 69 o alarme
	 * acorda o kproc no tempo pedido nos dois.
	 */
	tsleep(&up->sleep, return0, nil, ms);
}

static void
testtap(int x, int y)
{
	mousetrack(1, x, y, 0);
	testwait(120);
	mousetrack(0, x, y, 0);
}

static void
testswipe(int x0, int y0, int x1, int y1)
{
	int i, dx, dy;

	mousetrack(1, x0, y0, 0);
	dx = (x1 - x0) / 4;
	dy = (y1 - y0) / 4;
	for(i = 1; i <= 4; i++){
		testwait(40);
		mousetrack(1, x0 + dx*i, y0 + dy*i, 0);
	}
	testwait(40);
	mousetrack(0, x1, y1, 0);
}

/*
 * Despeja o framebuffer DEPOIS que o refresh do epd acabou (3 s) e sem o
 * ruido do console: o fbdump() do screen.c zera consolelogputs e liga
 * beatquiet, entao o dump sai limpo no UART.  E' o screenshot do QEMU.
 */
static void
testdump(char *name)
{
	int i;

	/* 2 s para a Mesa compor/commitar o gesto; depois espera o epd
	 * ficar quieto (dirty ou refresh em curso) antes da rajada do
	 * fbdump -- um "epd: r#" no meio corrompe o RLE. */
	testwait(5000);
	/*
	 * Espera o painel ficar quieto.  O teto e' grande de proposito: no
	 * QEMU o tsleep e o relogio do epd nao andam na mesma escala (o
	 * silencio de 1,8 s do epd pode valer mais que 10 s de tsleep) e
	 * um "epd: r#" no meio do RLE corrompe o dump inteiro.
	 */
	for(i = 0; i < 600 && epdbusy(); i++)
		testwait(200);
	testwait(1000);
	print("MESADUMP %s\n", name);
	fbdump();
	for(i = 0; i < 100 && epdbusy(); i++)
		testwait(100);
	testwait(200);
}

#if MESATEST == 3
/*
 * Variante da ficha 06 (SISTEMA) SO' QEMU: abre a ficha, toca a linha
 * "som" (liga), abre a ficha 07 pelo "sobre", volta e desliga o som de
 * novo.  O log tem que mostrar o global do kernel mudando
 * (`buttons: som ligado/desligado`), a Mesa concordando
 * (`mesa: som ...`) e o toggle em parcial.
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest3: ficha 06 (SISTEMA), som desligado\n");
	testtap(297, 228);
	testdump("sistema-off");

	print("mesatest3: tap na linha som (200,52) -> ligar\n");
	testtap(200, 52);
	testdump("sistema-on");

	print("mesatest3: tap na linha sobre (200,148) -> ficha 07\n");
	testtap(200, 148);
	testdump("sobre");

	print("mesatest3: volta a mesa e reabre a ficha 06\n");
	testtap(40, 228);
	testwait(1200);
	testtap(297, 228);
	testwait(1200);
	print("mesatest3: tap na linha som (200,52) -> desligar\n");
	testtap(200, 52);
	testdump("sistema-off2");

	print("mesatest3: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 4
/*
 * Roteiro do teclado virtual (SO' QEMU, com BUTTONSTEST=4): o gesto 5+6
 * por 4 s abre a ficha 03 (campo em foco), os toques sinteticos digitam
 * "olá mundo" (com acento, via camada 123 e volta), o retorno grava a
 * nota no log, um gesto curto (1,5 s) NAO alterna, a borda inferior ↑
 * fecha e reabre, e o gesto de 4 s fecha de vez.  Cada dump espera o
 * epd; os toques tem 700 ms de espaco (a fila do devpointer pode perder
 * o ultimo evento se o app estiver mais lento que a injecao -- §74.5).
 */
static void
testkbdkey(int x, int y)
{
	testtap(x, y);
	testwait(700);
}

static void
mesatestgesto4(void)
{
	int i;

	/*
	 * O detector da Mesa conta 4 s no relogio do app; com o painel
	 * ainda refrescando, o kproc do epd segura a CPU e o tick do gesto
	 * atrasa (no QEMU o tsleep do roteiro nao espera pelo painel).
	 * Espera o painel ficar quieto antes de injetar o acorde.
	 */
	for(i = 0; i < 300 && epdbusy(); i++)
		testwait(200);
	testwait(500);
	print("mesatest4: gesto ↑+↓ 4 s\n");
	btninject(5, 1);
	testwait(100);
	btninject(6, 1);
	testwait(4700);
	btninject(6, 0);
	btninject(5, 0);
	testwait(600);
}

static void
mesatestkproc(void *arg)
{
	USED(arg);
#if BUTTONSTEST != 4
#error "MESATEST=4 exige BUTTONSTEST=4 (injecao sintetica dos botoes)"
#endif
	testwait(6000);
	mesatestgesto4();
	testdump("kbd-open");

	print("mesatest4: digitando ola mundo (teclas 38x32)\n");
	testkbdkey(333, 88);		/* o */
	testkbdkey(333, 120);		/* l */
	testkbdkey(48, 184);		/* 123 -> simbolos */
	testkbdkey(29, 152);		/* á */
	testkbdkey(48, 184);		/* abc -> letras */
	testkbdkey(181, 184);		/* espaço */
	testkbdkey(295, 152);		/* m */
	testkbdkey(257, 88);		/* u */
	testkbdkey(257, 152);		/* n */
	testkbdkey(105, 120);		/* d */
	testkbdkey(333, 88);		/* o */
	testkbdkey(352, 184);		/* retorno: grava a nota */
	testdump("kbd-typed");

	print("mesatest4: gesto curto (1,5 s) nao alterna\n");
	btninject(5, 1);
	testwait(100);
	btninject(6, 1);
	testwait(1800);
	btninject(6, 0);
	btninject(5, 0);
	testwait(600);
	print("mesatest4: (gesto curto nao alternou; sem dump)\n");

	print("mesatest4: borda ↑ fecha o teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(1500);

	print("mesatest4: borda ↑ reabre o teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(1500);

	print("mesatest4: gesto ↑+↓ 4 s -> teclado off\n");
	mesatestgesto4();
	testdump("kbd-closed");

	print("mesatest4: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 5
/*
 * Roteiro da ficha 08 (terminal) SO' QEMU.  Abre a pestana 08, toca o
 * campo (teclado virtual), digita `echo oi' com as teclas de 38x32,
 * retorno -> a saida mostra oi; depois `cat /dev/time' (com a camada 123
 * para o `/'), `ls /dis' (enche a saida), um ↑ no historico e um swipe
 * na saida.  Cada passo com dump: e' o screenshot da rodada.
 *
 *   make image INITMOD=/dis/mesa.dis MESATEST=5 EPDPARTIAL=1 WIFI=1 BEAT=1
 *
 * As coordenadas das teclas sao as do mesa.b (KbX=10, KbY=72, 38x32);
 * '' e' a tecla de camada (123/abc) e '
' e' o retorno.
 */
static void
termkeyat(int x, int y)
{
	/* o refresh (parcial) da tecla leva ~1 s no QEMU: 1,2 s de espaco
	 * para o proximo evento nao cair na fila do devpointer */
	testtap(x, y);
	testwait(1200);
}

static void
termkey(int c)
{
	char *rows[3];
	int i, j, r, col, x, y;

	rows[0] = "qwertyuiop";
	rows[1] = "asdfghjkl";
	rows[2] = "zxcvbnm";
	r = -1;
	col = -1;
	for(i = 0; i < 3; i++)
		for(j = 0; rows[i][j] != 0; j++)
			if(rows[i][j] == c){
				r = i;
				col = j + (i == 2 ? 1 : 0);	/* a linha 2 comeca no shift */
			}
	if(c == '\001'){			/* 123/abc (2 teclas) */
		x = 48;
		y = 184;
	}else if(c == ' '){			/* espaco (5 teclas) */
		x = 181;
		y = 184;
	}else if(c == '.'){
		x = 10 + 7*38 + 19;
		y = 184;
	}else if(c == '/'){			/* camada 123, linha 1 col 1 */
		x = 10 + 38 + 19;
		y = 72 + 32 + 16;
	}else if(c == '\n'){			/* retorno (2 teclas) */
		x = 10 + 8*38 + 38;
		y = 184;
	}else if(r >= 0){
		x = 10 + col*38 + 19;
		y = 72 + r*32 + 16;
	}else
		return;
	termkeyat(x, y);
}

static void
termtype(char *s)
{
	int i, layer;

	layer = 0;
	for(i = 0; s[i] != 0; i++){
		if(s[i] == '/'){
			if(layer == 0){
				termkey('\001');
				layer = 1;
			}
			termkey('/');
			if(layer == 1){
				termkey('\001');
				layer = 0;
			}
		}else
			termkey(s[i]);
	}
}

static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest5: pestana 08 (terminal) em (373,228)\n");
	testtap(373, 228);
	testwait(1500);

	print("mesatest5: tap no campo (150,52) -> teclado\n");
	testtap(150, 52);
	testwait(800);
	testdump("term-teclado");

	print("mesatest5: digitando echo oi + retorno\n");
	termtype("echo oi");
	termkey('\n');
	testdump("term-echo");

	print("mesatest5: cat /dev/time\n");
	testtap(150, 52);
	testwait(800);
	termtype("cat /dev/time");
	termkey('\n');
	testdump("term-time");

	print("mesatest5: ls /dis (enche a saida)\n");
	testtap(150, 52);
	testwait(800);
	termtype("ls /dis");
	termkey('\n');
	testdump("term-ls");

	print("mesatest5: ↑ no historico (332,52)\n");
	testtap(332, 52);
	testdump("term-hist");

	print("mesatest5: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 6
/*
 * Roteiro do UART (SO' QEMU): abre a ficha 08 e deixa o campo em paz --
 * as linhas chegam pelo stdin do QEMU, viram runas no /dev/keyboard (o
 * mesmo kbdq do teclado virtual) e o Enter executa.  Depois um swipe
 * para baixo rola a saida (o `ls /dis' passa das 9 linhas).
 *
 *   (sleep 45; printf 'ls /dis\n'; sleep 10; printf 'cat /dev/time\n') |
 *       ./scripts/runqemu.sh out/term-uart.bin 300
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest6: pestana 08 (terminal) em (373,228)\n");
	testtap(373, 228);
	print("mesatest6: UART livre por 60 s (tecle ls /dis + enter)\n");
	testwait(60000);
	testdump("term-uart");

	print("mesatest6: swipe para baixo na saida -> ↑6\n");
	testswipe(200, 100, 200, 170);
	testdump("term-scroll");

	print("mesatest6: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 2
/*
 * Variante curta (SO' QEMU) para os gestos que nao cabem no roteiro com
 * screenshots: borda inferior ↑ (teclado), swipe horizontal na mesa e
 * tap numa pestana sem painel no mosaico (04).
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest2: borda inferior up -> teclado\n");
	testswipe(40, 238, 40, 200);
	testwait(800);
	print("mesatest2: swipe horizontal na mesa (300,100)->(100,100)\n");
	testswipe(300, 100, 100, 100);
	testwait(800);
	print("mesatest2: tap pestana 04 (228,228)\n");
	testtap(221, 228);
	testwait(800);
	print("mesatest2: tap mesa (40,228)\n");
	testtap(40, 228);
	print("mesatest2: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 7
/*
 * Variante da sessao de performance (SO' QEMU): a troca de ficha, que e'
 * o que o silicio reporta como "leva uma vida".  Tap na pestana 02, na 03
 * e volta para a mesa, com um dump do framebuffer depois de cada uma --
 * o log mostra compose/commit da Mesa e `part=`/`total=` do epd para cada
 * passo, e o PNG confere o desenho.
 *
 * (Era MESATEST=5 na copia da sessao de performance; nesta arvore o 5 e'
 * o roteiro da ficha 08/terminal, que veio depois -- por isso o 7.)
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=7
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(9000);
	print("mesatest5: tap pestana 02 (148,228)\n");
	testtap(148, 228);
	testdump("ficha02");
	print("mesatest5: tap pestana 03 (188,228)\n");
	testtap(188, 228);
	testdump("ficha03");
	print("mesatest5: volta para a mesa (12,228)\n");
	testtap(12, 228);
	testdump("mesa");
	print("mesatest5: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 8
/*
 * Roteiro da ficha 06 (SISTEMA) SO' QEMU: abre a ficha, confere o som
 * desligado no boot, toca a linha 0 (o alvo inteiro de 384x32) e volta
 * -- o `mesa: som ...' no log e' o toggle.  O dump mostra a caixa cheia
 * (ligado) e a saida "ligado".
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=8
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest8: tap pestana 06 (297,228)\n");
	testtap(297, 228);
	testdump("ficha06-off");
	print("mesatest8: tap na linha 0 (100,52) -> som\n");
	testtap(100, 52);
	testdump("ficha06-on");
	print("mesatest8: tap de novo -> som desligado\n");
	testtap(100, 52);
	testdump("ficha06-off2");
	print("mesatest8: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 9
/*
 * Roteiro do round 83 SO' QEMU: o toque de 1 refresh (pestana), a ficha 09
 * "energia" pelo icone da bateria, os 3 perfis e a volta para a mesa.
 * Serve para contar os `epd: r#N' de cada toque e para os dumps.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=9 BQTEST=1
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest9: dump da mesa (home)\n");
	testdump("home");
	print("mesatest9: tap pestana 06 (295,228) -- 1 refresh?\n");
	testtap(295, 228);
	testdump("energia-ficha06");
	print("mesatest9: tap no icone da bateria (376,16)\n");
	testtap(376, 16);
	testdump("energia-ficha09");
	print("mesatest9: tap em eco (270,182)\n");
	testtap(270, 182);
	testdump("energia-eco");
	print("mesatest9: volta para a mesa (40,228)\n");
	testtap(40, 228);
	testdump("energia-mesa");
	print("mesatest9: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 10
/*
 * Roteiro do round 83, parte 2 SO' QEMU: ficha 02 (log ao vivo com
 * throttle/coalescing) e ficha 08 (terminal + teclado).  Conta os
 * `epd: r#N' e os `mesa: log +N linha(s) -> 1 refresh'.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=10
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest10: pestana 02 (log) -- auto-tail\n");
	testtap(143, 228);
	testdump("log-vivo");
	print("mesatest10: pestana 08 (terminal)\n");
	testtap(371, 228);
	testdump("term-vazio");
	print("mesatest10: tap no campo (100,52) -- teclado\n");
	testtap(100, 52);
	testdump("term-teclado");
	print("mesatest10: tap na tecla 0,0 (29,90)\n");
	testtap(29, 90);
	testdump("term-tecla");
	print("mesatest10: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#elif MESATEST == 11
/*
 * Roteiro do round 85 SO' QEMU: a arvore (palmeira) da regua, a ficha 06
 * por pestana, a energia PELO ICONE (a ficha nao tem mais pestana), a
 * ficha 03 com uma nota gravada em /data/notas e a volta pela arvore.
 *   make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 MESATEST=11 BQTEST=1
 */
static void
mesatestkproc(void *arg)
{
	USED(arg);
	/* espera os dois primeiros lotes de leitura (10 s + 30 s) */
	testwait(20000);
	print("mesatest11: dump da mesa (home, dado real)\n");
	testdump("home");
	print("mesatest11: tap na arvore (16,16) -- na mesa nao ha' refresh\n");
	testtap(16, 16);
	testwait(1500);
	print("mesatest11: icone da bateria (376,16) -> energia\n");
	testtap(376, 16);
	testdump("energia");
	print("mesatest11: pestana 03 (181,228) -> anotacoes\n");
	testtap(181, 228);
	testwait(1200);
	print("mesatest11: campo (100,52) -> teclado, digita oi + retorno\n");
	testtap(100, 52);
	testwait(1200);
	testtap(333, 90);		/* o */
	testwait(800);
	testtap(295, 90);		/* i */
	testwait(800);
	testtap(371, 198);		/* retorno: grava a nota em /data/notas */
	testdump("anotacoes-nota");
	print("mesatest11: volta pela arvore (16,16)\n");
	testtap(16, 16);
	testdump("mesa-volta");
	print("mesatest11: fim\n");
	for(;;){
		delay(100);
		sched();
	}
}
#else
static void
mesatestkproc(void *arg)
{
	USED(arg);
	testwait(6000);
	print("mesatest: roteiro sintetico (tap/swipe) -- Mesa\n");
	print("mesatest: dump home\n");
	testdump("home");

	print("mesatest: tap ficha 01 (100,100)\n");
	testtap(100, 100);
	testdump("ficha01");

	print("mesatest: tap pestana 02 (148,228)\n");
	testtap(145, 228);
	testdump("ficha02");

	print("mesatest: swipe vertical no log (200,80)->(200,180)\n");
	testswipe(200, 80, 200, 180);
	testdump("log-scroll");

	print("mesatest: tap mesa (40,228)\n");
	testtap(40, 228);
	testdump("mesa");

	print("mesatest: tap pestana 03 (188,228)\n");
	testtap(183, 228);
	testdump("ficha03");

	print("mesatest: swipe horizontal (300,110)->(100,110)\n");
	testswipe(300, 110, 100, 110);
	testdump("ficha04");

	print("mesatest: tap pestana 07 (348,228)\n");
	testtap(335, 228);
	testdump("ficha07");

	print("mesatest: tap mesa (40,228) fim\n");
	testtap(40, 228);
	testdump("mesa2");
	print("mesatest: roteiro terminou\n");
	for(;;){
		delay(100);
		sched();
	}
}
#endif
#endif

#ifdef LATEINIT
static void	lateinitkproc(void*);
#endif

void
kdemoproc(void *arg)
{
	Osenv *o;
	int fsr, fsd;

	USED(arg);
	uartputc('9'); uartputc('\n');
	chandevreset();
	chandevinit();
	uartputc('10'); uartputc('\n');

	o = up->env;
	o->pgrp->slash = namec("#/", Atodir, 0, 0);
	cnameclose(o->pgrp->slash->name);
	o->pgrp->slash->name = newcname("/");
	o->pgrp->dot = cclone(o->pgrp->slash);

	/* devices no namespace */
	print("bind c=%d p=%d s=%d e=%d i=%d m=%d S=%d B=%d\n",
		kbind("#c", "/dev", MREPL), kbind("#p", "/prog", MREPL),
		kbind("#s", "/chan", MREPL), kbind("#e", "/env", MREPL),
		kbind("#i", "/dev", MAFTER), kbind("#m", "/dev", MAFTER),
		kbind("#S", "/dev", MAFTER), kbind("#B", "/dev", MAFTER));
	print("bind err: %s\n", up->env->errstr);
	/*
	 * FS gravavel (round 78, ramfs.c):
	 *   #R -> /tmp   RAM (volatil): pipes do shell, notas, compilar;
	 *   #P -> /data  log na particao `data' do flash (sobrevive).
	 * O datafsinit le' o log e monta a arvore ANTES do bind; sem a
	 * particao `data' ele deixa so' a raiz (e o bind funciona igual).
	 */
	ramfsinit();
	print("boot: apos ramfs\n");
	datafsinit();
	print("boot: apos datafs\n");
	/* MCREATE: sem essa flag o mount proibe criar dentro do diretorio
	 * montado ("mounted directory forbids creation") -- e' o que o FS
	 * gravavel precisa. */
	fsr = kbind("#R", "/tmp", MREPL|MCREATE);
	fsd = kbind("#P", "/data", MREPL|MCREATE);
	/*
	 * BUGFIX round 81: `int=` e' a checagem das interrupcoes depois do
	 * flashwr num contexto normal de kproc (o `boot: apos flashwr'
	 * roda ainda com o PS mascarado do main): 1 = abertas.
	 * `fw=` confirma que o flashwrinit deixou a particao pronta.
	 */
	print("fs: /tmp=%d /data=%d int=%d fw=%d %s\n", fsr, fsd, islo(),
		flashwrok, (fsr < 0 || fsd < 0) ? up->env->errstr : "");
	kproc("uart", uartkproc, nil, 0);
	/* Energia: o latch ja' foi assumido no main(); aqui so' o estado no
	 * console e o kproc do botao Power (panico de 4 s, ver power.c). */
	powerstatus();
	powerdump();
	kproc("power", powerkproc, nil, 0);
	/* Painel e-ink do Sticky (SSD1677).  Se o probe falhar, epdok fica 0,
	 * nenhum kproc e' criado e o resto do boot segue igual. */
	perfmark("epd0");
	epdinit();
	perfmark("epd");
	print("boot: apos epdinit (ok=%d)\n", epdok);
	if(epdok)
		kproc("epd", epdkproc, nil, 0);
	/*
	 * Touch capacitivo (GT911, I2C por bit-bang nos GPIO2/3).  De volta ao
	 * lugar original (antes do Dis): a rodada anterior adiava isto para
	 * depois do primeiro refresh e o silicio ficou mudo depois do frame --
	 * nesta rodada o delta em relacao a' imagem que funcionava e' zero.
	 * Custa ~1,4 s (touch) + ~5,6 s (sensores) no silicio, mas o primeiro
	 * frame agora e' o que importa e ele vem depois.
	 */
#ifdef LATEINIT
	/* touch e sensores DEPOIS do primeiro frame: ~7 s dos ~11 s do boot
	 * no silicio (touch 1,4 s + sensores 5,6 s).  O kproc espera o
	 * primeiro refresh comecar (teto de 5 s). */
	kproc("lateinit", lateinitkproc, nil, 0);
#else
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	sensorsinit();
	perfmark("sens");
#endif
	/* Os tres botoes fisicos (GPIO4 Power, GPIO5 Up, GPIO6 Down).  No
	 * QEMU os tres leem 0 (falta o pull-up da placa), buttonsok fica 0,
	 * nenhum kproc e' criado e o boot segue; o device #B continua no
	 * namespace (/dev/buttons, /dev/buttonsctl, /dev/buttonsinfo). */
	buttonsinit();
	perfmark("btn");
	/* buttonstest (BUTTONSTEST=4, so' QEMU): o roteiro injeta eventos e
	 * o kproc de amostragem nao pode rodar (leria os pinos em 0 e
	 * geraria downs falsos).  Na placa/entrega buttonstest==0. */
	if(buttonsok && buttonstest == 0)
		kproc("buttons", buttonskproc, nil, 0);
	/* Depois de epd/touch/sensores: o SYSTIMER ja' esta' ligado pelo
	 * epdinit e o console ja' roda; a partir daqui o kproc do console
	 * imprime `beat: ...' a cada 5 s (ver beat.c). */
	beatstart();
	if(FBDUMPMS > 0)
		kproc("fbdump", fbdumpkproc, nil, 0);
#ifdef TOUCHTEST
	kproc("touchtest", touchtestkproc, nil, 0);
#endif
#ifdef MESATEST
	kproc("mesatest", mesatestkproc, nil, 0);
#endif
#ifdef WINTEST
	/* 200 voltas com o tick do SYSTIMER entrando no meio dos call8 */
	kproc("wintest", wintestkproc, nil, 0);
#endif

	/*
	 * Fontpacks da Mesa (round 79, ver docs/port-plan.md §78): NAO ha'
	 * pre-carga no kernel.  A rodada 79 lia os 5 packs aqui com
	 * kopen/kread e o silicio mediu o boot PIOR: +1,8 s no `dis0'
	 * (126 KB de leitura da janela da flash, sem cache) e o `mesa: init
	 * fonts' de 11,6 s para 16,2 s (a disputa com o `lateinit' ficou
	 * pior com a PSRAM mais cheia).  O caminho que vale e' o do
	 * `openfont' SOB DEMANDA: 1 abertura do `.pack' por familia (~4
	 * chamadas lib*, ~1,3 s) e as subfontes saem da RAM do proprio
	 * pack, sem nenhuma abertura no compose.  Ou seja: o ganho do pack
	 * (zero subfontes no primeiro frame) fica, o custo da pre-carga
	 * sai.  Ver MERGE.md desta rodada.
	 */
	print("disinit...\n");
	perfmark("dis0");
	disinit(INITMOD);
	perfmark("dis1");
	for(;;)
		;
}

/*
 * Init tardio (sessao de performance): touch e sensores DEPOIS do primeiro
 * pixel.  Espera o epd TERMINAR o primeiro refresh (o vidro ja' tem a Mesa
 * pintada) e so' entao paga o probe do GT911 e o scan do I2C dos sensores
 * -- os dois custam delay() de reset/conversao e imprimem varias linhas no
 * console.
 *
 * Round 82: a espera era `for(i<500){ delay(10); sched(); }' olhando
 * `epdrefstart' (o refresh *comecou*).  Dois problemas medidos no silicio
 * (§82): (1) `delay(10)' e' laco ocupado -- o kproc ficava 10 ms queimando
 * CPU a cada volta e a volta seguinte so' vinha ~28 ms depois, entao o
 * laco de 5 s durou 19 s (late0=21,5 s) e roubou ~metade da CPU justo na
 * abertura das fontes e no compose do primeiro frame (fonts=21,5 s,
 * compose=11,4 s); (2) acordar no *inicio* do refresh colocava touch e
 * sensores (7 s de delay()) em cima do envio dos planos e do waveform.
 *
 * Agora: `tsleep' de verdade (o tick de 100 Hz acorda o kproc -- mesmo
 * caminho do testwait do MESATEST) e a condicao e' `epdrefdone' (o refresh
 * terminou).  Teto de 45 s: se o painel nao existir (!epdok) o init sai na
 * hora, e se um refresh travar o watchdog do beat zera epdok em dois
 * abortos -- este laco nao pode prender o touch para sempre.
 */
#ifdef LATEINIT
static void
lateinitkproc(void *arg)
{
	int i;

	USED(arg);
	for(i = 0; i < 4500; i++){
		if(epdrefdone > 0 || !epdok)
			break;
		tsleep(&up->sleep, return0, nil, 10);
	}
	perfmark("late0");
	/* Touch capacitivo (GT911, I2C por bit-bang nos GPIO2/3).  Se o
	 * probe falhar -- no QEMU, que nao emula o controlador -- touchok
	 * fica 0 e o kproc ja' nasce dormindo; o boot segue igual. */
	touchinit();
	perfmark("touch");
	kproc("touch", touchkproc, nil, 0);
	/* Sensores do Sticky: RTC PCF8563, SHT40, IMU LSM6DS3TR-C e o
	 * buzzer do GPIO48 (o device #S entrega /dev/rtc, /dev/th,
	 * /dev/imu, /dev/buzzer e /dev/scan). */
	sensorsinit();
	perfmark("sens");
	/* kproc nao pode retornar (kproctramp faz `j 1b') */
	for(;;){
		delay(100);
		sched();
	}
}
#endif	/* LATEINIT */

/*
 * Prepara a pilha do processo para kproctramp (ver l.s).
 */
void
kprocchild(Proc *p, void (*func)(void*), void *arg)
{
	ulong *sp;

	/*
	 * 16-byte alignment: a ABI windowed exige SP alinhado em 16 na
	 * entrada de uma funcao (o `entry` desconta o quadro e o spill da
	 * janela escreve em [SP-16..) / [SP-32..)).  smalloc() so' garante
	 * 8, e com SP torto os 24 call8 do wintest, rodando na pilha de um
	 * kproc (PSRAM), davam double exception dentro do
	 * _WindowOverflow8 -- enquanto a mesma chamada da pilha de boot
	 * (alinhada) funcionava.
	 */
	sp = (ulong*)((((ulong)p->kstack + KSTACK) & ~15UL) - 16);
	sp[0] = (ulong)func;
	sp[1] = (ulong)arg;
	sp[2] = 0;
	sp[3] = 0;

	p->sched.pc = (ulong)kproctramp;
	p->sched.sp = (ulong)sp;
}

void
userinit(void)
{
	Proc *p;
	Osenv *o;

	p = newproc();
	o = p->env;
	o->fgrp = newfgrp(nil);
	o->pgrp = newpgrp();
	kstrdup(&o->user, "inferno");
	strcpy(p->text, "kdemoproc");
	p->fpstate = FPINIT;

	kprocchild(p, kdemoproc, nil);
	ready(p);
}
