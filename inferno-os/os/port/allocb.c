#include	"u.h"
#include	"../port/lib.h"
#include	"mem.h"
#include	"dat.h"
#include	"fns.h"
#include	"../port/error.h"

enum
{
	Allocwait	= 2000,		/* ms allocb waits for memory */
	Hdrspc		= 64,		/* leave room for high-level headers */
	Leastdata	= 1460,		/* iallocleast: a full TCP segment */
	Bdead		= 0x51494F42,	/* "QIOB" */
};

struct
{
	Lock;
	ulong	bytes;
} ialloc;

/*
 *  allocate blocks (round data base address to 64 bit boundary).
 *  if mallocz gives us more than we asked for, leave room at the front
 *  for header.
 */
Block*
_allocb(int size)
{
	Block *b;
	ulong addr;
	int n;

	b = mallocz(sizeof(Block)+size+Hdrspc+(BY2V-1), 0);
	if(b == nil)
		return nil;

	b->next = nil;
	b->list = nil;
	b->free = nil;
	b->flag = 0;

	addr = (ulong)b;
	addr = ROUND(addr + sizeof(Block), BY2V);
	b->base = (uchar*)addr;
	b->lim = ((uchar*)b) + msize(b);
	b->rp = b->base;
	n = b->lim - b->base - size;
	b->rp += n & ~(BY2V-1);
	b->wp = b->rp;

	return b;
}

/*
 * Most callers are in the middle of something (a packet half built, a queue
 * locked, a kernel process with nobody to catch the error), so a shortage
 * that passes is waited for, as smalloc does, and only one that lasts is an
 * error.
 */
Block*
allocb(int size)
{
	Block *b;
	int ms;

	for(ms = 0; (b = _allocb(size)) == nil; ms += 20){
		if(up == nil || !islo() || ms >= Allocwait)
			exhausted("Blocks");
		tsleep(&up->sleep, return0, 0, 20);
	}
	setmalloctag(b, getcallerpc(&size));
	return b;
}

/*
 *  interrupt time allocation
 */
Block*
iallocb(int size)
{
	Block *b;

	if(ialloc.bytes > conf.ialloc){
		//print("iallocb: limited %lud/%lud\n", ialloc.bytes, conf.ialloc);
		return nil;
	}

	b = _allocb(size);
	if(b == nil){
		//print("iallocb: no memory %lud/%lud\n", ialloc.bytes, conf.ialloc);
		return nil;
	}
	setmalloctag(b, getcallerpc(&size));
	b->flag = BINTR;

	ilock(&ialloc);
	ialloc.bytes += b->lim - b->base;
	iunlock(&ialloc);

	return b;
}

void
freeb(Block *b)
{
	void *dead = (void*)Bdead;

	if(b == nil)
		return;

	/*
	 * drivers which perform non cache coherent DMA manage their own buffer
	 * pool of uncached buffers and provide their own free routine.
	 */
	if(b->free) {
		b->free(b);
		return;
	}
	if(b->flag & BINTR) {
		ilock(&ialloc);
		ialloc.bytes -= b->lim - b->base;
		iunlock(&ialloc);
	}

	/* poison the block in case someone is still holding onto it */
	b->next = dead;
	b->rp = dead;
	b->wp = dead;
	b->lim = dead;
	b->base = dead;

	free(b);
}

void
checkb(Block *b, char *msg)
{
	void *dead = (void*)Bdead;

	if(b == dead)
		panic("checkb b %s %lux", msg, b);
	if(b->base == dead || b->lim == dead || b->next == dead
	  || b->rp == dead || b->wp == dead){
		print("checkb: base 0x%8.8luX lim 0x%8.8luX next 0x%8.8luX\n",
			b->base, b->lim, b->next);
		print("checkb: rp 0x%8.8luX wp 0x%8.8luX\n", b->rp, b->wp);
		panic("checkb dead: %s\n", msg);
	}

	if(b->base > b->lim)
		panic("checkb 0 %s %lux %lux", msg, b->base, b->lim);
	if(b->rp < b->base)
		panic("checkb 1 %s %lux %lux", msg, b->base, b->rp);
	if(b->wp < b->base)
		panic("checkb 2 %s %lux %lux", msg, b->base, b->wp);
	if(b->rp > b->lim)
		panic("checkb 3 %s %lux %lux", msg, b->rp, b->lim);
	if(b->wp > b->lim)
		panic("checkb 4 %s %lux %lux", msg, b->wp, b->lim);

}

/*
 * What a conversation may keep of the data that arrived for it and nobody has
 * read (tcprcvwin, udpiput).  It counts against the limit of iallocb, and at
 * the limit every frame is dropped, and the console's input too.
 *
 * iallocshare: a conversation holds no more than what is left of 3/4 of the
 * limit.  One alone never notices; with others that do not read, each one gets
 * half of what the one before left.
 *
 * iallocleast: one that holds nothing may still take a little, out of the
 * last quarter, so that a program that reads goes on whatever the others hold.
 * The last 1/16 is for the frames on their way, and for data somebody is
 * already waiting for.
 */
int
iallocshare(void)
{
	return conf.ialloc/4*3 - ialloc.bytes;
}

int
iallocleast(int waiting)
{
	long n;

	n = conf.ialloc - ialloc.bytes;
	if(!waiting && n < (long)(conf.ialloc/16))
		return 0;
	n /= 16;
	return n > Leastdata ? n : Leastdata;
}

void
iallocsummary(void)
{
	print("ialloc %lud/%lud\n", ialloc.bytes, conf.ialloc);
}
