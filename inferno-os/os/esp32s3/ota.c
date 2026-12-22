/*
 * Over-the-air update with A/B slots and rollback (#O, bound on /dev).
 *
 * The flash holds two slots.  A slot is a PAIR: a kernel (app partition
 * `ota_N') and the root FS built with it (`rootfsN'); rootsel.c only
 * accepts the root FS image of the kernel it was built with, so the two
 * are always written and switched together.  `/data' is a partition of
 * its own and is never touched here.
 *
 * Switching slots is the ESP-IDF bootloader's job, exactly as in IDF:
 * the `otadata' partition holds two 32-byte entries (one per 4 KB sector)
 * with a sequence number, a state and a CRC; the bootloader boots the
 * slot of the valid entry with the highest sequence ((seq-1) % 2).  With
 * CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE (scripts/mkbootloader.sh) it also
 * does the rollback: an entry in state NEW becomes PENDING_VERIFY when it
 * boots, and an entry still PENDING_VERIFY at the NEXT boot becomes
 * ABORTED, so the other slot boots.  The running system confirms a good
 * boot by writing VALID.
 *
 * Everything is a file:
 *
 *   /dev/ota          status (slots, otadata entries, trial boot, writes)
 *   /dev/otakernel    the kernel of the OTHER slot (write kernel.bin here)
 *   /dev/otarootfs    the root FS of the other slot (write rootfs.img)
 *   /dev/otactl       commands:
 *       commit [s]    check both images in the other slot and boot it
 *                     once, as a trial; without `confirm' within s seconds
 *                     (default 600, 0 = no deadline) it reboots and the
 *                     bootloader goes back to this slot
 *       confirm       the trial boot is good: keep this slot
 *       rollback      go back to the other slot now (reboots)
 *       cancel        undo a commit that has not booted yet
 *       reboot        software reset
 *
 *   cat /n/host/kernel.bin >/dev/otakernel
 *   cat /n/host/rootfs.img >/dev/otarootfs
 *   echo commit >/dev/otactl; echo reboot >/dev/otactl
 *   ... the new system boots in trial ...
 *   echo confirm >/dev/otactl
 *
 * Safety rules (none of them can be turned off from /dev/otactl):
 *
 *   - only the slot that is NOT running is ever written, and only through
 *     flashwr.c's region guard (never the bootloader or the table);
 *   - while the running boot is a trial (not confirmed), the other slot is
 *     the way back, so writing it is refused;
 *   - commit reads both images back from flash and checks them (kernel:
 *     ESP image format, XOR checksum and the appended SHA-256; root FS:
 *     'RFS1' header and the sum of its data) before any otadata write;
 *   - an otadata entry is written to the sector that does NOT hold the
 *     active entry, so a power cut in the middle leaves the old entry;
 *     no entry is valid while it is being written or erased (selwrite);
 *   - on a trial boot whose root FS is refused (kernel and root FS from
 *     different builds), the kernel marks the slot INVALID and reboots
 *     into the other one at once;
 *   - a trial boot that is never confirmed goes back by itself: a kproc
 *     reboots at the deadline, and the RTC watchdog, armed for the
 *     deadline plus two minutes, resets the chip if the kernel hangs.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#ifdef KEYRING
#include "libsec.h"
#endif

enum {
	Qdir,
	Qota,
	Qctl,
	Qkernel,
	Qrootfs,
};

static Dirtab otatab[] = {
	".",		{Qdir, 0, QTDIR},	0,	0555,
	"ota",		{Qota, 0},		0,	0444,
	"otactl",	{Qctl, 0},		0,	0220,
	"otakernel",	{Qkernel, 0},		0,	0660,
	"otarootfs",	{Qrootfs, 0},		0,	0660,
};

enum {
	/* esp_ota_img_states_t (esp_flash_partitions.h) */
	StNew		= 0,
	StPending	= 1,
	StValid		= 2,
	StInvalid	= 3,
	StAborted	= 4,
	StUndef		= 0xffffffff,

	SECTOR		= 4096,
	SELSIZE		= 32,		/* esp_ota_select_entry_t */
	LABELSIZE	= 20,

	TRIALDEF	= 600,		/* s: default deadline of a trial boot */
	TRIALMAX	= 3600,
	WDTSLACK	= 120,		/* s: watchdog after the deadline */
	RTCSLOWHZ	= 136000,	/* RC_SLOW, the RTC watchdog clock */

	/* RTC watchdog (rtc_cntl_reg.h) */
	RWDTCONFIG0	= 0x60008098,
	RWDTCONFIG1	= 0x6000809C,
	RWDTFEED	= 0x600080AC,
	RWDTWPROTECT	= 0x600080B0,
	RWDTKEY		= 0x50D83AA1,

	/* ESP app image (esp_app_format.h) */
	IMGMAGIC	= 0xE9,
	IMGHDR		= 24,
	SEGHDR		= 8,
	CHIPS3		= 9,
	APPDESCMAGIC	= 0xABCD5432,

	/* root FS image (hostbuild/mkroot.py, rootsel.c) */
	RFSMAGIC	= 0x52465331,
	RFSVERSION	= 2,
	RFSHDR		= 64,

	BUFSIZE		= 1024,
};

