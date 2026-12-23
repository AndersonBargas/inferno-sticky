/*
 * PDM microphone on I2S0, read as 16-bit PCM through GDMA.
 *
 * The ESP32-S3 I2S0 receiver has a PDM-to-PCM filter (PDM2PCM): the
 * microphone gets a PDM clock on one pin, answers with a 1-bit stream on
 * another, and the filter hands out 16-bit samples.  At 16 kHz with the
 * 64x decimation (I2S_PDM_DSR_8S in IDF) the PDM clock is 16000*64 =
 * 1.024 MHz.  The I2S on the S3 has no FIFO register for the CPU, so the
 * samples come through GDMA: RX channel 0 runs a circular list of NDESC
 * descriptors over a static ring in internal DRAM (GDMA cannot reach our
 * PSRAM pool without cache maintenance).
 *
 * No interrupt: a kproc polls the channel every tick (10 ms), takes
 * every buffer the DMA closed since the last look (GDMA_IN_SUC_EOF_DES_ADDR
 * names the last one), runs it through a DC blocker and the gain, and
 * queues it for the reader.  The ring holds NDESC*BUFSZ bytes = 128 ms
 * of audio, so a kproc that is late by less than that loses nothing; a
 * reader that is late only fills the queue (1 s), after which new
 * blocks are dropped and counted.
 *
 * Pins come from board.h (BOARD_MIC_CLK, BOARD_MIC_DATA, BOARD_MIC_EN);
 * a board without them does not link this file.  The sequence follows
 * IDF v5.5 (esp_driver_i2s/i2s_pdm.c, hal/esp32s3/include/hal/i2s_ll.h
 * and gdma_ll.h); registers from soc/esp32s3/register/soc/i2s_reg.h and
 * gdma_reg.h.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "board.h"

#define	R(a)		(*(volatile ulong*)(a))

enum {
	Rate		= 16000,	/* samples/s, mono, 16 bits */
	Warmup		= 8,		/* buffers dropped after the start: 128 ms */
	NDESC		= 8,
	BUFSZ		= 512,		/* bytes per descriptor: 16 ms */
	QLIMIT		= 32*1024,	/* reader queue: ~1 s */

	/* SYSTEM */
	PERIPCLKEN0	= 0x600C0018,
	PERIPCLKEN1	= 0x600C001C,
	PERIPRSTEN0	= 0x600C0020,
	PERIPRSTEN1	= 0x600C0024,
	I2s0Bit		= 1<<4,		/* SYSTEM_I2S0_CLK_EN / _RST */
	DmaBit		= 1<<6,		/* SYSTEM_DMA_CLK_EN / _RST (EN1) */

	/* I2S0 */
	I2S		= 0x6000F000,
	RxConf		= I2S + 0x20,
	RxConf1		= I2S + 0x28,
	RxClkmConf	= I2S + 0x30,
	TxClkmConf	= I2S + 0x34,
	RxClkmDivConf	= I2S + 0x38,
	RxTdmCtrl	= I2S + 0x50,
	RxEofNum	= I2S + 0x64,

	/* RX_CONF */
	RxReset		= 1<<0,
	RxFifoReset	= 1<<1,
	RxStart		= 1<<2,
	RxSlave		= 1<<3,
	RxMono		= 1<<5,
	RxUpdate	= 1<<8,
	RxMonoFstVld	= 1<<9,
	RxTdmEn		= 1<<19,
	RxPdmEn		= 1<<20,
	RxPdm2Pcm	= 1<<21,
	RxDsr16		= 1<<22,

	/* RX_CLKM_CONF / TX_CLKM_CONF */
	RxClkActive	= 1<<26,
	RxClkSelS	= 27,		/* 2: PLL_F160M */
	MclkSel		= 1<<29,	/* MCLK from the RX clock */
	ClkEn		= 1<<29,	/* TX_CLKM_CONF: register clock gate */

	/* GDMA, RX channel 0 */
	GDMA		= 0x6003F000,
	InConf0		= GDMA + 0x00,
	InConf1		= GDMA + 0x04,
	InIntRaw	= GDMA + 0x08,
	InIntClr	= GDMA + 0x14,
	InLink		= GDMA + 0x20,
	InState		= GDMA + 0x24,
	InSucEofDes	= GDMA + 0x28,
	InDscr		= GDMA + 0x30,
	InPri		= GDMA + 0x44,
	InPeriSel	= GDMA + 0x48,
	MiscConf	= GDMA + 0x3C8,
	InRst		= 1<<0,
	InCheckOwner	= 1<<12,
	InLinkStop	= 1<<21,
	InLinkStart	= 1<<22,
	InLinkAddrM	= 0xFFFFF,
	InSucEof	= 1<<1,
	PeriI2s0	= 3,		/* SOC_GDMA_TRIG_PERIPH_I2S0 */
	GdmaClkEn	= 1<<4,

	/* GPIO matrix */
	GPIOBASE	= 0x60004000,
	SigWsOut	= 27,		/* I2S0I_WS_OUT_IDX: the PDM clock */
	SigSdIn		= 25,		/* I2S0I_SD_IN_IDX */
	SigGpio		= 256,		/* SIG_GPIO_OUT_IDX */
	InSel		= 1<<7,		/* GPIO_SIGn_IN_SEL: through the matrix */
	OenSel		= 1<<10,	/* GPIO_FUNCn_OEN_SEL: OE from GPIO_ENABLE */

	/* GPIO19/20 are the USB D-/D+ pads: take them from the USB PHY */
	UsbConf0	= 0x60038018,	/* USB_SERIAL_JTAG_CONF0_REG */
	UsbPadEnable	= 1<<14,
};

