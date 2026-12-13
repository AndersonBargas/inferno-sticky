#include "../port/portfns.h"

/*
 * ESP32-S3 specific entry points.
 */
void	archconfinit(void);
void	archreset(void);
void	clockinit(void);
void	clockcheck(void);
void	clockdiag(void);
void	clocksettrace(int);
char*	clockstatstr(char*, int);
void	clockintr(Ureg*, void*);
ulong	clockus(void);
extern	int	clockpreempt, clockirqtrace, clockok;
extern	ulong	clockirqs, clocklost, clockps0;
void	dumpregs(Ureg*);
void	dumpproc(Proc*);
void	excp(Ureg*);
void	intr(Ureg*, void*);

/* intr.c: matriz de interrupcoes, handlers de nivel 1 e dispatcher */
void	intrinit(void);
void	intrdispatch(Ureg*);
int	intrroute(int, int);		/* fonte do periferico -> linha de CPU */
int	intrgetroute(int);
int	intrlevel(int);
void	intrsetenable(ulong);
ulong	intrgetenable(void);
ulong	intrgetpending(void);
ulong	intrgetps(void);
ulong	intrswtest(int);
ulong	ints_on(ulong);			/* mascara de linhas (estilo IDF) */
ulong	ints_off(ulong);
ulong	intrcount(int);
extern	ulong	intrspurious, intrstuck;
void	fatalfault(int, ulong, ulong, ulong);
void	intrputs(char*);
void	intrhexputs(ulong);
void	intrdecputs(ulong);

void	intrenable(int, void (*)(Ureg*, void*), void*, int);
void	intrdisable(int, void (*)(Ureg*, void*), void*, int);
void	intrclear(int, int);
void	intrmask(int, int);
void	intrunmask(int, int);
void	links(void);
void	machinit(void);
void	printexi(void);
void	uartinstall(void);
void	uartpoll(void);
void	uartkproc(void*);
void	fbdump(void);
void	delay(int);
void	cpuset(int);
void	clockdump(void);
extern int clockmhz;
ulong	clockuptimems(void);		/* ms desde o clockinit (uptime do /dev/power) */
ulong	screenmemsize(void);
uchar*	screenfb(int*, int*);
int	epdinit(void);
void	epdkproc(void*);
int	epdbusy(void);		/* dirty/refresh em curso (roteiro MESATEST) */
void	epdsetquiet(int);	/* janela de silencio base (perfil de energia) */
void	epdmarkdirty(int, int, int, int);
char*	epdwatch(void);
extern	volatile int epdphase, epdabort;
extern	int	epdok;
extern	ulong	epdflushcalls, epdflushnoepd, epdskiphash, epdskipaa,
		epdskipnofb, epdrefstart, epdrefdone;
int	touchinit(void);
void	touchkproc(void*);
void	touchrevive(void);
void	touchwakecmd(void);
void	touchsetwake(int);
void	touchforcedrearm(void);
void	touchstats(void);
int	touchlowpwr(int);
extern	int	touchok;
extern	int	touchwakeon;
void	touchwakeset(int);	/* intervalo do wake de ocioso (perfil) */

/*
 * power.c: latch de energia (U3 74AHC1G79) e botao Power do Sticky.
 * PWR_HOLD = GPIO45 (D) e PWR_LOCK = GPIO46 (CP); powerhold() roda no
 * comeco do main(), antes de tudo que demora.
 */
void	powerhold(void);
int	powerheld(void);
int	powerdown(void);
void	powerkproc(void*);
/*
 * buttons.c: os 3 botoes fisicos (GPIO4 Power, GPIO5 Up, GPIO6 Down) e o
 * device #B (/dev/buttons, /dev/buttonsctl, /dev/buttonsinfo).
 */
