/*
 * microSD slot of the reTerminal Sticky, SPI mode, bit-banged.
 *
 * Pins (Seeed "Hardware Overview"; SD_EN from the epd.c notes):
 *
 *   SCK GPIO13   MOSI GPIO14   MISO GPIO12   CS GPIO8   SD_EN GPIO10
 *
 * SCK and MOSI are the e-ink panel's bus: every block takes the bus lock
 * from epd.c (spibuslock), which also hands CLK/MOSI back to plain GPIO
 * when the panel is using SPI2.  A panel refresh holds the bus for its
 * whole length, so a block read can wait for one (~1-2 s).  epdinit()
 * already powers the card (SD_EN=1) and deselects it (CS=1): the panel
 * needs that even without a card.
 *
 * Device #H (bound on /dev by the boot):
 *
 *   /dev/sd0data   the card as a byte array (reads and writes at any
 *                  offset; partial blocks are read-modify-write)
 *   /dev/sd0ctl    reading: "type=SDHC blocks=… size=…MB init=… rd=…
 *                  wr=… err=… back=… last=…"; writing "init" re-probes the card
 *
 * The card is probed on the first open (or "init"), not at boot: no
 * boot time spent without a card, and a card inserted later works.
 *
 * Inferno file systems on it:  disk/kfs (native, formatted with -r) or
 * dossrv for a FAT12/16 card (dossrv has no FAT32).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "board.h"

enum {
	PSCK	= BOARD_EPD_SCK,
	PMOSI	= BOARD_EPD_MOSI,
	PMISO	= BOARD_SD_MISO,
	PCS	= BOARD_SD_CS,

	BSIZE	= 512,

	/* commands */
	CMD0	= 0,		/* GO_IDLE_STATE */
	CMD8	= 8,		/* SEND_IF_COND */
	CMD9	= 9,		/* SEND_CSD */
	CMD10	= 10,		/* SEND_CID */
	CMD12	= 12,
	CMD16	= 16,		/* SET_BLOCKLEN */
	CMD17	= 17,		/* READ_SINGLE_BLOCK */
	CMD24	= 24,		/* WRITE_BLOCK */
	CMD55	= 55,		/* APP_CMD */
	CMD58	= 58,		/* READ_OCR */
	ACMD41	= 41,		/* SD_SEND_OP_COND */

	R1IDLE	= 0x01,
	R1ILL	= 0x04,

	TOKSTART = 0xFE,
};

enum {
	GPIOBASE	= 0x60004000,
	GOUT_W1TS	= 0x08,
	GOUT_W1TC	= 0x0C,
	GIN		= 0x3C,
};

#define	GW(r, v)	(*(volatile ulong*)(GPIOBASE+(r)) = (v))
#define	SCK_HI()	GW(GOUT_W1TS, 1UL<<PSCK)
#define	SCK_LO()	GW(GOUT_W1TC, 1UL<<PSCK)
#define	MOSI_HI()	GW(GOUT_W1TS, 1UL<<PMOSI)
#define	MOSI_LO()	GW(GOUT_W1TC, 1UL<<PMOSI)
#define	CS_HI()		GW(GOUT_W1TS, 1UL<<PCS)
#define	CS_LO()		GW(GOUT_W1TC, 1UL<<PCS)
#define	MISO()		((*(volatile ulong*)(GPIOBASE+GIN) >> PMISO) & 1)

typedef struct Card Card;
struct Card {
	QLock;
	int	ok;		/* probed and ready */
	int	hc;		/* SDHC/SDXC: block addressing */
	int	v2;
	uvlong	blocks;
	int	slow;		/* half-period delay in us (init: ~200 kHz) */
	char	*why;		/* last init failure */
	ulong	nread, nwrite, nerr, ninit;
	ulong	nback;		/* errors that a new init cured */
	uchar	id[32];		/* CSD and CID of the last card */
	ulong	gen;		/* counts the cards seen: qid.vers of an open sd0data */
	char	*last;		/* last request that failed (sd0ctl) */
	uchar	buf[BSIZE];
};

static Card card;

/* ---------------------------------------------------------- the wire */

static int
xfer(int out)
{
	int i, in;

	in = 0;
	for(i = 7; i >= 0; i--){
		if(out & (1<<i))
			MOSI_HI();
		else
			MOSI_LO();
		if(card.slow)
			microdelay(card.slow);
		SCK_HI();
		in = (in<<1) | MISO();
		if(card.slow)
			microdelay(card.slow);
		SCK_LO();
	}
	return in;
}

