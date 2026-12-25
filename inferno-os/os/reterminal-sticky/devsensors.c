/*
 * #S -- sensores do reTerminal Sticky e buzzer, como arquivos de texto.
 *
 * O kernel nao tem 9P para fora nem kproc por sensor: o caminho mais
 * curto e' um device com um arquivo por sensor, lido/escrito pelo shell
 * (ou por qualquer programa do Inferno) no formato mais simples
 * possivel -- numeros separados por espaco, uma linha:
 *
 *   /dev/rtc      "2026-11-28 15:00:00\n"   le' a hora
 *                 escrever "2026-11-28 15:00[:SS]" ajusta (PCF8563)
 *   /dev/th       "23.5 48.2\n"             temperatura C, umidade %,
 *                                           uma casa decimal cada (SHT40)
 *   /dev/imu      "0.012 -0.003 0.998 -0.21 0.05 -0.12\n"
 *                                           ax ay az em g, gx gy gz em
 *                                           graus/s (LSM6DS3TR-C)
 *   /dev/battery  "voltage=4120mV current=-120mA percent=78%
 *                  capacity=1234/1500mAh design=1500mAh temp=25.4C
 *                  status=discharging flags=0x0001\n"
 *                                           gauge BQ27220 (0x55); uma
 *                                           leitura completa, chave=valor
 *                  (round 83: e' o que a ficha 09 "energia" da Mesa le)
 *   /dev/power    "profile=balanced cpu=160 beat=5000 wake=5000
 *                  quiet=150 maxcpu=240 saved=ok uptime=123456ms\n"
 *                                           energy profile and kernel
 *                                           uptime; writing
 *                                           "saver|balanced|performance"
 *                                           or "cpu 80|160|240" changes
 *                                           it (CPU, beat, touch wake,
 *                                           epd quiet) -- see profile.c
 *   /dev/charge   "on\n" or "off\n": the charger (EN_BAT_CHGn, GPIO39);
 *                 writing "on" or "off" switches it now.  The boot turns
 *                 it on, then applies /data/charge (board.c, boardload)
 *   /dev/buzzer   escrever "440 200" apita 440 Hz por 200 ms (GPIO48, LEDC,
 *                 sem segurar a CPU); "0" silencia; "sw 440 200" usa o
 *                 tom por software; "mode ledc|sw" escolhe o padrao;
 *                 so' ms = 200 por omissao
 *   /dev/mic      the PDM microphone (GPIO19 clock, GPIO20 data, GPIO38
 *                 power; ../esp32s3/pdm.c): raw PCM, 16 kHz, 16-bit
 *                 little-endian, mono.  Opening it powers the microphone;
 *                 one reader at a time.  /dev/micctl reads the state
 *                 ("rate 16000 bits 16 chans 1 gain 16 slot left on 1
 *                 bytes ...") and takes "gain N" (1..64) or
 *                 "slot left|right|both".
 *   /dev/scan     texto da varredura do barramento I2C dos sensores
 *   /dev/i2cctl   controle do barramento (0666; ler = contadores):
 *                   "stats"            imprime os contadores dos 2 barramentos
 *                   "probe 0x51"       probe no barramento dos sensores
 *                   "probe 1 0x5d"     probe no barramento do touch
 *                   "rescan"           rearma o i2c e reproba rtc/th/imu
 *                   "touch"            rearma o i2c e reproba o GT911
 *                                      (acorda o kproc do touch se der ACK)
 *   /dev/memstat  "sram 9/32K kernel 384K\npsram 453/7792K fb 400K\n"
 *                                           uso da SRAM interna e da PSRAM
 *                                           pelo alocador, usado/total em
 *                                           KB, mais a parte fixa (kernel,
 *                                           framebuffer); ver memstatstr
 *                                           em ../esp32s3/main.c
 *   /dev/kprocs   CPU use: a first line
 *                   "uptime=123456ms idle=98000ms sleep=0ms cpu=7% vm=93%"
 *                 (idle = the core stopped in waiti, measured on the
 *                 SYSTIMER; cpu = busy over the last beat; vm = Dis VM
 *                 idle since boot, as the beat line), then one line per
 *                 process: pid, name, state, CPU ms run (measured at
 *                 every switch; clock.c cpuin/cpuout, proc.c procstat),
 *                 most kernel stack ever used, in bytes
 *   /dev/log      o console do kernel (anel de 16 KB, ver klog.c): ler e'
 *                 acompanhar ao vivo (bloqueia quando nao ha' nada novo);
 *                 escrever injeta uma linha.  /dev/logctl: "clear" zera,
 *                 ler devolve total/oldest/bytes.
 *
 * Sensor ausente (sem ACK, como no QEMU) responde com erro 9P -- o
 * `cat` mostra "cat: /dev/th: th ausente" -- e o boot nao depende de
 * nenhum deles.  O device em si existe sempre: o bind e' fixo no
 * kdemoproc e um sensor que apareca depois (ou um erro transitorio de
 * I2C) pode ser lido sem remontar nada.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "kernel.h"

void	chargeenable(int);	/* power.c */
void	streamsbeat(void);	/* devstreams.c */
int	chargeenabled(void);

