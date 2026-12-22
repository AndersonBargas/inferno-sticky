/*
 * Host test of esp32s3/i2c.c and reterminal-sticky/touch.c: see
 * test-bus.sh.
 *
 * A model of the pins of the two buses, with open-drain lines and slaves
 * that follow them clock by clock.  A slave can be absent, hold SCL, or
 * go silent until its reset; what the test looks at is who answers, how
 * long it takes and what the driver says of itself.
 */
#include "test-bus.h"

enum {
	SCL0 = BOARD_I2C0_SCL, SDA0 = BOARD_I2C0_SDA,
	SCL1 = BOARD_I2C1_SCL, SDA1 = BOARD_I2C1_SDA,
	Rout1 = 0x08, Rout0 = 0x0C, Rout1h = 0x14, Rout0h = 0x18,
	Ren1 = 0x24, Ren0 = 0x28, Ren1h = 0x30, Ren0h = 0x34,
	Rin = 0x3C, Rinh = 0x40,

	Sec = 1000000,
	Nev = -1,
};
#define Never	(~0ULL)

typedef struct Slave Slave;
struct Slave {
	int	bus, addr;
	int	present;
	int	hold;		/* holds SCL from its address on, for good */
	int	holding;
	int	ntx;		/* times addressed */
	uchar	*mem;		/* 64 KB, 16-bit addresses; nil: only the ACK */
};

static uchar	gtmem[65536];
static Slave	slaves[] = {
	{ 0, 0x44, 1 },
	{ 0, 0x51, 1 },
	{ 0, 0x6a, 1 },
	{ 1, 0x5d, 1, 0, 0, 0, gtmem },
};
#define	th	(&slaves[0])
#define	rtc	(&slaves[1])
#define	gt	(&slaves[3])

static struct {
	int	scl, sda;	/* the lines */
	int	low;		/* a slave holds SDA */
	int	on, nbit, sh, ack, read, nbyte;
	int	ptr;
	Slave	*s;
	int	stuck;		/* somebody holds SCL, whoever is addressed */
} bus[2] = { { 1, 1 }, { 1, 1 } };

static uchar	out[64], en[64];
static int	gtawake = 1;		/* the GT911 answers; its reset wakes it */
static int	gtdead;			/* not even the reset does */
static int	nreset;

/* ---- lines and slaves */
static int
master(int pin)
{
	return !(en[pin] && !out[pin]);
}

static Slave*
find(int b, int addr)
{
	int i;

	for(i = 0; i < nelem(slaves); i++)
		if(slaves[i].bus == b && slaves[i].addr == addr && slaves[i].present
		&& (&slaves[i] != gt || gtawake && !gtdead))
			return &slaves[i];
	return nil;
}

/* SCL fell: what the slave puts on SDA for the next clock */
static void
fell(int b)
{
	bus[b].low = 0;
	if(!bus[b].on)
		return;
	if(bus[b].nbit == 8){			/* the ACK clock */
		if(bus[b].nbyte == 0){
			bus[b].s = find(b, bus[b].sh>>1 & 0x7F);
			bus[b].read = bus[b].sh & 1;
			if(bus[b].s != nil){
				bus[b].s->ntx++;
				if(bus[b].s->hold)
					bus[b].s->holding = 1;
			}
		}else if(!bus[b].read && bus[b].s != nil){
			if(bus[b].nbyte == 1)
				bus[b].ptr = (bus[b].sh&0xFF)<<8;
			else if(bus[b].nbyte == 2)
				bus[b].ptr |= bus[b].sh&0xFF;
			else if(bus[b].s->mem != nil)
				bus[b].s->mem[bus[b].ptr++ & 0xFFFF] = bus[b].sh;
		}
		bus[b].low = bus[b].s != nil && (bus[b].nbyte == 0 || !bus[b].read);
		return;
	}
	if(bus[b].nbit == 9){
		bus[b].nbit = 0;
		bus[b].nbyte++;
		if(bus[b].read && bus[b].nbyte > 1 && bus[b].ack)
			bus[b].on = 0;		/* NACK of the master: the end */
	}
	if(bus[b].on && bus[b].read && bus[b].s != nil && bus[b].nbyte > 0){
		if(bus[b].nbit == 0)
			bus[b].sh = bus[b].s->mem != nil ? bus[b].s->mem[bus[b].ptr++ & 0xFFFF] : 0;
		bus[b].low = (bus[b].sh>>(7-bus[b].nbit) & 1) == 0;
	}
}