typedef struct Otasel Otasel;
struct Otasel
{
	ulong	seq;
	uchar	label[LABELSIZE];
	ulong	state;
	ulong	crc;
};

typedef struct Wsess Wsess;
struct Wsess
{
	ulong	written;	/* bytes written in sequence from 0 */
	ulong	erased;		/* sectors erased up to here */
	int	open;
};

static struct {
	QLock;
	int	ok;			/* the table has both slots */
	char	why[96];		/* if not, why */
	ulong	appoff[2], applen[2];
	ulong	rootoff[2], rootlen[2];
	ulong	seloff, sellen;		/* otadata */
	int	run;			/* running slot, 0 or 1 */
	Otasel	sel[2];
	int	active;			/* active otadata entry, -1 none */
	int	trial;			/* running boot not confirmed */
	int	nortb;			/* state NEW at boot: bootloader without rollback */
	int	fallback;		/* the bootloader skipped the active slot */
	ulong	deadline;		/* s after boot; 0 = none */
	int	staged;			/* commit done, not booted yet */
	char	result[128];		/* last commit/check result */
	Wsess	w[2];			/* Qkernel, Qrootfs */
	Rendez	r;
} ota;

extern int	rootfsfull;		/* rootsel.c */

static uchar	otabuf[BUFSIZE];	/* commit checks (under ota's lock) */

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

static void
put32(uchar *p, ulong v)
{
	p[0] = v;
	p[1] = v>>8;
	p[2] = v>>16;
	p[3] = v>>24;
}

/*
 * CRC-32 of the sequence number, as the bootloader computes it:
 * esp_rom_crc32_le(UINT32_MAX, &seq, 4), i.e. the zlib CRC-32 of the 4
 * bytes started from 0 instead of ~0 (Python: binascii.crc32(b, 0xffffffff)).
 */
