/*
 * ESP32-S3 flash: root FS window in the cache MMU.
 *
 * The Sticky's flash has 32 MB (W25Q256, JEDEC ef 4019), but the app uses
 * only the lower 16 MB: the S3 cache maps DROM flash in 64 KB pages and,
 * with the current bootloader (no CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_*),
 * the flash address is 24 bits.  See docs/port-plan.md §67.
 *
 * The cache MMU (0x600C5000, 512 64-KB entries, shared between the I and D
 * buses) is already occupied like this:
 *
 *   entries   0..5    app IROM    0x42000020 (the 6 pages of code)
 *   entry     64      app DROM    0x3C400020 (app_desc; the FS no longer
 *                                     lives here, see §52/§67)
 *   entries 128..255  PSRAM       0x3C800000 (8 MB, psram.c)
 *
 * The rest is free.  Since linear DROM/PSRAM is 0x3C000000-0x3E000000
 * (32 MB / 512 entries), entries 256..511 are a 16 MB window at
 * 0x3D000000.  Instead of a page cache or SPI1 commands, we map the
 * ENTIRE `rootfs' partition at once:
 *
 *   0x3D000000  root FS window (entries 256..477; partition <= 13.875 MB)
 *   0x3DE00000  one-page window for the partition table (entry
 *               478 -> flash page 0, table at 0x8000)
 *
 * After mapping, devroot reads byte by byte, exactly as it read from DROM:
 * no page cache, no user command, no MMU switch at runtime (and therefore
 * no cache disable / code in IRAM).
 *
 * The partition table is read from flash (there is no build constant): the
 * kernel finds the partition by the `rootfs' label, checks 64 KB alignment
 * and maps it.  If the table does not exist (old image), the partition is
 * not found or the geometry does not fit, flashinit() returns a negative
 * code and rootsel.c falls back to the console FS embedded in DRAM.
 *
 * The window is built once at boot; flash is read-only for the kernel, so
 * there is no cache coherence to maintain.
 *
 * A/B slots (OTA, see ota.c and docs/ota.md): the table may hold two app
 * partitions (`ota_0', `ota_1') and two root FS partitions (`rootfs0',
 * `rootfs1').  Kernel and root FS go as a pair: the root FS image is only
 * accepted by the kernel built with it (rootsel.c), so slot N's kernel
 * mounts `rootfsN'.  The running slot is read from the cache MMU: the
 * bootloader mapped the app's DROM page (entry 64) to the partition it
 * chose, so the partition that holds that flash page is the running one.
 * An old table (one `factory' app and one `rootfs') still boots as before.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	MMUBASE		= 0x600C5000,	/* cache MMU table */
	MMUINVALID	= 1<<14,	/* 1 = entrada invalida */
	MMUTYPE		= 1<<15,	/* 1 = PSRAM, 0 = flash */
	MMUVADDRMASK	= 0x1ffffff,	/* 512 entradas * 64 KB = 32 MB */

	MMUPAGE		= 0x10000,
	FLASHMAX	= 0x1000000,	/* 16 MB: 24-bit cache limit */

	/* free windows (see the comment above) */
	FLASHWIN	= 0x3D000000,	/* entradas 256..477 (222 paginas) */
	FLASHENTRY	= (FLASHWIN & MMUVADDRMASK) >> 16,
	FLASHWINMAX	= 0xDE0000,	/* 13.875 MB: entry 478 is the table */
	PARTWIN		= 0x3DE00000,	/* entry 478: flash page 0 */
	PARTENTRY	= (PARTWIN & MMUVADDRMASK) >> 16,

	PARTOFF		= 0x8000,	/* IDF partition table */
	PARTMAX		= 0x1000,	/* one sector */
	PARTLABEL	= 16,

	/* data partition (type 1); subtype 0x40 = "ours" */
	PTDATA		= 1,
};

int	flashok;			/* 1 = janela mapeada */
ulong	flashrootoff;			/* offset of the rootfs partition */
ulong	flashrootlen;			/* size of the partition */
char	flashrootname[PARTLABEL+1];	/* its label: rootfs, rootfs0 or rootfs1 */

ulong	flashappoff;			/* flash offset of the running app partition */
ulong	flashapplen;
int	flashappsub = -1;		/* its subtype: 0 factory, 0x10+N ota_N */

static int	flasherr;		/* first error (do not try again) */

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

/*
 * Find the partition `label' in the table (32 bytes per entry; the last
 * valid entry is the MD5 with magic 0xEBEB, so the loop stops at the first
 * magic different from 0xAA50).
 *
 * It is not static: flashwr.c uses the same search to find the `data'
 * partition (after flashinit, which is what maps page 0 at PARTWIN).
 */
int
flashpart(char *label, ulong *offp, ulong *sizep)
{
	return flashfind(PTDATA, -1, label, offp, sizep, nil);
}

/*
 * The general search: partition of `type' (0 app, 1 data) whose subtype
 * is `sub' (-1 = any) and whose label is `label' (nil = any).  The
 * subtype found goes to *subp (if not nil).  Same return codes as
 * flashpart.
 */
int
flashfind(int type, int sub, char *label, ulong *offp, ulong *sizep, int *subp)
{
	uchar *p;
	char name[PARTLABEL+1];
	int i;

	p = (uchar*)(PARTWIN + PARTOFF);
	for(i = 0; i < PARTMAX/32; i++, p += 32){
		if(p[0] == 0xff && p[1] == 0xff)
			break;
		if(p[0] != 0xaa || p[1] != 0x50)
			break;
		if(p[2] != type)
			continue;
		if(sub >= 0 && p[3] != sub)
			continue;
		if(label != nil){
			memmove(name, p+12, PARTLABEL);
			name[PARTLABEL] = 0;
			if(strcmp(name, label) != 0)
				continue;
		}
		*offp = le32(p+4);
		*sizep = le32(p+8);
		if(subp != nil)
			*subp = p[3];
		return 0;
	}
	return -2;
}