static void
pinsup(void)
{
	i2cpinconf(PMISO, 1, 1);	/* input, pull-up (the card is open drain at reset) */
	i2cpinconf(PCS, 0, 0);
	CS_HI();
	SCK_LO();
}

static void
deselect(void)
{
	CS_HI();
	xfer(0xFF);		/* the card releases MISO on the next clock */
}

/* wait until the card stops holding MISO low (busy); 0 ok */
static int
waitready(int ms)
{
	ulong t;

	t = MACHP(0)->ticks + (ms*HZ+999)/1000 + 1;
	while(xfer(0xFF) != 0xFF)
		if((long)(MACHP(0)->ticks - t) > 0)
			return -1;
	return 0;
}

/*
 * Send a command; returns the R1 byte (0xFF on timeout).  CS is left low
 * for the caller to read the rest of the response.
 */
static int
command(int cmd, ulong arg)
{
	int i, r, crc;

	CS_LO();
	if(cmd != CMD0 && waitready(500) < 0)
		return 0xFF;
	crc = 0x01;
	if(cmd == CMD0)
		crc = 0x95;
	else if(cmd == CMD8)
		crc = 0x87;
	xfer(0x40 | cmd);
	xfer(arg>>24);
	xfer(arg>>16);
	xfer(arg>>8);
	xfer(arg);
	xfer(crc);
	if(cmd == CMD12)
		xfer(0xFF);	/* stuff byte */
	for(i = 0; i < 10; i++){
		r = xfer(0xFF);
		if((r & 0x80) == 0)
			return r;
	}
	return 0xFF;
}

static int
acommand(int cmd, ulong arg)
{
	int r;

	r = command(CMD55, 0);
	deselect();
	if(r > 1)
		return r;
	return command(cmd, arg);
}

/* read a data block of n bytes after a command; 0 ok */
static int
readdata(uchar *p, int n)
{
	ulong t;
	int r;

	t = MACHP(0)->ticks + HZ/5 + 1;		/* 200 ms */
	while((r = xfer(0xFF)) == 0xFF)
		if((long)(MACHP(0)->ticks - t) > 0)
			return -1;
	if(r != TOKSTART)
		return -1;
	while(n-- > 0)
		*p++ = xfer(0xFF);
	xfer(0xFF);		/* CRC, not checked */
	xfer(0xFF);
	return 0;
}

/* ---------------------------------------------------------- the card */

static uvlong
csdblocks(uchar *csd)
{
	ulong csz, mult, rbl;

	if((csd[0] >> 6) == 1){		/* CSD v2: (C_SIZE+1) * 512 KB */
		csz = ((ulong)(csd[7] & 0x3F) << 16) | ((ulong)csd[8] << 8) | csd[9];
		return (uvlong)(csz + 1) * 1024;
	}
	/* CSD v1 */
	rbl = csd[5] & 0x0F;
	csz = ((ulong)(csd[6] & 0x03) << 10) | ((ulong)csd[7] << 2) | (csd[8] >> 6);
	mult = ((csd[9] & 0x03) << 1) | (csd[10] >> 7);
	return ((uvlong)(csz + 1) << (mult + 2)) << rbl >> 9;
}