static ulong
selcrc(ulong seq)
{
	uchar b[4];
	ulong c;
	int i, k;

	put32(b, seq);
	c = 0;
	for(i = 0; i < 4; i++){
		c ^= b[i];
		for(k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
	}
	return ~c;
}

static int
selvalid(Otasel *s)
{
	if(s->seq == 0xffffffff || s->state == StInvalid || s->state == StAborted)
		return 0;
	return s->crc == selcrc(s->seq);
}

static int
selslot(Otasel *s)
{
	return (s->seq - 1) % 2;
}

static char*
selstatename(ulong st)
{
	switch(st){
	case StNew:	return "new";
	case StPending:	return "on trial";
	case StValid:	return "confirmed";
	case StInvalid:	return "invalid";
	case StAborted:	return "aborted";
	case StUndef:	return "no state";
	}
	return "?";
}

static int
selread(void)
{
	uchar b[SELSIZE];
	int i, a;

	for(i = 0; i < 2; i++){
		if(flashrgnread(ota.seloff, ota.sellen, i*SECTOR, b, SELSIZE) < 0)
			return -1;
		ota.sel[i].seq = le32(b);
		memmove(ota.sel[i].label, b+4, LABELSIZE);
		ota.sel[i].state = le32(b+24);
		ota.sel[i].crc = le32(b+28);
	}
	/* bootloader_common_get_active_otadata: the valid one with the larger seq */
	a = -1;
	for(i = 0; i < 2; i++)
		if(selvalid(&ota.sel[i]) && (a < 0 || ota.sel[i].seq > ota.sel[a].seq))
			a = i;
	ota.active = a;
	return 0;
}

/*
 * Entry i counts no more, from one 4-byte program on: with the CRC at zero
 * neither the bootloader nor selvalid() takes it.  An erase does not do for
 * that: a power loss in the middle may leave the entry valid and only its
 * state changed.
 */
static int
selkill(int i)
{
	uchar b[4], rb[4];

	memset(b, 0, sizeof b);
	if(flashrgnprog(ota.seloff, ota.sellen, i*SECTOR + 28, b, sizeof b) < 0 ||
	   flashrgnread(ota.seloff, ota.sellen, i*SECTOR + 28, rb, sizeof rb) < 0 ||
	   memcmp(b, rb, sizeof b) != 0)
		return -1;
	ota.sel[i].crc = 0;
	return 0;
}

/*
 * Write entry `s' into sector i of otadata (erase, program, read back).
 * The CRC covers only the sequence number, so the state goes first and the
 * CRC last: cut anywhere, the entry is not valid yet.
 */
static int
selwrite(int i, Otasel *s)
{
	uchar b[SELSIZE], rb[SELSIZE];

	put32(b, s->seq);
	memmove(b+4, s->label, LABELSIZE);
	put32(b+24, s->state);
	put32(b+28, s->crc);
	if(selvalid(&ota.sel[i]) && selkill(i) < 0)
		return -1;
	if(flashrgnerase(ota.seloff, ota.sellen, i*SECTOR, SECTOR) < 0)
		return -1;
	if(flashrgnprog(ota.seloff, ota.sellen, i*SECTOR, b, 28) < 0 ||
	   flashrgnprog(ota.seloff, ota.sellen, i*SECTOR + 28, b+28, 4) < 0)
		return -1;
	if(flashrgnread(ota.seloff, ota.sellen, i*SECTOR, rb, SELSIZE) < 0)
		return -1;
	if(memcmp(b, rb, SELSIZE) != 0)
		return -1;
	ota.sel[i] = *s;
	return 0;
}

/*
 * Change the state of entry i in place.  It is what IDF does for
 * confirm/invalidate.  A power loss in the middle loses the entry, and the
 * bootloader goes to the other slot.
 */
static int
selstate(int i, ulong state)
{
	Otasel s;

	s = ota.sel[i];
	s.state = state;
	return selwrite(i, &s);
}

/*
 * Make `slot' the one the bootloader boots: a new entry with the next
 * sequence that maps to the slot, written to the sector that does not
 * hold the active entry (esp_ota_set_boot_partition).
 */
static int
selselect(int slot, ulong state, ulong trial)
{
	Otasel s;
	ulong seq;
	int i;

	if(selread() < 0)
		return -1;
	seq = 0;
	if(ota.active >= 0)
		seq = ota.sel[ota.active].seq;
	seq++;
	while((seq - 1) % 2 != slot)
		seq++;
	i = ota.active < 0 ? 0 : !ota.active;
	memset(&s, 0xff, sizeof s);
	s.seq = seq;
	memset(s.label, 0, LABELSIZE);
	snprint((char*)s.label, LABELSIZE, "inferno t=%lud", trial);
	s.state = state;
	s.crc = selcrc(seq);
	if(selwrite(i, &s) < 0)
		return -1;
	return selread();
}

static ulong
seltrial(Otasel *s)
{
	char l[LABELSIZE+1], *p;

	memmove(l, s->label, LABELSIZE);
	l[LABELSIZE] = 0;
	p = strstr(l, "t=");
	if(p == nil)
		return TRIALDEF;
	return strtoul(p+2, nil, 10);
}

/*
 * The other slot is a way back when its entry is valid and maps to it.
 */
static int
otherbootable(void)
{
	int i;

	for(i = 0; i < 2; i++)
		if(selvalid(&ota.sel[i]) && selslot(&ota.sel[i]) == !ota.run &&
		   ota.sel[i].state != StNew && ota.sel[i].state != StPending)
			return 1;
	return 0;
}

/*
 * The bootloader rewrites an entry to change its state (trial, aborted) in
 * one program, and a power loss there can leave it valid with a state that
 * is none: it would boot this slot for good, unconfirmed.
 */
static int
seltorn(Otasel *s)
{
	if(s->state == StUndef)		/* IDF's tools write that; we do not */
		return memcmp(s->label, "inferno", 7) == 0;
	return s->state > StAborted;
}

/*
 * RTC watchdog: armed for a trial boot, as a backstop to the deadline
 * kproc (a hung kernel does not run kprocs).  Stage 0 resets the system;
 * the bootloader then finds the entry still PENDING_VERIFY and aborts it.
 */
void
rwdtarm(ulong secs)
{
	*(volatile ulong*)RWDTWPROTECT = RWDTKEY;
	*(volatile ulong*)RWDTCONFIG0 = 0;
	*(volatile ulong*)RWDTCONFIG1 = secs * RTCSLOWHZ;
	*(volatile ulong*)RWDTCONFIG0 = 1UL<<31 |	/* enable */
		3UL<<28 |				/* stage 0: reset system */
		7UL<<16 | 7UL<<13 |			/* reset pulse lengths */
		1UL<<9;					/* pause in sleep */
	*(volatile ulong*)RWDTFEED = 1UL<<31;
	*(volatile ulong*)RWDTWPROTECT = 0;
}

void
rwdtoff(void)
{
	*(volatile ulong*)RWDTWPROTECT = RWDTKEY;
	*(volatile ulong*)RWDTCONFIG0 = 0;
	*(volatile ulong*)RWDTWPROTECT = 0;
}

/* the RTC watchdog holds the deadline of a trial: health.c leaves it alone */
int
otaontrial(void)
{
	return ota.trial && ota.deadline != 0;
}

/*
 * Called by main() after rootfsinit/flashwrinit, before the first proc.
 */
void
otainit(void)
{
	ulong off, len;
	int sub, i;
	Otasel *s;

	/* flashok implies a kernel running from ota_0/ota_1 (flash.c) */
	if(!flashok){
		snprint(ota.why, sizeof ota.why, "no A/B table, or not running from an ota_0/ota_1 slot");
		print("ota: off: %s\n", ota.why);
		return;
	}
	ota.run = flashappsub - 0x10;
	for(i = 0; i < 2; i++){
		char name[16];

		if(flashfind(0, 0x10+i, nil, &ota.appoff[i], &ota.applen[i], &sub) < 0){
			snprint(ota.why, sizeof ota.why, "no ota_%d partition", i);
			goto Off;
		}
		snprint(name, sizeof name, "rootfs%d", i);
		if(flashpart(name, &ota.rootoff[i], &ota.rootlen[i]) < 0){
			snprint(ota.why, sizeof ota.why, "no %s partition", name);
			goto Off;
		}
	}
	if(flashfind(1, 0x00, nil, &off, &len, nil) < 0 || len < 2*SECTOR || off % SECTOR){
		snprint(ota.why, sizeof ota.why, "no otadata partition");
		goto Off;
	}
	ota.seloff = off;
	ota.sellen = 2*SECTOR;
	if(selread() < 0){
		snprint(ota.why, sizeof ota.why, "otadata unreadable");
		goto Off;
	}
	ota.ok = 1;
	if(0){
Off:
		print("ota: off: %s\n", ota.why);
		return;
	}

	if(ota.active >= 0){
		s = &ota.sel[ota.active];
		if(selslot(s) != ota.run)
			ota.fallback = 1;
		else if(seltorn(s) && otherbootable()){
			print("ota: the trial of slot %d was cut by a power loss; going back to slot %d\n",
				ota.run, !ota.run);
			if(selkill(ota.active) == 0){
				delay(100);
				reboot();
			}
			print("ota: cannot write otadata\n");
		}else if(s->state == StPending || s->state == StNew){
			ota.trial = 1;
			ota.nortb = s->state == StNew;
			ota.deadline = seltrial(s);
			if(ota.deadline > TRIALMAX)
				ota.deadline = TRIALMAX;
		}
	}
	print("ota: running slot %d (ota_%d 0x%lux, rootfs%d 0x%lux)%s\n",
		ota.run, ota.run, ota.appoff[ota.run], ota.run, ota.rootoff[ota.run],
		ota.trial ? " on trial" : "");
	if(ota.fallback)
		print("ota: otadata asks for slot %d, but the bootloader fell back to this one (image rejected)\n",
			!ota.run);
	if(!ota.trial)
		return;
	if(ota.nortb)
		print("ota: the bootloader has no rollback (state NEW at boot); rebuild it with scripts/mkbootloader.sh\n");

	/*
	 * Self-test of the trial boot: the root FS of this slot must be the
	 * one built with this kernel.  If not, nothing on this slot works;
	 * go back now when there is a way back.
	 */
	if(!rootfsfull){
		print("ota: trial boot with the root FS rejected\n");
		if(otherbootable()){
			print("ota: marking slot %d invalid and going back to slot %d\n",
				ota.run, !ota.run);
			if(selstate(ota.active, StInvalid) == 0){
				delay(100);
				reboot();
			}
			print("ota: cannot write otadata\n");
		}
		return;
	}
	if(ota.deadline){
		rwdtarm(ota.deadline + WDTSLACK);
		print("ota: trial boot; confirm within %lud s (echo confirm >/dev/otactl) or it goes back to slot %d\n",
			ota.deadline, !ota.run);
	}else
		print("ota: trial boot with no deadline; confirm with echo confirm >/dev/otactl\n");
}

static ulong
uptime(void)
{
	return TK2SEC(m->ticks);
}

static void
otatrialproc(void *a)
{
	USED(a);
	for(;;){
		if(!ota.trial || ota.deadline == 0){
			sleep(&ota.r, return0, nil);
			continue;
		}
		tsleep(&ota.r, return0, nil, 1000);
		if(ota.trial && uptime() >= ota.deadline){
			print("ota: trial boot not confirmed within %lud s; going back to slot %d\n",
				ota.deadline, !ota.run);
			delay(100);
			reboot();
		}
	}
}

/*
 * For sleep.c.  A slot open for writing would lose its download (the
 * network stops), and the deadline of a trial boot counts uptime, which
 * includes the time slept: the device would wake up only to go back.
 */
char*
otabusy(void)
{
	if(ota.w[0].open || ota.w[1].open)
		return "sleep: a system update is being written";
	if(ota.trial && ota.deadline != 0)
		return "sleep: trial boot not confirmed yet (echo confirm >/dev/otactl)";
	return nil;
}

/*
 * Called by kdemoproc (there is a proc): the deadline kproc.
 */
void
otastart(void)
{
	if(ota.ok && ota.trial && ota.deadline)
		kproc("otatrial", otatrialproc, nil, 0);
}

/*
 * Checks of what is in the other slot.  Both read the images back by SPI
 * command (what is really in the chip).  0 or -1 with ota.result set.
 */
static int
checkkernel(int slot, ulong *lenp)
{
	ulong base, plen, off, segl, n, i, j, k, appdesc;
	uchar h[IMGHDR], sh[SEGHDR], sum, *b;
	int nseg, hashed;
#ifdef KEYRING
	DigestState *ds;
	uchar dg[SHA256dlen], want[SHA256dlen];
#endif

	base = ota.appoff[slot];
	plen = ota.applen[slot];
	b = otabuf;
	if(flashrgnread(base, plen, 0, h, IMGHDR) < 0)
		goto Rd;
	if(h[0] != IMGMAGIC){
		snprint(ota.result, sizeof ota.result, "kernel: no image (magic %02ux)", h[0]);
		return -1;
	}
	if((h[12] | h[13]<<8) != CHIPS3){
		snprint(ota.result, sizeof ota.result, "kernel: image for another chip (%d)", h[12] | h[13]<<8);
		return -1;
	}
	nseg = h[1];
	hashed = h[23] == 1;
	if(nseg == 0 || nseg > 16){
		snprint(ota.result, sizeof ota.result, "kernel: %d segments", nseg);
		return -1;
	}
#ifdef KEYRING
	ds = sha256(h, IMGHDR, nil, nil);
	if(ds == nil)
		error(Enomem);
#endif
	off = IMGHDR;
	sum = 0xEF;
	appdesc = 0;
	for(i = 0; i < nseg; i++){
		if(off + SEGHDR > plen || flashrgnread(base, plen, off, sh, SEGHDR) < 0)
			goto Short;
		segl = le32(sh+4);
		off += SEGHDR;
#ifdef KEYRING
		sha256(sh, SEGHDR, nil, ds);
#endif
		if(segl > plen || off + segl > plen)
			goto Short;
		for(k = 0; k < segl; k += n){
			n = segl - k;
			if(n > BUFSIZE)
				n = BUFSIZE;
			if(flashrgnread(base, plen, off + k, b, n) < 0)
				goto Rd;
			if(i == 0 && k == 0 && n >= 4)
				appdesc = le32(b);
			for(j = 0; j < n; j++)
				sum ^= b[j];
#ifdef KEYRING
			sha256(b, n, nil, ds);
#endif
		}
		off += segl;
	}
	if(appdesc != APPDESCMAGIC){
		snprint(ota.result, sizeof ota.result, "kernel: no esp_app_desc in the first segment");
		goto Fail;
	}
	/* pad so that the checksum byte ends a 16-byte block */
	n = 15 - (off % 16);
	if(off + n + 1 > plen || flashrgnread(base, plen, off, b, n + 1) < 0)
		goto Short;
	if(b[n] != sum){
		snprint(ota.result, sizeof ota.result, "kernel: checksum %02ux, expected %02ux", b[n], sum);
		goto Fail;
	}
#ifdef KEYRING
	sha256(b, n + 1, nil, ds);
#endif
	off += n + 1;
	if(hashed){
#ifdef KEYRING
		if(off + SHA256dlen > plen || flashrgnread(base, plen, off, want, SHA256dlen) < 0)
			goto Short;
		sha256(nil, 0, dg, ds);
		ds = nil;
		if(memcmp(dg, want, SHA256dlen) != 0){
			snprint(ota.result, sizeof ota.result, "kernel: SHA-256 mismatch");
			return -1;
		}
#endif
		off += 32;
	}
#ifdef KEYRING
	if(ds != nil)
		sha256(nil, 0, dg, ds);
#endif
	*lenp = off;
	return 0;

Short:
	snprint(ota.result, sizeof ota.result, "kernel: image incomplete or larger than the partition");
	goto Fail;
Rd:
	snprint(ota.result, sizeof ota.result, "kernel: flash read error");
Fail:
#ifdef KEYRING
	if(ds != nil)
		sha256(nil, 0, dg, ds);
#endif
	return -1;
}

static int
checkrootfs(int slot, ulong *lenp)
{
	ulong base, plen, w[9], s, k, n, j;
	uchar h[RFSHDR], *b;
	int i;

	base = ota.rootoff[slot];
	plen = ota.rootlen[slot];
	b = otabuf;
	if(flashrgnread(base, plen, 0, h, RFSHDR) < 0){
		snprint(ota.result, sizeof ota.result, "rootfs: flash read error");
		return -1;
	}
	for(i = 0; i < 9; i++)
		w[i] = le32(h + 4*i);
	if(w[0] != RFSMAGIC){
		snprint(ota.result, sizeof ota.result, "rootfs: no RFS1 image");
		return -1;
	}
	if(w[1] != RFSVERSION){
		snprint(ota.result, sizeof ota.result, "rootfs: format version %lud", w[1]);
		return -1;
	}
	/* dataoff, imgsize, datasize as rootsel.c checks them */
	if(w[6] != RFSHDR || w[8] == 0 || w[6] + w[8] != w[7] || w[7] > plen){
		snprint(ota.result, sizeof ota.result, "rootfs: bad image geometry");
		return -1;
	}
	s = 0;
	for(k = 0; k < w[8]; k += n){
		n = w[8] - k;
		if(n > BUFSIZE)
			n = BUFSIZE;
		if(flashrgnread(base, plen, RFSHDR + k, b, n) < 0){
			snprint(ota.result, sizeof ota.result, "rootfs: flash read error");
			return -1;
		}
		for(j = 0; j < n; j++)
			s = s*31 + b[j];
	}
	if(s != w[5]){
		snprint(ota.result, sizeof ota.result, "rootfs: data checksum %8.8lux, expected %8.8lux", s, w[5]);
		return -1;
	}
	*lenp = w[7];
	return 0;
}

static int
checkslot(int slot)
{
	ulong kl, rl;

	if(checkkernel(slot, &kl) < 0 || checkrootfs(slot, &rl) < 0)
		return -1;
	snprint(ota.result, sizeof ota.result, "slot %d ok: kernel %lud bytes, rootfs %lud bytes",
		slot, kl, rl);
	return 0;
}

static void
okerror(void)
{
	if(!ota.ok)
		error(ota.why[0] ? ota.why : "ota unavailable");
}

/*
 * Undo a commit that has not booted: the running slot becomes the active
 * entry again.  Its own entry is still in the other sector, so dropping the
 * one of the commit is enough, and is safe at any point.
 */
static void
unstage(void)
{
	if(ota.active >= 0 && selslot(&ota.sel[ota.active]) != ota.run){
		if(selkill(ota.active) < 0 || selread() < 0)
			error("ota: cannot write otadata");
		if((ota.active < 0 || selslot(&ota.sel[ota.active]) != ota.run) &&
		   selselect(ota.run, StValid, 0) < 0)
			error("ota: cannot write otadata");
	}
	ota.staged = 0;
}

static void
otactl(char *cmd)
{
	char *f[4];
	int nf;
	ulong t;

	nf = getfields(cmd, f, nelem(f), 1, " \t\r\n");
	if(nf < 1)
		error(Ebadctl);
	if(strcmp(f[0], "reboot") == 0){
		print("ota: reboot\n");
		delay(100);
		reboot();
	}
	okerror();
	qlock(&ota);
	if(waserror()){
		qunlock(&ota);
		nexterror();
	}
	if(selread() < 0)
		error("ota: otadata unreadable");
	if(strcmp(f[0], "confirm") == 0){
		if(ota.trial){
			if(ota.active < 0 || selslot(&ota.sel[ota.active]) != ota.run ||
			   selstate(ota.active, StValid) < 0)
				error("ota: cannot write otadata");
			ota.trial = 0;
			rwdtoff();
			print("ota: slot %d confirmed\n", ota.run);
		}
	}else if(strcmp(f[0], "commit") == 0){
		if(ota.trial)
			error("ota: the current boot is on trial; confirm it first (the other slot is the way back)");
		t = TRIALDEF;
		if(nf > 1)
			t = strtoul(f[1], nil, 10);
		if(t > TRIALMAX)
			error("ota: the deadline is at most 3600 s");
		if(ota.w[0].open || ota.w[1].open)
			error("ota: a write is still open");
		if(checkslot(!ota.run) < 0)
			error(ota.result);
		if(selselect(!ota.run, StNew, t) < 0)
			error("ota: cannot write otadata");
		ota.staged = 1;
		print("ota: %s; the next boot goes to slot %d on trial\n", ota.result, !ota.run);
	}else if(strcmp(f[0], "cancel") == 0){
		unstage();
	}else if(strcmp(f[0], "rollback") == 0){
		if(ota.trial){
			if(!otherbootable())
				error("ota: the other slot has no valid otadata entry");
			if(selstate(ota.active, StInvalid) < 0)
				error("ota: cannot write otadata");
		}else{
			if(checkslot(!ota.run) < 0)
				error(ota.result);
			if(selselect(!ota.run, StValid, 0) < 0)
				error("ota: cannot write otadata");
		}
		print("ota: going back to slot %d\n", !ota.run);
		delay(100);
		reboot();
	}else if(strcmp(f[0], "check") == 0){
		checkslot(!ota.run);
		print("ota: %s\n", ota.result);
	}else
		error("ota: use commit [s], confirm, rollback, cancel, check or reboot");
	poperror();
	qunlock(&ota);
}

static long
otastatus(char *buf, long len)
{
	char *p, *e;
	int i;
	Otasel *s;

	p = buf;
	e = buf + len;
	p = seprint(p, e, "kernel: %s\n", kernversion());
	if(!ota.ok){
		p = seprint(p, e, "ota: off: %s\n", ota.why);
		return p - buf;
	}
	for(i = 0; i < 2; i++)
		p = seprint(p, e, "slot %d: ota_%d 0x%lux %ludK, rootfs%d 0x%lux %ludK%s\n",
			i, i, ota.appoff[i], ota.applen[i]/1024,
			i, ota.rootoff[i], ota.rootlen[i]/1024,
			i == ota.run ? " (running)" : "");
	for(i = 0; i < 2; i++){
		s = &ota.sel[i];
		if(s->seq == 0xffffffff){
			p = seprint(p, e, "otadata %d: empty\n", i);
			continue;
		}
		p = seprint(p, e, "otadata %d: seq %lud -> slot %d, %s%s%s\n", i, s->seq,
			selslot(s), selstatename(s->state),
			s->crc != selcrc(s->seq) ? ", bad crc" : "",
			i == ota.active ? " (active)" : "");
	}
	if(ota.trial){
		if(ota.deadline)
			p = seprint(p, e, "boot: on trial; %lud s to confirm\n",
				ota.deadline > uptime() ? ota.deadline - uptime() : 0);
		else
			p = seprint(p, e, "boot: on trial, no deadline\n");
	}else
		p = seprint(p, e, "boot: confirmed\n");
	if(ota.active >= 0 && selslot(&ota.sel[ota.active]) != ota.run)
		p = seprint(p, e, "next boot: slot %d (%s)\n", selslot(&ota.sel[ota.active]),
			selstatename(ota.sel[ota.active].state));
	if(ota.w[0].written || ota.w[1].written)
		p = seprint(p, e, "written to slot %d: kernel %lud, rootfs %lud bytes\n",
			!ota.run, ota.w[0].written, ota.w[1].written);
	if(ota.result[0])
		p = seprint(p, e, "last check: %s\n", ota.result);
	return p - buf;
}

static Chan*
otaattach(char *spec)
{
	return devattach('O', spec);
}

static Walkqid*
otawalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, otatab, nelem(otatab), devgen);
}