/*
 * Which app partition is running: the one that holds the flash page the
 * bootloader mapped for the app's DROM (cache MMU entry of DROM_BASE).
 * Sets flashappoff/len/sub; flashappsub stays -1 if nothing matches.
 */
static void
flashapp(void)
{
	volatile ulong *mmu;
	ulong e, page, off, size;
	uchar *p;
	int i;

	mmu = (volatile ulong*)MMUBASE;
	e = mmu[(DROM_BASE & MMUVADDRMASK) >> 16];
	if(e & (MMUINVALID|MMUTYPE))
		return;
	page = (e & 0x3fff) << 16;
	p = (uchar*)(PARTWIN + PARTOFF);
	for(i = 0; i < PARTMAX/32; i++, p += 32){
		if(p[0] != 0xaa || p[1] != 0x50)
			break;
		if(p[2] != 0)		/* app */
			continue;
		off = le32(p+4);
		size = le32(p+8);
		if(page >= off && page - off < size){
			flashappoff = off;
			flashapplen = size;
			flashappsub = p[3];
			return;
		}
	}
}

/*
 * The root FS that goes with the running kernel: `rootfsN' for slot
 * ota_N, `rootfs' for a factory app (the old one-slot table).  A table
 * with only `rootfs' serves any slot (an image written by hand).
 */
static int
flashrootpart(ulong *offp, ulong *sizep)
{
	if(flashappsub >= 0x10 && flashappsub < 0x20){
		snprint(flashrootname, sizeof flashrootname, "rootfs%d", flashappsub - 0x10);
		if(flashpart(flashrootname, offp, sizep) == 0)
			return 0;
	}
	strcpy(flashrootname, "rootfs");
	return flashpart(flashrootname, offp, sizep);
}

/*
 * Map the partition pages into the window and invalidate the D-cache for
 * the range (no line of it may be valid from another mapping).  The ROM
 * counts cache-line items (DCACHELINE) -- see cacheinvalidate() in psram.c.
 */
static void
flashmap(ulong off, ulong size)
{
	volatile ulong *mmu;
	ulong npg, i;

	mmu = (volatile ulong*)MMUBASE;
	npg = (size + MMUPAGE-1) / MMUPAGE;
	for(i = 0; i < npg; i++)
		mmu[FLASHENTRY + i] = (off >> 16) + i;
	cacheinvalidate(FLASHWIN, npg*MMUPAGE);
}

/*
 * Build the root FS window.  Returns 0 or a negative code:
 *
 *   -1  what is at 0x8000 does not look like a partition table
 *   -2  no `rootfs' partition
 *   -3  bad geometry (offset not on a 64 KB boundary, zero size, end > 16 MB)
 *   -4  partition larger than the window (13.875 MB)
 *
 * After the first error the result is cached (flasherr): later calls return
 * the same code without trying again.
 */
int
flashinit(void)
{
	volatile ulong *mmu;
	ulong off, size;
	int e;

	if(flashok)
		return 0;
	if(flasherr){
		e = flasherr;
		return e;
	}
	mmu = (volatile ulong*)MMUBASE;

	/* the partition table is on flash page 0 */
	mmu[PARTENTRY] = 0;		/* pagina 0, tipo flash */
	cacheinvalidate(PARTWIN, MMUPAGE);
	flashapp();
	if(flashappsub >= 0)
		print("flash: app em 0x%lux (%lud KB, %s%d)\n", flashappoff, flashapplen/1024,
			flashappsub == 0 ? "factory" : "ota_",
			flashappsub == 0 ? 0 : flashappsub - 0x10);
	e = flashrootpart(&off, &size);
	if(e != 0){
		flasherr = e;
		print("flash: particao '%s' nao encontrada na tabela em %p: %d\n",
			flashrootname, (void*)(PARTWIN+PARTOFF), e);
		return e;
	}
	if((off & (MMUPAGE-1)) != 0 || size == 0 || off > FLASHMAX ||
	   size > FLASHMAX - off){
		flasherr = -3;
		print("flash: particao '%s' em 0x%ux com %lud bytes: geometria invalida\n",
			flashrootname, off, size);
		return -3;
	}
	if(size > FLASHWINMAX){
		flasherr = -4;
		print("flash: particao '%s' com %lud KB nao cabe na janela de %lud KB\n",
			flashrootname, size/1024, FLASHWINMAX/1024);
		return -4;
	}

	flashrootoff = off;
	flashrootlen = size;
	flashmap(off, size);
	flashok = 1;
	print("flash: root FS na particao %s 0x%ux (%lud KB, %lud paginas de 64 KB) na janela %p\n",
		flashrootname, off, size/1024, (size + MMUPAGE-1)/MMUPAGE, (void*)FLASHWIN);
	return 0;
}

/*
 * Read n bytes from the rootfs partition into buf.  `off' is relative to
 * the start of the partition (the same space as the window).  Returns 0
 * or -1.
 *
 * For large volumes (the FS sum at boot, devroot) use flashat(), which
 * returns the pointer straight into the window -- it is the same kind of
 * access devroot did on DROM.
 */
int
flashread(ulong off, void *buf, ulong n)
{
	if(!flashok || off > flashrootlen || n > flashrootlen - off)
		return -1;
	memmove(buf, (uchar*)FLASHWIN + off, n);
	return 0;
}

void*
flashat(ulong off)
{
	if(!flashok || off > flashrootlen)
		return nil;
	return (void*)(FLASHWIN + off);
}