static void
rose(int b, int sda)
{
	if(!bus[b].on)
		return;
	if(bus[b].nbit < 8){
		if(!(bus[b].read && bus[b].nbyte > 0))
			bus[b].sh = bus[b].sh<<1 | sda;
	}else
		bus[b].ack = sda;
	bus[b].nbit++;
}

static void
settle(void)
{
	int b, i, scl, sda;

	for(b = 0; b < 2; b++){
		scl = master(b ? SCL1 : SCL0) && !bus[b].stuck;
		for(i = 0; i < nelem(slaves); i++)
			if(slaves[i].bus == b && slaves[i].present && slaves[i].holding)
				scl = 0;
		sda = master(b ? SDA1 : SDA0) && !bus[b].low;
		if(scl && bus[b].scl && sda != bus[b].sda){
			bus[b].on = !sda;		/* START, or STOP */
			bus[b].nbit = bus[b].nbyte = 0;
			bus[b].low = 0;
			bus[b].s = nil;
		}
		bus[b].sda = sda;
		if(scl && !bus[b].scl)
			rose(b, sda);
		if(!scl && bus[b].scl){
			bus[b].scl = 0;
			fell(b);
			sda = master(b ? SDA1 : SDA0) && !bus[b].low;
			bus[b].sda = sda;
		}
		bus[b].scl = scl;
	}
}

void
gpiow(int reg, ulong v)
{
	int p, i;

	p = reg == Rout1h || reg == Rout0h || reg == Ren1h || reg == Ren0h ? 32 : 0;
	for(i = 0; i < 32; i++)
		if(v>>i & 1)
			switch(reg){
			case Rout1: case Rout1h:
				if(p+i == BOARD_TOUCH_RST && !out[p+i]){
					nreset++;
					gtawake = 1;
				}
				out[p+i] = 1;
				break;
			case Rout0: case Rout0h:	out[p+i] = 0; break;
			case Ren1: case Ren1h:	en[p+i] = 1; break;
			case Ren0: case Ren0h:	en[p+i] = 0; break;
			}
	settle();
}

ulong
gpior(int reg)
{
	ulong v;
	int i;

	v = 0;
	if(reg == Rinh){
		for(i = 32; i < 49; i++)
			v |= (ulong)master(i)<<(i-32);
		return v;
	}
	for(i = 0; i < 32; i++)
		v |= (ulong)master(i)<<i;
	v &= ~(1U<<SCL0 | 1U<<SDA0 | 1U<<SCL1 | 1U<<SDA1);
	return v | bus[0].scl<<SCL0 | bus[0].sda<<SDA0 | bus[1].scl<<SCL1 | bus[1].sda<<SDA1;
}

/* ---- what touch.c takes from the rest */
extern int	touchok;
int	touchinit(void);
void	touchkproc(void*);
void	touchrevive(void);
void	touchsuspend(void);
void	touchresume(void);

static int	mouseb, nmouse;
void mousetrack(int b, int x, int y, int d) { mouseb = b; nmouse++; }
ulong beatnowus(void) { return now; }
void beattouch(int k) { }
void timeoutlog(char *w, ulong us, int n) { }

/* the touch kproc runs from here until the clock passes `stopat' */
static uvlong	stopat = Never;
static jmp_buf	stopjmp;
static int	asked;			/* wakeup() */

void
sched(void)
{
}

void
sleep(Rendez *r, int (*f)(void*), void *a)
{
	if(!f(a)){
		now = stopat;		/* nobody else runs meanwhile */
		longjmp(stopjmp, 1);
	}
}

void
tsleep(Rendez *r, int (*f)(void*), void *a, int ms)
{
	if(f != return0 && f(a))
		return;
	now += (uvlong)ms*1000;
	if(now >= stopat){
		now = stopat;
		longjmp(stopjmp, 1);
	}
}

int
wakeup(Rendez *r)
{
	return asked = 1;
}

/*
 * The kproc starts over each time: its locals are only counters of
 * failures in a row.
 */
static void
run(int secs)
{
	stopat = now + (uvlong)secs*Sec;
	if(setjmp(stopjmp) == 0)
		touchkproc(nil);
	stopat = Never;
}

/* ---- the tests */
static int	nbad;

static void
check(char *what, int ok, int got)
{
	if(ok)
		return;
	nbad++;
	printf("test-i2c: FAIL %s (%d)\n", what, got);
}

static int
has(char *s, char *t)
{
	int n;

	for(n = 0; t[n]; n++)
		;
	for(; *s; s++)
		if(strncmp(s, t, n) == 0)
			return 1;
	return 0;
}