static int
otastat(Chan *c, uchar *db, int n)
{
	int q;

	q = (ulong)c->qid.path;
	if(q == Qkernel || q == Qrootfs)
		otatab[q].length = ota.w[q - Qkernel].written;
	return devstat(c, db, n, otatab, nelem(otatab), devgen);
}

static Chan*
otaopen(Chan *c, int omode)
{
	int q;
	Wsess *w;

	q = (ulong)c->qid.path;
	if((q == Qkernel || q == Qrootfs) && (omode & 3) != OREAD){
		okerror();
		qlock(&ota);
		if(waserror()){
			qunlock(&ota);
			nexterror();
		}
		w = &ota.w[q - Qkernel];
		if(w->open)
			error(Einuse);
		if(ota.trial)
			error("ota: the current boot is on trial; confirm it first (the other slot is the way back)");
		if(selread() < 0)
			error("ota: otadata unreadable");
		/* the other slot is about to change: it must not be the next boot */
		unstage();
		w->open = 1;
		w->written = 0;
		w->erased = 0;
		ota.result[0] = 0;
		poperror();
		qunlock(&ota);
	}
	return devopen(c, omode, otatab, nelem(otatab), devgen);
}

static void
otaclose(Chan *c)
{
	int q;

	q = (ulong)c->qid.path;
	if((q == Qkernel || q == Qrootfs) && (c->flag & COPEN) && (c->mode & 3) != OREAD){
		qlock(&ota);
		ota.w[q - Qkernel].open = 0;
		qunlock(&ota);
	}
}