enum {
	Qdir,
	Qrtc,
	Qimu,
	Qth,
	Qbattery,
	Qpower,
	Qbuzzer,
	Qscan,
	Qlog,
	Qlogctl,
	Qi2cctl,
	Qepdctl,
	Qmemstat,
	Qkprocs,
	Qcharge,
	Qmic,
	Qmicctl,
	Qtheme,
};

static Dirtab sensorstab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"rtc",		{Qrtc, 0},		0,	0666,
	"imu",		{Qimu, 0},		0,	0444,
	"th",		{Qth, 0},		0,	0444,
	"battery",	{Qbattery, 0},		0,	0444,
	"power",	{Qpower, 0},		0,	0666,
	"buzzer",	{Qbuzzer, 0},		0,	0666,
	"scan",		{Qscan, 0},		0,	0444,
	"log",		{Qlog, 0},		0,	0666,
	"logctl",	{Qlogctl, 0},		0,	0666,
	"i2cctl",	{Qi2cctl, 0},		0,	0666,
	"epdctl",	{Qepdctl, 0},		0,	0666,
	"memstat",	{Qmemstat, 0},		0,	0444,
	"kprocs",	{Qkprocs, 0},		0,	0444,
	"charge",	{Qcharge, 0},		0,	0666,
	"mic",		{Qmic, 0},		0,	0444,
	"micctl",	{Qmicctl, 0},		0,	0666,
	"theme",	{Qtheme, 0},		0,	0666,
};

/* libtk/colrs.c (tk.h needs draw.h) */
extern char*	tkthemectl(char*);
extern int	tkthemestr(char*, int);

static void
themewrite(void *va, long n)
{
	char line[96], *s, *e, *err;
	long i, j;

	s = va;
	for(i = 0; i < n; i = j + 1){
		for(j = i; j < n && s[j] != '\n'; j++)
			;
		if(j - i >= (long)sizeof line)
			error("theme: line too long");
		memmove(line, s+i, j-i);
		line[j-i] = 0;
		if((e = strchr(line, '\r')) != nil)
			*e = 0;
		if(line[0] == 0 || line[0] == '#')
			continue;
		if((err = tkthemectl(line)) != nil)
			error(err);
	}
}

/*
 * Quebra o texto em inteiros aceitando os separadores usuais
 * ("-", ":", "/", " ", "T").  Devolve quantos numeros leu, ou -1 se
 * houver lixo no meio.
 */
static int
getnums(char *s, int *v, int max)
{
	char *e;
	int n;

	n = 0;
	for(;;){
		while(*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
			s++;
		if(*s == 0)
			break;
		if(n >= max)
			return -1;
		v[n] = strtoul(s, &e, 10);
		if(e == s)
			return -1;
		n++;
		s = e;
		while(*s == '-' || *s == ':' || *s == '/' || *s == '.' || *s == 'T' || *s == 't')
			s++;
	}
	return n;
}

static Chan*
sensorsattach(char *spec)
{
	return devattach('S', spec);
}

static Walkqid*
sensorswalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, sensorstab, nelem(sensorstab), devgen);
}

static int
sensorsstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, sensorstab, nelem(sensorstab), devgen);
}

static Chan*
sensorsopen(Chan *c, int omode)
{
	c = devopen(c, omode, sensorstab, nelem(sensorstab), devgen);
	/*
	 * /dev/log comeca no byte mais antigo que ainda esta' no anel: um
	 * leitor novo ve' o boot inteiro e depois acompanha.  (O c->offset
	 * e' o cursor da leitura; klogread cuida do wrap.)
	 */
	if((ulong)c->qid.path == Qlog)
		c->offset = klogstart();
	if((ulong)c->qid.path == Qmic){
		/* aux marks the one chan that owns the microphone: a failed
		 * pdmopen must not let its close stop another reader's */
		pdmopen();
		c->aux = (void*)1;
	}
	return c;
}