static int
cardinit(void)
{
	uchar r7[4], csd[16], id[32];
	int i, r;
	ulong t;

	card.ok = 0;
	card.ninit++;
	card.slow = 2;			/* ~200 kHz while identifying */
	pinsup();
	for(i = 0; i < 10; i++)		/* >= 74 clocks with CS and MOSI high */
		xfer(0xFF);

	for(i = 0; i < 10; i++){
		r = command(CMD0, 0);
		deselect();
		if(r == R1IDLE)
			break;
	}
	if(r != R1IDLE){
		card.why = "no answer to CMD0 (no card?)";
		return -1;
	}

	card.v2 = 0;
	r = command(CMD8, 0x1AA);
	if(r == R1IDLE){
		for(i = 0; i < 4; i++)
			r7[i] = xfer(0xFF);
		deselect();
		if(r7[2] != 0x01 || r7[3] != 0xAA){
			card.why = "CMD8: voltage not accepted";
			return -1;
		}
		card.v2 = 1;
	}else
		deselect();

	t = MACHP(0)->ticks + HZ + 1;	/* the spec gives 1 s */
	for(;;){
		r = acommand(ACMD41, card.v2 ? 0x40000000 : 0);
		deselect();
		if(r == 0)
			break;
		if(r != R1IDLE || (long)(MACHP(0)->ticks - t) > 0){
			card.why = "ACMD41 did not finish";
			return -1;
		}
		tsleep(&up->sleep, return0, nil, 10);
	}

	card.hc = 0;
	if(card.v2){
		r = command(CMD58, 0);
		for(i = 0; i < 4; i++)
			r7[i] = xfer(0xFF);
		deselect();
		if(r == 0 && (r7[0] & 0x40))
			card.hc = 1;
	}
	if(!card.hc){
		r = command(CMD16, BSIZE);
		deselect();
		if(r != 0){
			card.why = "CMD16 rejected";
			return -1;
		}
	}

	card.slow = 0;			/* full bit-bang speed from here on */
	r = command(CMD9, 0);
	if(r != 0 || readdata(csd, sizeof csd) < 0){
		deselect();
		card.why = "CMD9 (CSD) failed";
		return -1;
	}
	deselect();
	memset(id, 0, sizeof id);
	memmove(id, csd, sizeof csd);
	r = command(CMD10, 0);
	if(r != 0 || readdata(id+16, 16) < 0)
		memset(id+16, 0, 16);	/* known by the CSD alone */
	deselect();
	if(card.gen == 0 || memcmp(id, card.id, sizeof id) != 0){
		memmove(card.id, id, sizeof id);
		card.gen++;
	}
	card.blocks = csdblocks(csd);
	card.why = nil;
	card.ok = 1;
	print("sd: %s, %llud blocks (%llud MB)\n", card.hc ? "SDHC/SDXC" : card.v2 ? "SDSC v2" : "SDSC v1",
		card.blocks, card.blocks >> 11);
	return 0;
}

static int
readblock(uvlong lba, uchar *p)
{
	int r;

	r = command(CMD17, card.hc ? lba : lba*BSIZE);
	if(r != 0 || readdata(p, BSIZE) < 0){
		deselect();
		card.nerr++;
		return -1;
	}
	deselect();
	card.nread++;
	return 0;
}

static int
writeblock(uvlong lba, uchar *p)
{
	int i, r;

	r = command(CMD24, card.hc ? lba : lba*BSIZE);
	if(r != 0){
		deselect();
		card.nerr++;
		return -1;
	}
	xfer(0xFF);
	xfer(TOKSTART);
	for(i = 0; i < BSIZE; i++)
		xfer(p[i]);
	xfer(0xFF);		/* CRC, ignored in SPI mode */
	xfer(0xFF);
	r = xfer(0xFF) & 0x1F;
	if(r != 0x05 || waitready(500) < 0){	/* data accepted, then busy */
		deselect();
		card.nerr++;
		return -1;
	}
	deselect();
	card.nwrite++;
	return 0;
}

/*
 * Bus and card locks around every card access.  The bus lock is the
 * panel's (epd.c); the card QLock keeps one request at a time.
 */
static void
cardlock(void)
{
	qlock(&card);
	if(waserror()){
		qunlock(&card);
		nexterror();
	}
	spibuslock();
	poperror();
}

static void
cardunlock(void)
{
	deselect();
	spibusunlock();
	qunlock(&card);
}

static void
sderror(char *s)
{
	card.last = s;
	error(s);
}

static void
samecard(ulong gen)
{
	if(gen != card.gen)
		sderror("sd: the card was changed");
}

/* probe the card if needed; called with the locks held, raises on failure */
static void
ensurecard(void)
{
	if(card.ok)
		return;
	if(cardinit() < 0)
		sderror(card.why ? card.why : "sd: init failed");
}

/*
 * A block that failed: the card may have been pulled out and put back,
 * or have lost its state in a supply glitch, and nothing but an init
 * brings it back (before, only `echo init').  Once per request.  A write
 * is repeated whole, which is harmless.  When another card answers, what
 * the caller has in mind (the FAT dossrv holds) is not on it: the files
 * open since before keep failing, and a new open sees the new card.
 */
static void
recover(ulong gen, int *tried)
{
	if((*tried)++)
		sderror(Eio);
	card.ok = 0;
	ensurecard();
	samecard(gen);
}