static long
otaread(Chan *c, void *va, long n, vlong off)
{
	char *buf;
	long r;
	ulong base, len;
	int q;

	q = (ulong)c->qid.path;
	switch(q){
	case Qdir:
		return devdirread(c, va, n, otatab, nelem(otatab), devgen);
	case Qota:
		buf = smalloc(1024);
		if(waserror()){
			free(buf);
			nexterror();
		}
		qlock(&ota);
		if(ota.ok)
			selread();
		r = otastatus(buf, 1024);
		qunlock(&ota);
		r = readstr(off, va, n, buf);
		poperror();
		free(buf);
		return r;
	case Qkernel:
	case Qrootfs:
		okerror();
		if(q == Qkernel){
			base = ota.appoff[!ota.run];
			len = ota.applen[!ota.run];
		}else{
			base = ota.rootoff[!ota.run];
			len = ota.rootlen[!ota.run];
		}
		if(off >= len)
			return 0;
		if(n > len - off)
			n = len - off;
		if(flashrgnread(base, len, off, va, n) < 0)
			error(Eio);
		return n;
	}
	error(Egreg);
	return 0;
}

static long
otawrite(Chan *c, void *va, long n, vlong off)
{
	char buf[64];
	int q;
	Wsess *w;
	ulong base, len, end;

	q = (ulong)c->qid.path;
	switch(q){
	case Qctl:
		if(n >= sizeof buf)
			n = sizeof buf - 1;
		memmove(buf, va, n);
		buf[n] = 0;
		otactl(buf);
		return n;
	case Qkernel:
	case Qrootfs:
		okerror();
		w = &ota.w[q - Qkernel];
		if(q == Qkernel){
			base = ota.appoff[!ota.run];
			len = ota.applen[!ota.run];
		}else{
			base = ota.rootoff[!ota.run];
			len = ota.rootlen[!ota.run];
		}
		qlock(&ota);
		if(waserror()){
			qunlock(&ota);
			nexterror();
		}
		if(!w->open || ota.trial)
			error(Ebadusefd);
		if(off != w->written)
			error("ota: write the image in order, from start to end");
		if(n > len - w->written)
			error("ota: the image does not fit in the partition");
		end = w->written + n;
		while(w->erased < end){
			if(flashrgnerase(base, len, w->erased, SECTOR) < 0)
				error("ota: erase failed");
			w->erased += SECTOR;
		}
		if(flashrgnprog(base, len, w->written, va, n) < 0)
			error("ota: write failed");
		w->written = end;
		poperror();
		qunlock(&ota);
		return n;
	}
	error(Ebadusefd);
	return 0;
}

Dev otadevtab = {
	'O',
	"ota",

	devreset,
	devinit,
	devshutdown,
	otaattach,
	otawalk,
	otastat,
	otaopen,
	devcreate,
	otaclose,
	otaread,
	devbread,
	otawrite,
	devbwrite,
	devremove,
	devwstat,
};
