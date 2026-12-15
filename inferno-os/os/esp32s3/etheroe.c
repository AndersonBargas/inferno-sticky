/*
 * OpenCores ethmac ("open_eth") as #l: the network card that Espressif's
 * QEMU puts in the esp32s3 machine (-nic user,model=open_eth), at
 * 0x600CD000.  It does not exist on the silicon -- the address is not a
 * peripheral there -- so this driver is only linked into QEMU images
 * (QEMUETH=1).  It is what lets the IP stack, DHCP, TCP and 9P over TCP
 * be tested without the radio.
 *
 * Polled: a kproc looks at the receive descriptors and drains the
 * output queue every tick.  Buffers live in DRAM (.bss) because QEMU
 * DMAs straight from the guest's physical addresses.
 *
 * Register layout and descriptor format from IDF's
 * components/esp_eth/src/openeth/openeth.h.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "../port/netif.h"
#include "etherif.h"

enum {
	Base		= 0x600CD000,
	Moder		= 0x00,
	IntSource	= 0x04,
	IntMask		= 0x08,
	Packetlen	= 0x18,
	TxBdNum		= 0x20,
	MacAddr0	= 0x40,
	MacAddr1	= 0x44,
	Desc		= 0x400,

	MRxen		= 1<<0,
	MTxen		= 1<<1,
	MPro		= 1<<5,
	MRst		= 1<<11,
	ModerDefault	= 0xA000,

	/* descriptor word 0: flags in 0..15, length in 16..31 */
	DReady		= 1<<15,	/* tx: rd, rx: e (owned by the card) */
	DIrq		= 1<<14,
	DWrap		= 1<<13,
	DPad		= 1<<12,
	DCrc		= 1<<11,

	Ntx		= 2,
	Nrx		= 8,
	Bufsize		= 1600,
};

#define	R(o)		(*(volatile ulong*)(Base+(o)))
#define	DW0(i)		(*(volatile ulong*)(Base+Desc+8*(i)))
#define	DW1(i)		(*(volatile ulong*)(Base+Desc+8*(i)+4))

typedef struct Ctlr Ctlr;
struct Ctlr {
	int	txi;
	int	rxi;
	Rendez	r;
	ulong	ntx, nrx, rxdrop;
};

static uchar	txbuf[Ntx][Bufsize];
static uchar	rxbuf[Nrx][Bufsize];
static Ctlr	oectlr;
static int	oestarted;

static int
oetxwork(void *a)
{
	Ether *e;

	e = a;
	return qlen(e->oq) > 0 || (DW0(Ntx + oectlr.rxi) & DReady) == 0;
}

static void
oerx(Ether *e)
{
	Ctlr *c;
	ulong w;
	int len;
	Block *b;

	c = e->ctlr;
	for(;;){
		w = DW0(Ntx + c->rxi);
		if(w & DReady)
			break;
		len = w >> 16;
		if(len > 4 && len <= Bufsize){
			b = iallocb(len);
			if(b != nil){
				memmove(b->wp, rxbuf[c->rxi], len);
				b->wp += len;
				etheriq(e, b, 1);
				c->nrx++;
			}else
				c->rxdrop++;
		}
		DW0(Ntx + c->rxi) = DReady | DIrq | (c->rxi == Nrx-1 ? DWrap : 0);
		c->rxi = (c->rxi + 1) % Nrx;
	}
}

static void
oetx(Ether *e)
{
	Ctlr *c;
	Block *b;
	int len;

	c = e->ctlr;
	while((DW0(c->txi) & DReady) == 0 && (b = qget(e->oq)) != nil){
		len = BLEN(b);
		if(len > Bufsize)
			len = Bufsize;
		memmove(txbuf[c->txi], b->rp, len);
		freeb(b);
		DW1(c->txi) = (ulong)txbuf[c->txi];
		DW0(c->txi) = (len << 16) | DReady | DPad | DCrc |
			(c->txi == Ntx-1 ? DWrap : 0);
		c->txi = (c->txi + 1) % Ntx;
		c->ntx++;
	}
}

static void
oekproc(void *a)
{
	Ether *e;

	e = a;
	for(;;){
		tsleep(&oectlr.r, oetxwork, e, MS2HZ);	/* 1 tick; MS2TK(1) is 0 */
		oerx(e);
		oetx(e);
	}
}

static void
oetransmit(Ether *e)
{
	wakeup(&((Ctlr*)e->ctlr)->r);
}

static void
oeattach(Ether *e)
{
	if(oestarted)
		return;
	oestarted = 1;
	R(Moder) |= MRxen | MTxen | MPro;
	kproc("etheroe", oekproc, e, 0);
}

static long
oeifstat(Ether *e, void *a, long n, ulong off)
{
	char buf[128];
	Ctlr *c;

	c = e->ctlr;
	snprint(buf, sizeof buf, "tx %lud rx %lud rxdrop %lud oq %d\n",
		c->ntx, c->nrx, c->rxdrop, qlen(e->oq));
	return readstr(off, a, n, buf);
}

static int
oereset(Ether *e)
{
	int i;

	if(R(Moder) != ModerDefault)
		return -1;	/* no card (or not QEMU) */
	R(Moder) |= MRst;
	R(Moder) &= ~MRst;
	R(IntMask) = 0;
	R(TxBdNum) = Ntx;
	R(Packetlen) = (64 << 16) | Bufsize;

	/* a locally administered address */
	e->ea[0] = 0x02; e->ea[1] = 0x00; e->ea[2] = 0x5e;
	e->ea[3] = 0x10; e->ea[4] = 0x00; e->ea[5] = 0x01;
	R(MacAddr0) = e->ea[5] | (e->ea[4]<<8) | (e->ea[3]<<16) | ((ulong)e->ea[2]<<24);
	R(MacAddr1) = e->ea[1] | (e->ea[0]<<8);

	for(i = 0; i < Ntx; i++){
		DW1(i) = (ulong)txbuf[i];
		DW0(i) = i == Ntx-1 ? DWrap : 0;
	}
	for(i = 0; i < Nrx; i++){
		DW1(Ntx + i) = (ulong)rxbuf[i];
		DW0(Ntx + i) = DReady | DIrq | (i == Nrx-1 ? DWrap : 0);
	}

	e->ctlr = &oectlr;
	e->mbps = 100;
	e->attach = oeattach;
	e->transmit = oetransmit;
	e->ifstat = oeifstat;
	return 0;
}

void
etheroelink(void)
{
	addethercard("open_eth", oereset);
}