#define	INSEL(sig)	R(GPIOBASE + 0x154 + 4*(sig))
#define	OUTSEL(pin)	R(GPIOBASE + 0x554 + 4*(pin))

typedef struct Desc Desc;
struct Desc {
	ulong	dw0;		/* size[11:0] length[23:12] suc_eof[30] owner[31] */
	ulong	buf;
	ulong	next;
};

static Desc	desc[NDESC] __attribute__((aligned(4)));
static uchar	ring[NDESC][BUFSZ] __attribute__((aligned(4)));

static struct {
	Lock;
	int	busy;		/* /dev/mic is open */
	int	run;		/* kproc should keep going */
	int	alive;		/* kproc is running */
	Queue	*q;
	Rendez	rr;		/* reader waits for data */
	Rendez	kr;		/* close waits for the kproc */
	int	tail;		/* next descriptor to take */
	int	gain;		/* 1..64 */
	long	dcx, dcy;	/* DC blocker state */
	ulong	bytes;		/* PCM queued since open */
	ulong	drops;		/* blocks the full queue refused */
	ulong	overruns;	/* polls that found the whole ring closed */
	ulong	polls;
	ulong	stalls;		/* restarts after 250 ms without a buffer */
	int	idle;		/* polls since the last buffer */
	int	ok;		/* the DMA delivered anything since open */
	int	slot;		/* PDM slot mask: 1 right, 2 left, 3 both */
	int	rawmin, rawmax;	/* PCM range of the last buffer, before the DC blocker */
	int	warm;		/* buffers still to drop after the start */
	int	seeded;		/* DC blocker primed with a real sample */
} mic = { .gain = 16, .slot = 2 };

static QLock	michw;		/* open, close and the sleep of the device */
static int	micslept;	/* sleeps since boot: a read starts its second again */

static char *slotname[] = { "?", "right", "left", "both" };

static void
i2sclock(void)
{
	ulong v;

	/*
	 * MCLK = 160 MHz / (19 + 17/32) = 8.192 MHz, BCLK = MCLK/8 =
	 * 1.024 MHz = 16 kHz * 64.  The fractional divider takes b/a =
	 * 17/32 as yn1=1 (b > a/2), z = a-b = 15, x = a/z - 1 = 1,
	 * y = a%z = 2 (i2s_ll_rx_set_mclk).  The integer part goes through
	 * 2 first: IDF's workaround for the double-division issue.
	 */
	v = R(RxClkmConf);
	v &= ~(0xFFUL | 3UL<<RxClkSelS);
	v |= RxClkActive | MclkSel | 2UL<<RxClkSelS | 2;
	R(RxClkmConf) = v;
	R(RxClkmDivConf) = 1UL<<9;		/* y=1, x=z=yn1=0 */
	R(RxClkmDivConf) = 1UL<<27 | 1UL<<18 | 2UL<<9 | 15;
	R(RxClkmConf) = (v & ~0xFFUL) | 19;

	/* bck_div 8, 16-bit samples in 16-bit slots */
	v = R(RxConf1);
	v &= ~(0x3FUL<<7 | 0x1FUL<<13 | 0x3FUL<<18 | 0x1FUL<<24);
	v |= (8-1)<<7 | (16-1)<<13 | (16-1)<<18 | (16-1)<<24;
	R(RxConf1) = v;
}