static void
i2ctest(void)
{
	char st[512];
	uvlong t, t0;
	int i, n, r;

	i2cinit();
	check("scan", has(i2cscanstr(), "3 device"), 0);
	r = i2cprobe(I2CSENS, 0x44);
	check("probe", r == 0, r);
	r = i2cprobe(I2CSENS, 0x45);
	check("NACK of an absent one", r == I2CERR, r);

	/* the scan of a bus somebody holds, then a real chip that stops */
	bus[0].stuck = 1;
	settle();
	for(i = 0; i < 8; i++)
		i2cprobe(I2CSENS, 0x08+i);
	bus[0].stuck = 0;
	settle();
	th->hold = 1;
	for(i = 0; i < 4; i++)
		r = i2cprobe(I2CSENS, 0x44);
	check("timeout", r == I2CTMO, r);
	check("disabled after a scan with the bus stuck", i2cdead(I2CSENS, 0x44), 0);

	/* disabled: a call costs nothing, and the tries are spaced */
	t0 = now;
	t = 0;
	n = th->ntx;
	while(now - t0 < 600ULL*Sec){
		uvlong a = now;

		i2cprobe(I2CSENS, 0x44);
		t += now - a;
		now += 100000;
		th->holding = 0;	/* it lets go, and does it again */
		settle();
	}
	n = th->ntx - n;
	check("tries of a dead chip in 10 min", n >= 8 && n <= 20, n);
	check("bus time spent on it, ms", t < 4*Sec, (int)(t/1000));
	i2cstatstr(st, sizeof st);
	check("the last failure in i2cctl", has(st, "last=0x44/") && has(st, "/timeout@"), 0);

	/* a slave that stopped in the middle of an ACK holds SDA */
	th->hold = 0;
	now += 61ULL*Sec;
	i2cprobe(I2CSENS, 0x44);
	bus[0].on = 1;
	bus[0].nbit = 8;
	bus[0].low = 1;
	settle();
	r = i2cprobe(I2CSENS, 0x45);
	check("SDA held low is not an ACK", r == I2CERR, r);
	th->hold = 1;
	for(i = 0; i < 4; i++){
		th->holding = 0;
		settle();
		i2cprobe(I2CSENS, 0x44);
	}

	/* it works again: back in less than DEADMAX, however rare the reads */
	th->hold = th->holding = 0;
	settle();
	now += 61ULL*Sec;
	r = i2cprobe(I2CSENS, 0x44);
	check("first read a minute after it came back", r == 0, r);
	i2cstatstr(st, sizeof st);
	check("the recovery in i2cctl", has(st, "back=2"), 0);
	if(getenv("V"))
		printf("%s", st);
	r = i2cprobe(I2CSENS, 0x51);
	check("its neighbour", r == 0, r);
}

static void
finger(int down)
{
	gtmem[0x814e] = down ? 0x81 : 0x80;
}

static void
touchtest(void)
{
	int n;
	uvlong t;

	memmove(gtmem+0x8140, "911", 4);
	gtmem[0x8048] = 480&0xFF; gtmem[0x8049] = 480>>8;
	gtmem[0x804a] = 800&0xFF; gtmem[0x804b] = 800>>8;
	gtmem[0x8053] = 80; gtmem[0x8054] = 60; gtmem[0x8055] = 3;
	touchinit();
	check("touch probe", touchok, touchok);
	run(1);
	finger(1);
	run(1);
	check("finger down", mouseb == 1, mouseb);

	/* it goes silent with the finger down; its reset brings it back */
	gtawake = 0;
	finger(0);
	run(5);
	check("the finger is lifted", mouseb == 0, mouseb);
	run(30);
	check("silent chip: back by itself", touchok, touchok);

	/* really gone for an hour: few tries, then back */
	gtdead = 1;
	run(5);
	check("touch off", !touchok, touchok);
	n = nreset;
	run(3600);
	n = nreset - n;
	check("resets in an hour without the chip", n > 0 && n < 100, n);
	gtdead = 0;
	run(301);
	check("back within 5 min", touchok, touchok);

	/* on request, now */
	gtdead = 1;
	run(5);
	check("off again", !touchok, touchok);
	gtdead = 0;
	touchrevive();
	t = now;
	run(2);
	check("echo touch", touchok && now - t <= 2*Sec, touchok);

	/* a light sleep with the touch off */
	gtdead = 1;
	run(5);
	touchsuspend();
	touchresume();
	gtdead = 0;
	run(301);
	check("back after a sleep with it off", touchok, touchok);
}

int
main(int argc, char **argv)
{
	i2ctest();
	touchtest();
	if(nbad == 0)
		printf("test-i2c: ok\n");
	return nbad != 0;
}