int	buttonsinit(void);
void	buttonskproc(void*);
extern	int	buttonsok;
extern	int	buttonstest;		/* BUTTONSTEST=4: injecao sem kproc */
void	btninject(int, int);		/* SO' teste (BUTTONSTEST=4) */
void	powerstatus(void);
int	powerarm(int);			/* estrategia de arme (0..4, ver power.c) */
void	powerdump(void);		/* registradores crus dos pads 45/46 */
void	padtest(void);			/* prova que os pads dirigem */
int	holdtest(void);			/* solta os pads: so' o U3 segura */
void	powerbeep(int);			/* tique de 2 s no buzzer (teste sem UART) */
void	screeninit(void);
int	psraminit(void);
extern int	psramok;
extern ulong	psramsize;
extern char	*psramstatus;
extern char	*psramdetail;
extern int	psrammr0, psrammr1, psrammr2, psrammr8;
extern int	psramclkcore, psramclkflash, psramclkpsram, psramclkinit;
extern int	psramnbad;
extern ulong	psrambadaddr, psrambadexp, psrambadgot;
void	cacheinvalidate(ulong, ulong);

/*
 * flash.c: janela do root FS na particao `rootfs' (MMU do cache).
 * flashread()/flashat() trabalham com offsets DENTRO da particao.
 */
int	flashinit(void);
int	flashread(ulong, void*, ulong);
void*	flashat(ulong);
int	flashpart(char*, ulong*, ulong*);
extern int	flashok;
extern ulong	flashrootoff, flashrootlen;

/*
 * flashwr.c: escrita na particao `data' (SPI1).  Offsets DENTRO da
 * particao; toda operacao e' conferida contra flashwrlen.
 */
int	flashwrinit(void);
int	flashwrread(ulong, void*, ulong);
int	flashwrprog(ulong, void*, ulong);
int	flashwrerase(ulong, ulong);
int	flashwrprobe(void);
extern int	flashwrok;
extern ulong	flashwrbase, flashwrlen, flashwrid;
void	uartputs(char*, int);
void	uartputsecho(char*, int);
void	uartputc(int);
int	uartgetc(void);
/* ramfs.c: FS gravavel (#R na RAM, #P no log da particao `data') */
void	ramfsinit(void);
void	datafsinit(void);

/* beat.c: instrumentacao "o kernel esta' vivo?" (linha beat: no console) */
void	beatstart(void);
extern int	beatquiet;
void	beatcheck(void);
void	beattouch(int);
void	beatset(int);		/* periodo da linha beat (perfil de energia) */
void	beatrefresh(void);
void	beatdraw(void);
ulong	beatnowus(void);

/*
 * perf.c (sessao de performance): marcas de tempo desde o RST e perfil do
 * caminho de desenho.  perfnowus() devolve 0 se o SYSTIMER nao contar
 * (QEMU), e nada mais muda no comportamento.
 */
ulong	perfnowus(void);
void	perfmark(char*);
void	perfdump(void);
void	perfdraw(int, ulong, ulong, long, int);

/* klog.c: anel do console do kernel (/dev/log, ver devsensors.c) */
void	klogputs(char*, int);
long	klogread(Chan*, void*, long, vlong);
long	klogwrite(void*, long);
void	klogclear(void);
ulong	klogstart(void);
void	klogconsole(int);
int	klogstat(char*, int);

/* wifi/: shim do WiFi (round 71) -- vtable, simbolos e teste de boot */
void	wifishiminit(void);
void	wifi_osi_log(char*, ...);
extern	int	wifi_osi_lastslot;

/* wintest.c: teste sintetico de window overflow/underflow (WINTEST=1) */
int	wintestrun(void);
void	wintestkproc(void*);
extern	int	wintestfail;

void	watchdog(void);
void	kproctramp(void);
extern void (*screenputs)(char*, int);

/*
 * i2c.c: bit-bang nos dois barramentos do Sticky.  O lock e' por
 * barramento, dentro do driver; os drivers de sensor so' escolhem o
 * indice (I2CSENS) e o tamanho do registrador (1 byte na maioria, 2 no
 * GT911).
 */