static int
i2supdate(void)
{
	int i;

	R(RxConf) |= RxUpdate;
	for(i = 0; i < 100000; i++)
		if((R(RxConf) & RxUpdate) == 0)
			return 0;
	return -1;
}

static void
dmasetup(void)
{
	int i;

	for(i = 0; i < NDESC; i++){
		desc[i].dw0 = 1UL<<31 | BUFSZ;		/* owner DMA, size */
		desc[i].buf = (ulong)ring[i];
		desc[i].next = (ulong)&desc[(i+1)%NDESC];
	}
	R(InConf0) |= InRst;
	R(InConf0) &= ~InRst;
	/* the list is circular: the DMA must not stop at a buffer the
	 * CPU has not given back (IDF's I2S driver does the same) */
	R(InConf1) &= ~InCheckOwner;
	R(InPeriSel) = PeriI2s0;
	R(InPri) = 1;
	R(InIntClr) = ~0UL;
	R(InLink) = (ulong)&desc[0] & InLinkAddrM;
	R(InLink) |= InLinkStart;
}

static int
hwstart(void)
{
	ulong v;

	/* pads: clock out, data in (GPIO19/20 leave the USB PHY) */
	R(UsbConf0) &= ~UsbPadEnable;
	i2cpinconf(BOARD_MIC_CLK, 0, 0);
	i2cpinset(BOARD_MIC_CLK, 0);
	OUTSEL(BOARD_MIC_CLK) = SigWsOut | OenSel;
	i2cpinconf(BOARD_MIC_DATA, 1, 0);
	INSEL(SigSdIn) = BOARD_MIC_DATA | InSel;

	/* clocks and resets */
	R(PERIPCLKEN0) |= I2s0Bit;
	R(PERIPRSTEN0) |= I2s0Bit;
	R(PERIPRSTEN0) &= ~I2s0Bit;
	R(PERIPCLKEN1) |= DmaBit;
	R(PERIPRSTEN1) &= ~DmaBit;
	R(MiscConf) |= GdmaClkEn;
	R(TxClkmConf) |= ClkEn;

	i2sclock();

	/* receiver: master, PDM in, PDM2PCM at 64x, left slot only */
	R(RxConf) |= RxReset;
	R(RxConf) &= ~RxReset;
	v = R(RxConf);
	v &= ~(RxSlave | RxMono | RxMonoFstVld | RxTdmEn | RxDsr16 | RxStart);
	v |= RxPdmEn | RxPdm2Pcm;
	R(RxConf) = v;
	/*
	 * Slot mask (i2s_ll_rx_set_active_chan_mask): bit 0 is the
	 * RIGHT slot (SELECT pulled up), bit 1 the LEFT one (SELECT pulled
	 * down) -- I2S_PDM_SLOT_RIGHT/LEFT in hal/i2s_types.h.  IDF's mono
	 * default and the Sticky's microphone are LEFT; the first version
	 * enabled bit 0 and read a silent slot.
	 */
	R(RxTdmCtrl) = (R(RxTdmCtrl) & 0xFFFF0000UL) | mic.slot;
	R(RxEofNum) = BUFSZ;

	/* start: I2S reset, DMA list, then the receiver (i2s_channel_enable) */
	R(RxConf) |= RxReset;
	R(RxConf) &= ~RxReset;
	R(RxConf) |= RxFifoReset;
	R(RxConf) &= ~RxFifoReset;
	dmasetup();
	if(i2supdate() < 0)
		return -1;
	R(RxConf) |= RxStart;
	return 0;
}

static void
restart(void)
{
	R(RxConf) &= ~RxStart;
	R(InLink) |= InLinkStop;
	R(RxConf) |= RxReset;
	R(RxConf) &= ~RxReset;
	R(RxConf) |= RxFifoReset;
	R(RxConf) &= ~RxFifoReset;
	mic.tail = 0;
	mic.warm = Warmup;
	dmasetup();
	i2supdate();
	R(RxConf) |= RxStart;
}

static void
hwstop(void)
{
	R(RxConf) &= ~RxStart;
	R(InLink) |= InLinkStop;
	OUTSEL(BOARD_MIC_CLK) = SigGpio;
	i2cpinset(BOARD_MIC_CLK, 0);
	i2cpinset(BOARD_MIC_EN, 0);
	R(PERIPCLKEN0) &= ~I2s0Bit;
}