static void
sensorsclose(Chan *c)
{
	if((ulong)c->qid.path == Qmic && c->aux != nil)
		pdmclose();
}

/*
 * Erro 9P a partir do codigo do i2c, dizendo *o que* aconteceu (sem
 * alocar: o buffer e' da pilha e o error() copia na hora).
 */
static void
i2cerror(char *who, int r)
{
	char msg[96];

	if(r == I2CTMO)
		snprint(msg, sizeof msg, "%s: i2c stuck (timeout); use /dev/i2cctl", who);
	else if(r == I2CERR)
		snprint(msg, sizeof msg, "%s: no answer on i2c", who);
	else
		snprint(msg, sizeof msg, "%s: invalid reading (I2C/CRC)", who);
	error(msg);
}

/* /dev/kprocs: the summary line, then proc.c's one line per process */
static long
kprocsread(void *a, long n, vlong off)
{
	char *b, *p, *e;
	uvlong now;
	int vm;

	b = smalloc(64*conf.nproc + 128);
	if(waserror()){
		free(b);
		nexterror();
	}
	e = b + 64*conf.nproc + 128;
	now = perfnowus();
	vm = now ? (int)(disidleus*100/now) : 0;
	p = seprint(b, e, "uptime=%ludms idle=%ludms sleep=%ludms cpu=%d%% vm=%d%%\n",
		(ulong)(now/1000), (ulong)(cpuidleus/1000), (ulong)(cpusleepus/1000),
		beatcpu, vm);
	procstat(p, e);
	n = readstr(off, a, n, b);
	poperror();
	free(b);
	return n;
}

/*
 * The chips of the sensor bus.  One that did not answer at boot, or
 * stopped, is probed again by whoever reads its file: after REPROBEMIN,
 * then twice as long after each failure, up to REPROBEMAX.  Between tries
 * the file says "absent" without touching the bus.  "rescan" probes now.
 */
enum {
	REPROBEMIN	= 5000,		/* ms */
	REPROBEMAX	= 300000,
};

typedef struct Sensor Sensor;
struct Sensor {
	char	*name;
	int	*ok;
	int	(*init)(void);
	QLock	lk;
	ulong	last;		/* uptime of the last failed probe */
	ulong	wait;		/* 0: probe at the next read */
};

static Sensor sensors[] = {
	[Srtc]	{ "rtc", &rtcok, rtcinit },
	[Sth]	{ "th", &thok, thinit },
	[Simu]	{ "imu", &imuok, imuinit },
};

static int
sensorprobe(Sensor *s)
{
	*s->ok = s->init() == 0;
	if(*s->ok){
		s->wait = 0;
		return 1;
	}
	s->last = clockuptimems();
	s->wait = s->wait == 0 ? REPROBEMIN : 2*s->wait;
	if(s->wait > REPROBEMAX)
		s->wait = REPROBEMAX;
	return 0;
}

int
sensorready(int i)
{
	Sensor *s;
	int r;

	s = &sensors[i];
	if(*s->ok)
		return 1;
	if(!canqlock(&s->lk))
		return 0;		/* somebody is probing it */
	r = *s->ok;
	if(!r && (s->wait == 0 || clockuptimems() - s->last >= s->wait)){
		r = sensorprobe(s);
		if(r)
			print("sensors: %s is back\n", s->name);
	}
	qunlock(&s->lk);
	return r;
}

/* its settings may be gone (the IMU's are): set it up again before the next use */
void
sensorlost(int i)
{
	*sensors[i].ok = 0;
}

static void
sensorsprobe(void)
{
	int i;

	for(i = 0; i < nelem(sensors); i++){
		qlock(&sensors[i].lk);
		sensors[i].wait = 0;
		sensorprobe(&sensors[i]);
		qunlock(&sensors[i].lk);
	}
}