enum {
	I2CSENS,	/* SCL=GPIO0 SDA=GPIO1: SHT40/PCF8563/LSM6DS3TR-C */
	I2CTOUCH,	/* SCL=GPIO2 SDA=GPIO3: GT911 */
	Ni2cbus,
};
/* codigos de retorno do i2c (0 = ok; ver a blindagem do §65 no i2c.c) */
enum {
	I2COK		= 0,
	I2CERR		= -1,	/* NACK / erro de protocolo (chip ausente) */
	I2CTMO		= -2,	/* estourou o teto de tempo (barramento travado) */
	I2CDATA		= -3,	/* o chip respondeu mas o conteudo nao faz sentido */
};
int	i2cinit(void);
int	i2cprobe(int, int);
int	i2cread(int, int, int, int, void*, int);
int	i2cwrite(int, int, int, int, void*, int);
void	i2cbusreset(int);
void	i2cslow(int, int);
void	i2cscan(void);
char*	i2cscanstr(void);
void	i2cpinconf(int, int, int);
void	i2cpinset(int, int);
int	i2cpinread(int);
ulong	i2ctmo(int);			/* timeouts acumulados por barramento */
int	i2cdead(int, int);		/* 1 = endereco desativado */
void	i2crevive(int);			/* rearma a tabela de desativados */
char*	i2cstatstr(char*, int);		/* resumo para /dev/i2cctl e o beat */

/* rtc.c (PCF8563, 0x51), th.c (SHT40, 0x44), imu.c (LSM6DS3TR-C, 0x6a) */
int	rtcinit(void);
int	rtcread(int*, int*, int*, int*, int*, int*, int*);
int	rtcset(int, int, int, int, int, int);
int	rtcstr(char*, int);
int	rtcsetclock(void);
int	thinit(void);
int	thread(int*, int*);
int	thstr(char*, int);
int	imuinit(void);
int	imuread(int*, int*, int*, int*, int*, int*);
int	imustr(char*, int);
int	buzzerinit(void);
int	beep(int, int);
int	buzzerlast(int*, int*);
int	sensorsinit(void);
extern int	rtcok, thok, imuok;

/*
 * bq27220.c: fuel gauge BQ27220 em 0x55 (I2C0, GPIO0/1).  Uma leitura
 * preenche Bq27220; `charge` aponta para uma string literal (charging,
 * discharging, full, idle) e nao deve ser liberada.  O /dev/battery
 * (devsensors.c) usa bq27220fullstr(); a Mesa le esse arquivo.
 */
typedef struct Bq27220 Bq27220;
struct Bq27220 {
	int	mv;		/* tensao, mV */
	int	ma;		/* corrente, mA (positiva = carregando) */
	int	pct;		/* state of charge, % */
	int	remmah;		/* capacidade restante, mAh */
	int	fullmah;	/* capacidade cheia, mAh */
	int	designmah;	/* capacidade de projeto, mAh */
	int	tempc10;	/* temperatura, 0,1 C */
	uint	flags;		/* BATTERY_STATUS cru */
	char	*charge;	/* charging | discharging | full | idle */
};
int	bq27220init(void);
int	bq27220read(Bq27220*);
char*	bqchargestr(Bq27220*);
char*	bq27220str(char*, int);
char*	bq27220fullstr(char*, int);
extern int	bqok;

/*
 * profile.c: perfil de energia (eco / equilibrado / desempenho) e os
 * knobs que ele muda de verdade -- CPU (80/160 MHz), periodo do beat,
 * intervalo do wake do touch e janela de silencio do epd.  O /dev/power
 * (devsensors.c) deixa a ficha 09 da Mesa ler o perfil e o uptime e
 * escrever um perfil novo.  Ver docs/port-plan.md §83.
 */
enum {
	ProfEco,
	ProfBal,
	ProfPerf,
	Nprof,
};
int	profinit(void);			/* aplica o perfil default (ProfBal) */
int	profset(char*);			/* "eco" | "equilibrado" | "desempenho" */
char*	profnth(int);			/* nome do perfil n */
int	profidx(char*);			/* indice do nome, -1 se nao existe */
char*	profstr(char*, int);		/* profile=... cpu=... beat=... ... */
extern int	powprofile;

/* fontpacks da Mesa (libdraw/fontpack.c; ver docs/port-plan.md §78) */
int	fontpackpreload(char*);
uchar*	fontpackdata(char*, long*);

#define	waserror()	(up->nerrlab++, setlabel(&up->errlab[up->nerrlab-1]))
#define	idlehands()	/* nothing */
#define	coherence()	/* single core, cache is coherent with itself */
#define	cycles()	(0)
#define	procrestore(p)	USED(p)
#define	procsave(p)	USED(p)