/*
 * One closed buffer: DC blocker (y = x - x' + 255/256 y', the PDM2PCM
 * output on the S3 has no high-pass of its own), gain, clamp, queue.
 */
static void
takebuf(int i, short *out)
{
	short *in;
	long x, y;
	int k, n;

	in = (short*)ring[i];
	n = BUFSZ/2;
	if(mic.warm > 0){
		/* the PDM2PCM filter settles for ~100 ms after the start
		 * (peaks of 13000 on the Sticky's first second): drop it */
		mic.warm--;
		return;
	}
	mic.rawmin = 32767;
	mic.rawmax = -32768;
	if(!mic.seeded){
		mic.dcx = in[0];
		mic.dcy = 0;
		mic.seeded = 1;
	}
	for(k = 0; k < n; k++){
		x = in[k];
		if(x < mic.rawmin)
			mic.rawmin = x;
		if(x > mic.rawmax)
			mic.rawmax = x;
		y = x - mic.dcx + (mic.dcy*255)/256;
		mic.dcx = x;
		mic.dcy = y;
		y *= mic.gain;
		if(y > 32767)
			y = 32767;
		else if(y < -32768)
			y = -32768;
		out[k] = y;
	}
	if(qproduce(mic.q, out, BUFSZ) < 0)
		mic.drops++;
	else
		mic.bytes += BUFSZ;
}

static int
stopped(void*)
{
	return mic.alive == 0;
}

static int
havedata(void*)
{
	return qlen(mic.q) > 0 || !mic.run;
}

static void
mickproc(void*)
{
	short out[BUFSZ/2];
	ulong a;
	int last, n;

	setpri(PriHi);
	while(mic.run){
		tsleep(&up->sleep, return0, nil, 10);
		mic.polls++;
		if((R(InIntRaw) & InSucEof) == 0){
			/*
			 * 250 ms without a closed buffer: the DMA or the
			 * receiver stopped.  Say what GDMA shows on the UART
			 * (the first few times) and start both again.
			 */
			if(++mic.idle >= 25){
				mic.idle = 0;
				mic.stalls++;
				if(mic.stalls <= 5)
					print("mic: stall %lud raw %#lux state %#lux dscr %#lux eof %#lux rxconf %#lux\n",
						mic.stalls, R(InIntRaw), R(InState), R(InDscr),
						R(InSucEofDes), R(RxConf));
				restart();
			}
			continue;
		}
		mic.idle = 0;
		R(InIntClr) = InSucEof;
		a = R(InSucEofDes);
		if(a < (ulong)&desc[0] || a >= (ulong)&desc[NDESC])
			continue;
		last = (a - (ulong)&desc[0]) / sizeof(Desc);
		n = 0;
		for(;;){
			takebuf(mic.tail, out);
			n++;
			if(mic.tail == last)
				break;
			mic.tail = (mic.tail+1) % NDESC;
		}
		mic.tail = (last+1) % NDESC;
		if(n >= NDESC)
			mic.overruns++;
		mic.ok = 1;
		wakeup(&mic.rr);
	}
	mic.alive = 0;
	wakeup(&mic.kr);
	pexit("", 0);
}

static void
micstart(void)
{
	mic.tail = 0;
	mic.idle = 0;
	mic.dcx = mic.dcy = 0;
	mic.seeded = 0;
	i2cpinconf(BOARD_MIC_EN, 0, 0);
	i2cpinset(BOARD_MIC_EN, 1);
	delay(20);		/* no tsleep: a kill here would leave it half on */
	if(hwstart() < 0){
		hwstop();
		error("mic: i2s did not take the configuration");
	}
	mic.run = 1;
	mic.alive = 1;
	kproc("mic", mickproc, nil, 0);
}

static void
micstop(void)
{
	mic.run = 0;
	while(mic.alive){
		if(waserror())
			continue;	/* killed: the kproc must end all the same */
		tsleep(&mic.kr, stopped, nil, 100);
		poperror();
	}
	hwstop();
}

/*
 * Light sleep stops the I2S and DMA clocks with a transfer under way.
 * The receiver stops before and starts again after; a program that is
 * recording loses the time slept and nothing else.  michw is held in
 * between, so an open or a close waits for the wake.
 */
static int	michalted;	/* 1 locked, 2 locked and it was running */