static long
sensorsread(Chan *c, void *a, long n, vlong off)
{
	char buf[320];
	char st[512];		/* i2cstatstr is the longest */
	int f, m, r;

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, sensorstab, nelem(sensorstab), devgen);
	case Qrtc:
		if(!sensorready(Srtc))
			error("rtc absent");
		if((r = rtcstr(buf, sizeof buf)) < 0)
			i2cerror("rtc", r);
		break;
	case Qth:
		if(!sensorready(Sth))
			error("th absent");
		if((r = thstr(buf, sizeof buf)) < 0)
			i2cerror("th", r);
		break;
	case Qimu:
		if(!sensorready(Simu))
			error("imu absent");
		if((r = imustr(buf, sizeof buf)) < 0){
			sensorlost(Simu);
			i2cerror("imu", r);
		}
		break;
	case Qbattery:
		/*
		 * Round 83: uma leitura do gauge entrega tudo o que a ficha
		 * 09 precisa (tensao, corrente com sinal, %, capacidade,
		 * design, temperatura, estado e as flags cruas).  O
		 * `status' e' inferido da corrente -- o BQ27220 nao tem bit
		 * de "carregando" (ver bq27220.c).
		 */
		/* bq27220fullstr re-probes a gauge missing at boot (at most
		 * every 5 s), so a gauge that was asleep or busy comes back */
		if(bq27220fullstr(buf, sizeof buf) == nil)
			error(bqok ? "battery: invalid reading" : "battery absent (BQ27220 0x55)");
		break;
	case Qpower:
		profstr(buf, sizeof buf);
		break;
	case Qbuzzer:
		buzzerlast(&f, &m);
		snprint(buf, sizeof buf, "%d %d %s\n", f, m, buzzermode());
		break;
	case Qscan:
		return readstr(off, a, n, i2cscanstr());
	case Qmic:
		return pdmread(a, n);
	case Qmicctl:
		pdmstat(st, st+sizeof st);
		return readstr(off, a, n, st);
	case Qlog:
		return klogread(c, a, n, off);
	case Qlogctl:
		klogstat(st, sizeof st);
		return readstr(off, a, n, st);
	case Qi2cctl:
		return readstr(off, a, n, i2cstatstr(st, sizeof st));
	case Qepdctl:
		snprint(buf, sizeof buf, "scale %d\ndither %s\nmaxwait %d\ncleanidle %d\ncleanevery %d\nfull %s\npartial %s\n", scrscale,
			epddither ? "on" : "off", epdmaxwait, epdcleanms, epdpartall,
			fullname(), epdpulse ? "pulse" : "otp");
		break;
	case Qmemstat:
		memstatstr(buf, sizeof buf);
		break;
	case Qkprocs:
		return kprocsread(a, n, off);
	case Qcharge:
		snprint(buf, sizeof buf, "%s\n", chargeenabled() ? "on" : "off");
		break;
	case Qtheme:
		st[tkthemestr(st, sizeof st - 1)] = 0;
		return readstr(off, a, n, st);
	default:
		return 0;
	}
	return readstr(off, a, n, buf);
}

/*
 * Controle do barramento I2C (/dev/i2cctl).  Comandos:
 *
 *   stats            imprime os contadores dos dois barramentos
 *   probe 0x51       probe no barramento dos sensores (ACK/NACK/timeout)
 *   probe 1 0x5d     probe no barramento 1 (touch)
 *   rescan           rearma o i2c e reproba rtc/th/imu
 *   touch            rearma o i2c do touch e reproba o GT911; se der ACK
 *                    o kproc do touch (que estava dormindo) acorda
 *   touchwake        pulsa o INT do GT911 agora (wake de ocioso, §71)
 *   touchwake on|off liga/desliga o wake automatico (knob do round 76)
 *   touchrearm       forca o rearme do GT911 mesmo com touchok=1
 *   touchstats       contadores do caminho do evento (down/up/stuck/wake)
 *   lowpwr 0..15     troca o lowpwr do config do GT911 (teste do green mode)
 *   power            estado do latch (PWR_HOLD/PWR_LOCK/Power)
 *   poweroff         desliga de verdade (Q=0); nao cai com USB plugado
 *   batoff mV|off    on battery, power off in order below that (3200)
 *   battest mV pct mA  BQTEST=1 images: what the gauge says from now on
 *   irq on|off|stats relogio do kernel: liga/desliga o `irq: N' no
 *                    console e mostra ticks/irqs perdidos (ver §69)
 *
 * E' o caminho de recuperacao sem reboot: se um barramento travou e o
 * i2c desativou o endereco, "rescan"/"touch" limpam a tabela e tentam de
 * novo -- se o chip voltou, volta a funcionar; se nao, nada quebra.
 */