/* open and "init": probe under the locks */
static void
probe(int force)
{
	cardlock();
	if(waserror()){
		cardunlock();
		nexterror();
	}
	if(force)
		card.ok = 0;
	ensurecard();
	poperror();
	cardunlock();
}

/* ------------------------------------------------------------ device */

enum {
	Qdir,
	Qdata,
	Qctl,
};

static Dirtab sdtab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"sd0data",	{Qdata, 0},		0,	0660,
	"sd0ctl",	{Qctl, 0},		0,	0660,
};

static Chan*
sdattach(char *spec)
{
	return devattach('H', spec);
}

static Walkqid*
sdwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, sdtab, nelem(sdtab), devgen);
}

static int
sdstat(Chan *c, uchar *db, int n)
{
	sdtab[1].length = card.ok ? card.blocks*BSIZE : 0;
	return devstat(c, db, n, sdtab, nelem(sdtab), devgen);
}

static Chan*
sdopen(Chan *c, int omode)
{
	if((ulong)c->qid.path == Qdata)
		probe(0);
	c = devopen(c, omode, sdtab, nelem(sdtab), devgen);
	if((ulong)c->qid.path == Qdata)
		c->qid.vers = card.gen;
	return c;
}

static void
sdclose(Chan*)
{
}

static long
sdrdwr(int write, ulong gen, void *a, long n, vlong off)
{
	uchar *p;
	uvlong lba;
	long done, k, o;
	int r, tried;

	if(off < 0)
		error(Ebadarg);
	cardlock();
	if(waserror()){
		cardunlock();
		nexterror();
	}
	ensurecard();
	samecard(gen);
	p = a;
	done = 0;
	tried = 0;
	while(done < n){
		lba = (off + done) / BSIZE;
		if(lba >= card.blocks)
			break;
		o = (off + done) % BSIZE;
		k = BSIZE - o;
		if(k > n - done)
			k = n - done;
		if(!write){
			if(o == 0 && k == BSIZE)
				r = readblock(lba, p + done);
			else{
				r = readblock(lba, card.buf);
				if(r == 0)
					memmove(p + done, card.buf + o, k);
			}
		}else{
			if(o == 0 && k == BSIZE)
				r = writeblock(lba, p + done);
			else{
				r = readblock(lba, card.buf);
				if(r == 0){
					memmove(card.buf + o, p + done, k);
					r = writeblock(lba, card.buf);
				}
			}
		}
		if(r < 0){
			recover(gen, &tried);
			continue;	/* the same block again */
		}
		done += k;
	}
	if(tried)
		card.nback++;
	poperror();
	cardunlock();
	return done;
}

static long
sdread(Chan *c, void *a, long n, vlong off)
{
	char buf[200];

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, sdtab, nelem(sdtab), devgen);
	case Qdata:
		return sdrdwr(0, c->qid.vers, a, n, off);
	case Qctl:
		if(card.ok)
			snprint(buf, sizeof buf, "type=%s blocks=%llud size=%lludMB init=%lud rd=%lud wr=%lud err=%lud back=%lud last=%s\n",
				card.hc ? "SDHC" : card.v2 ? "SDv2" : "SDv1", card.blocks,
				card.blocks >> 11, card.ninit, card.nread, card.nwrite, card.nerr,
				card.nback, card.last ? card.last : "-");
		else
			snprint(buf, sizeof buf, "type=none init=%lud why=%s\n",
				card.ninit, card.why ? card.why : "not initialised");
		return readstr(off, a, n, buf);
	}
	error(Egreg);
	return 0;
}

static long
sdwrite(Chan *c, void *a, long n, vlong off)
{
	switch((ulong)c->qid.path){
	case Qdata:
		return sdrdwr(1, c->qid.vers, a, n, off);
	case Qctl:
		if(n >= 4 && strncmp(a, "init", 4) == 0){
			probe(1);
			return n;
		}
		error(Ebadctl);
	}
	error(Eperm);
	return 0;
}

Dev sddevtab = {
	'H',
	"sd",

	devreset,
	devinit,
	devshutdown,
	sdattach,
	sdwalk,
	sdstat,
	sdopen,
	devcreate,
	sdclose,
	sdread,
	devbread,
	sdwrite,
	devbwrite,
	devremove,
	devwstat,
};