static void
micoff(void)
{
	qlock(&michw);
	michalted = 1;
	if(mic.busy && mic.run){
		michalted = 2;
		micstop();
	}
}

static void
micon(void)
{
	int was;

	was = michalted;
	michalted = 0;
	if(was == 0)
		return;
	if(waserror()){
		qunlock(&michw);
		nexterror();
	}
	if(was == 2 && !mic.run)
		micstart();
	micslept++;
	poperror();
	qunlock(&michw);
}

/*
 * /dev/mic open: power the microphone, let it settle (20 ms in the
 * Seeed example), start the receiver and the kproc.  One reader at a
 * time.
 */
void
pdmopen(void)
{
	lock(&mic);
	if(mic.busy){
		unlock(&mic);
		error(Einuse);
	}
	mic.busy = 1;
	unlock(&mic);

	qlock(&michw);
	if(waserror()){
		mic.busy = 0;
		qunlock(&michw);
		nexterror();
	}
	sleephook("mic", micoff, micon);
	if(mic.q == nil)
		mic.q = qopen(QLIMIT, 0, nil, nil);
	if(mic.q == nil)
		error(Enomem);
	qreopen(mic.q);
	qflush(mic.q);
	mic.bytes = mic.drops = mic.overruns = mic.polls = mic.stalls = 0;
	mic.ok = 0;
	mic.rawmin = mic.rawmax = 0;
	mic.warm = Warmup;
	micstart();
	poperror();
	qunlock(&michw);
	print("mic: on, slot %s, gain %d\n", slotname[mic.slot], mic.gain);
}

void
pdmclose(void)
{
	qlock(&michw);
	micstop();
	qhangup(mic.q, nil);
	print("mic: off, %lud bytes, drops %lud overruns %lud stalls %lud, last raw %d..%d\n",
		mic.bytes, mic.drops, mic.overruns, mic.stalls, mic.rawmin, mic.rawmax);
	mic.busy = 0;
	qunlock(&michw);
}

/*
 * Reads whole samples.  Waits at most 1 s for the first byte: without
 * a microphone (or in QEMU, where I2S0 and GDMA do nothing) the read
 * fails instead of hanging.
 */
long
pdmread(void *a, long n)
{
	ulong t0;
	int slept;

	n &= ~1L;
	if(n <= 0)
		return 0;
	/*
	 * A wakeup ends the tsleep whether or not the condition holds:
	 * the kproc wakes us for each closed buffer, also the 8 of the
	 * warm-up that it drops.  Wait the whole second, not one buffer
	 * (the read gave up at ~50 ms, inside the warm-up, every time).
	 */
Again:
	slept = micslept;
	t0 = TK2MS(MACHP(0)->ticks);
	while(qlen(mic.q) == 0 && mic.run && TK2MS(MACHP(0)->ticks) - t0 < 1000)
		tsleep(&mic.rr, havedata, nil, 1000 - (TK2MS(MACHP(0)->ticks) - t0));
	if(qlen(mic.q) == 0 && michalted){
		qlock(&michw);		/* until the wake */
		qunlock(&michw);
	}
	if(qlen(mic.q) == 0 && slept != micslept && mic.run)
		goto Again;
	if(qlen(mic.q) == 0)
		error(mic.ok ? "mic: no data (stalled)" : "mic: no data from the microphone");
	return qread(mic.q, a, n);
}

char*
pdmstat(char *p, char *e)
{
	return seprint(p, e, "rate %d bits 16 chans 1 gain %d slot %s on %d bytes %lud drops %lud overruns %lud stalls %lud polls %lud raw %d %d\n",
		Rate, mic.gain, slotname[mic.slot], mic.busy, mic.bytes, mic.drops,
		mic.overruns, mic.stalls, mic.polls, mic.rawmin, mic.rawmax);
}

void
pdmctl(char *s)
{
	int g;

	if(strncmp(s, "gain ", 5) == 0){
		g = strtol(s+5, nil, 0);
		if(g < 1 || g > 64)
			error("mic: gain is 1..64");
		mic.gain = g;
		return;
	}
	if(strncmp(s, "slot ", 5) == 0){
		for(g = 1; g < nelem(slotname); g++)
			if(strcmp(s+5, slotname[g]) == 0){
				mic.slot = g;	/* takes effect at the next open */
				return;
			}
		error("mic: slot is left, right or both");
	}
	error("mic: use \"gain N\" (1..64) or \"slot left|right|both\"");
}