static void
i2cctl(char *cmd)
{
	char *s, *e, st[320];
	int busa, addr, r;

	while(*cmd == ' ' || *cmd == '\t' || *cmd == '\n' || *cmd == '\r')
		cmd++;
	if(strncmp(cmd, "stats", 5) == 0){
		print("i2cctl: %s", i2cstatstr(st, sizeof st));
		return;
	}
	if(strncmp(cmd, "rescan", 6) == 0){
		print("i2cctl: rescanning the sensor bus\n");
		i2crevive(I2CSENS);
		sensorsprobe();
		bq27220init();
		i2cscan();
		print("i2cctl: rtc=%d th=%d imu=%d bq=%d\n", rtcok, thok, imuok, bqok);
		return;
	}
	if(strncmp(cmd, "stretch", 7) == 0){
		/* "stretch N": per-bit clock stretching limit of the sensor bus,
		 * in us (the BQ27220 holds SCL for tens of ms) */
		s = cmd + 7;
		while(*s == ' ' || *s == '\t')
			s++;
		i2cstretch(I2CSENS, strtol(s, nil, 0));
		print("i2cctl: %s", i2cstatstr(st, sizeof st));
		return;
	}
	if(strncmp(cmd, "touchwake", 9) == 0){
		s = cmd + 9;
		while(*s == ' ' || *s == '\t')
			s++;
		if(strncmp(s, "on", 2) == 0 || *s == '1')
			touchsetwake(1);
		else if(strncmp(s, "off", 3) == 0 || *s == '0')
			touchsetwake(0);
		else
			touchwakecmd();
		return;
	}
	if(strncmp(cmd, "touchrearm", 10) == 0){
		touchforcedrearm();
		return;
	}
	if(strncmp(cmd, "touchstats", 10) == 0){
		touchstats();
		return;
	}
	if(strncmp(cmd, "lowpwr", 6) == 0){
		s = cmd + 6;
		while(*s == ' ' || *s == '\t')
			s++;
		r = strtol(s, &e, 0);
		touchlowpwr(r);
		return;
	}
	if(strncmp(cmd, "touch", 5) == 0){
		touchrevive();
		return;
	}
	if(strncmp(cmd, "batoff ", 7) == 0){
		if(batoffctl(cmd+7) < 0)
			error("i2cctl: batoff <3000..3600 mV>|off");
		return;
	}
#ifdef BQTEST
	if(strncmp(cmd, "battest ", 8) == 0){
		bqtestset(cmd+8);
		return;
	}
#endif
	if(strncmp(cmd, "poweroff", 8) == 0){
		/* desliga de verdade (latch Q=0); se o USB estiver plugado o
		 * trilho nao cai e o comando volta com aviso */
		if(powerdown() < 0)
			print("i2cctl: poweroff did not cut the rail (USB?)\n");
		return;
	}
	if(strncmp(cmd, "power", 5) == 0){
		powerstatus();
		return;
	}
	if(strncmp(cmd, "pads", 4) == 0){
		powerdump();
		return;
	}
	if(strncmp(cmd, "padtest", 7) == 0){
		padtest();
		return;
	}
	if(strncmp(cmd, "holdtest", 8) == 0){
		holdtest();
		return;
	}
	if(strncmp(cmd, "beepbeat", 8) == 0){
		s = cmd + 8;
		while(*s == ' ' || *s == '\t')
			s++;
		powerbeep(strncmp(s, "on", 2) == 0);
		return;
	}
	if(strncmp(cmd, "charge", 6) == 0){
		s = cmd + 6;
		while(*s == ' ' || *s == '\t')
			s++;
		if(strncmp(s, "on", 2) == 0)
			chargeenable(1);
		else if(strncmp(s, "off", 3) == 0)
			chargeenable(0);
		else
			print("i2cctl: charge on|off\n");
		powerstatus();
		return;
	}
	if(strncmp(cmd, "arm", 3) == 0){
		s = cmd + 3;
		while(*s == ' ' || *s == '\t')
			s++;
		r = strtol(s, &e, 0);
		if(r < 0 || r > 5){
			print("i2cctl: arm 0..5 (see docs/port-plan.md §71/§72)\n");
			return;
		}
		print("i2cctl: arming the latch in mode %d\n", r);
		powerarm(r);
		powerstatus();
		return;
	}
	if(strncmp(cmd, "irq", 3) == 0){
		s = cmd + 3;
		while(*s == ' ' || *s == '\t')
			s++;
		if(strncmp(s, "on", 2) == 0){
			clocksettrace(1);
			return;
		}
		if(strncmp(s, "off", 3) == 0){
			clocksettrace(0);
			return;
		}
		print("i2cctl: %s", clockstatstr(st, sizeof st));
		return;
	}
	if(strncmp(cmd, "probe", 5) == 0){
		s = cmd + 5;
		addr = strtoul(s, &e, 0);
		busa = I2CSENS;
		while(*e == ' ' || *e == '\t')
			e++;
		if(*e != 0 && *e != '\n' && *e != '\r'){
			busa = addr;
			addr = strtoul(e, &e, 0);
		}
		if(busa < 0 || busa >= Ni2cbus || addr < 0 || addr > 0x7f)
			error("i2cctl: use \"probe [bus] 0xNN\"");
		r = i2cprobe(busa, addr);
		print("i2cctl: probe bus%d 0x%.2ux: %s\n", busa, addr,
			r == 0 ? "ack" : r == I2CTMO ? "timeout" : "no ack");
		return;
	}
	error("i2cctl: use stats, probe [bus] 0xNN, rescan, stretch us, touch, touchwake [on|off], touchrearm, touchstats, lowpwr N, power, poweroff, batoff mV|off, pads, padtest, holdtest, beepbeat on|off, arm N or irq on|off|stats");
}

static long
sensorswrite(Chan *c, void *va, long n, vlong off)
{
	char buf[64];
	char pbuf[320];
	char *p, *e;
	int v[6], nf, ms, sw;

	USED(off);
	switch((ulong)c->qid.path){
	case Qrtc:
		if(!sensorready(Srtc))
			error("rtc absent");
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		nf = getnums(buf, v, 6);
		if(nf < 5)
			error("rtc: use AAAA-MM-DD HH:MM[:SS]");
		if(nf == 5)
			v[5] = 0;
		if((nf = rtcset(v[0], v[1], v[2], v[3], v[4], v[5])) < 0)
			i2cerror("rtc: set", nf);
		break;
	case Qbuzzer:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		p = buf;
		while(*p == ' ' || *p == '\t')
			p++;
		if(strncmp(p, "mode ", 5) == 0){
			for(e = p+5; *e && *e != '\n' && *e != ' '; e++)
				;
			*e = 0;
			if(buzzersetmode(p+5) < 0)
				error("buzzer: use \"mode ledc|sw\"");
			break;
		}
		sw = 0;
		if(strncmp(p, "sw ", 3) == 0){
			sw = 1;
			p += 3;
		}
		nf = getnums(p, v, 2);
		if(nf < 1)
			error("buzzer: use \"freq [ms]\", \"sw freq [ms]\" or \"mode ledc|sw\"");
		ms = nf > 1 ? v[1] : 200;
		if((sw ? beepsoft(v[0], ms) : beep(v[0], ms)) < 0)
			error("buzzer busy");
		break;
	case Qmicctl:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		if((p = strchr(buf, '\n')) != nil)
			*p = 0;
		pdmctl(buf);
		break;
	case Qpower:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		if((p = profctl(buf)) != nil)
			error(p);
		profstr(pbuf, sizeof pbuf);
		print("power: %s", pbuf);
		break;
	case Qepdctl:
		/*
		 *   scale 1|2   the logical screen is the panel (800x480) or
		 *               half of it (400x240).  Only before /dev/draw
		 *               attaches the screen: wmstart applies /data/scale
		 *               at start; afterwards change it with "reboot".
		 *   reboot      software reset
		 *   dither on|off  grey drawn as a dither pattern in the fast
		 *               partial refresh (~0.5 s), or true grey, which
		 *               costs the 1.4 s flashing grey refresh
		 *   clean       the next refresh is a flashing full, whatever
		 *               it changes; "clean grey" shows true greys (the
		 *               sleep screen)
		 *   shown N     returns when all that was drawn before it is
		 *               on the glass; an error after N ms without it
		 *   blank 1|0   the next sleep leaves the glass white, or not
		 *   wipe N      the whole glass black and white N times, then
		 *               the screen again (a glass that holds a charge)
		 *   maxwait N   a client that never stops drawing gets a
		 *               refresh N ms after its first drawing not yet
		 *               shown; 0 = only when it stops
		 *   cleanevery N partials of any size before a clean is
		 *               due; 0: the small ones do not count
		 *   cleanidle N the clean the partials earned (a flash)
		 *               waits for N ms without drawing
		 *   full grey|mono|bypass  the waveform of the cleans: the 4-grey
		 *               one, or the panel's black and white full
		 *               (greys as the dither pattern); bypass:
		 *               the same with 0x21=0x40
		 *   partial pulse|otp  the waveform of the partials: ours, or
		 *               the panel's own
		 *   fadetest N  a clean and N partials of a small block, to
		 *               compare settings on the glass
		 */
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		p = buf;
		while(*p == ' ' || *p == '\t')
			p++;
		if(strncmp(p, "reboot", 6) == 0){
			print("epdctl: reboot\n");
			delay(50);
			reboot();
		}
		if(strncmp(p, "scale", 5) == 0){
			switch(screensetscale(strtoul(p+5, nil, 10))){
			case 0:
				break;
			case -2:
				error("scale: screen already in use; write /data/scale and reboot");
			default:
				error("scale: use 1 or 2");
			}
			break;
		}
		if(strncmp(p, "full", 4) == 0){
			p += 4;
			while(*p == ' ' || *p == '\t')
				p++;
			if(strncmp(p, "grey", 4) == 0)
				epdfullmono = 0;
			else if(strncmp(p, "mono", 4) == 0)
				epdfullmono = 1;
			else if(strncmp(p, "bypass", 6) == 0)
				epdfullmono = 2;
			else
				error("full: use grey, mono or bypass");
			break;
		}
		if(strncmp(p, "partial", 7) == 0){
			p += 7;
			while(*p == ' ' || *p == '\t')
				p++;
			if(strncmp(p, "pulse", 5) == 0)
				epdpulse = 1;
			else if(strncmp(p, "otp", 3) == 0)
				epdpulse = 0;
			else
				error("partial: use pulse or otp");
			break;
		}
		if(strncmp(p, "fadetest", 8) == 0){
			epdfadetest(strtoul(p+8, nil, 10));
			break;
		}
		if(strncmp(p, "cleanidle", 9) == 0){
			epdsetcleanidle(strtoul(p+9, nil, 10));
			break;
		}
		if(strncmp(p, "cleanevery", 10) == 0){
			epdsetcleanevery(strtoul(p+10, nil, 10));
			break;
		}
		if(strncmp(p, "clean", 5) == 0){
			for(p += 5; *p == ' ' || *p == '\t'; p++)
				;
			epdcleansoon(strncmp(p, "grey", 4) == 0);
			break;
		}
		if(strncmp(p, "shown", 5) == 0){
			if((p = epdwaitshown(strtoul(p+5, nil, 10))) != nil)
				error(p);
			break;
		}
		if(strncmp(p, "blank", 5) == 0){
			epdblank = strtoul(p+5, nil, 10) != 0;
			break;
		}
		if(strncmp(p, "dither", 6) == 0){
			p += 6;
			while(*p == ' ' || *p == '\t')
				p++;
			if(strncmp(p, "on", 2) == 0)
				epdsetdither(1);
			else if(strncmp(p, "off", 3) == 0)
				epdsetdither(0);
			else
				error("dither: use on or off");
			break;
		}
		if(strncmp(p, "wipe", 4) == 0){
			epdwipe(strtoul(p+4, nil, 10));
			break;
		}
		if(strncmp(p, "maxwait", 7) == 0){
			epdsetmaxwait(strtoul(p+7, nil, 10));
			break;
		}
		error("epdctl: use scale 1|2, dither on|off, wipe N, maxwait N, cleanidle N, cleanevery N, full grey|mono|bypass, partial pulse|otp, fadetest N, clean [grey], shown N, blank 1|0 or reboot");
		break;
	case Qi2cctl:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		i2cctl(buf);
		break;
	case Qcharge:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		p = buf;
		while(*p == ' ' || *p == '\t')
			p++;
		if(strncmp(p, "on", 2) == 0)
			chargeenable(1);
		else if(strncmp(p, "off", 3) == 0)
			chargeenable(0);
		else
			error("charge: use on or off");
		print("charge: %s\n", chargeenabled() ? "on" : "off");
		break;
	case Qtheme:
		/*
		 * Tk colours for the toplevels made from now on, one setting
		 * per line (libtk/colrs.c): "mono 1", "bg #ffffff", "reset".
		 * The window system writes /data/theme here at boot.
		 */
		themewrite(va, n);
		break;
	case Qlog:
		/* injeta no anel (teste/eco de programas) */
		return klogwrite(va, n);
	case Qlogctl:
		if(n >= (long)sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		if(strncmp(buf, "clear", 5) == 0){
			klogclear();
			break;
		}
		if(strncmp(buf, "sync", 4) == 0){
			/* nada: o anel ja' e' sincrono; aceito por simetria */
			break;
		}
		if(strncmp(buf, "stamp", 5) == 0){
			/* "stamp on" / "stamp off": time stamps on the UART lines */
			p = buf+5;
			while(*p == ' ' || *p == '\t')
				p++;
			if(strncmp(p, "off", 3) == 0)
				uartstamp = 0;
			else if(strncmp(p, "on", 2) == 0)
				uartstamp = 1;
			else
				error("logctl: stamp on|off");
			break;
		}
		if(strncmp(buf, "uart", 4) == 0){
			/* "uart off" / "uart on": the kernel log on the UART (sysinit
			 * writes the saved choice, uartlog= in /data/config) */
			p = buf+4;
			while(*p == ' ' || *p == '\t')
				p++;
			if(strncmp(p, "off", 3) == 0)
				uartquiet = 1;
			else if(strncmp(p, "on", 2) == 0)
				uartquiet = 0;
			else
				error("logctl: uart on|off");
			print("uart: log %s\n", uartquiet ? "off" : "on");
			break;
		}
		error("logctl: use clear, stamp on|off, uart on|off");
		break;
	default:
		error(Ebadusefd);
	}
	return n;
}

Dev sensorsdevtab = {
	'S',
	"sensors",

	devreset,
	devinit,
	devshutdown,
	sensorsattach,
	sensorswalk,
	sensorsstat,
	sensorsopen,
	devcreate,
	sensorsclose,
	sensorsread,
	devbread,
	sensorswrite,
	devbwrite,
	devremove,
	devwstat,
};

/*
 * Chamado uma vez no kdemoproc (main.c), depois do touch: liga os
 * barramentos, varre o dos sensores e faz o probe de cada chip.
 * Nenhum kproc e' criado -- as leituras acontecem no processo que abrir
 * o arquivo.  Nunca falha: cada sensor ausente so' deixa o seu `*ok` 0.
 */
int
sensorsinit(void)
{
	int n;

	i2cinit();
	i2crevive(I2CSENS);		/* probes comecam de uma tabela limpa */
	sensorprobe(&sensors[Srtc]);
	/*
	 * Round 85: a hora do PCF8563 vira o relogio de parede do kernel
	 * (/dev/time).  Antes o /dev/time comecava em zero -- a regua da
	 * Mesa mostrava 00:00 e o `date' do shell, 1970.  Uma leitura de
	 * I2C, uma linha de log; se a hora for invalida nada muda.
	 */
	if(rtcok)
		rtcsetclock();
#ifdef TODTEST
	/*
	 * SO' para validar o caminho do relogio no QEMU (que nao tem o
	 * PCF8563): `make image ... TODTEST=1796089675' poe a hora de
	 * parede sem o chip.  Nao vai na imagem de uso.
	 */
	settod((vlong)TODTEST);
	print("rtc: TODTEST settod(%d) -- wall clock without the chip\n", TODTEST);
#endif
	sensorprobe(&sensors[Sth]);
	sensorprobe(&sensors[Simu]);
	/*
	 * Round 83: o gauge BQ27220 (0x55) entra no mesmo barramento e na
	 * mesma passada do boot.  Nao imprime nada quando existe (a linha
	 * com os valores e' do proprio bq27220init, uma so') e quando falta
	 * imprime UMA linha curta: cada print custa um handoff de ~0,3 s no
	 * silicio e o boot ja' tem o que fazer.
	 */
	bq27220init();
	/* battery log + bqpct refresh once a minute, then the metric
	 * streams (devstreams.c calls bqbeat first) */
	beathook = streamsbeat;
	buzzerinit();
	n = rtcok + thok + imuok;
	print("sensors: rtc=%d th=%d imu=%d bq=%d buzzer=1 (%d of 3 on the bus)\n",
		rtcok, thok, imuok, bqok, n);
	return 0;
}
