/*
 * The root FS image as the shared rootsel.c wants it: machrootfs() says
 * where the machine has it mapped.  No writable flash yet, so /data (#P)
 * has no log behind it.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

ulong	flashrootoff, flashrootlen;
int	flashwrok;
ulong	flashwrbase, flashwrlen;
static uchar	*rootimg;

int
flashinit(void)
{
	rootimg = machrootfs(&flashrootlen);
	if(rootimg == nil){
		print("rootfs: %s has no image mapped\n", machname);
		return -1;
	}
	flashrootoff = (ulong)rootimg;
	return 0;
}

void*
flashat(ulong off)
{
	if(rootimg == nil || off >= flashrootlen)
		return nil;
	return rootimg + off;
}

int
flashread(ulong off, void *a, ulong n)
{
	if(rootimg == nil || off > flashrootlen || n > flashrootlen - off)
		return -1;
	memmove(a, rootimg+off, n);
	return 0;
}

int
flashrgnread(ulong base, ulong len, ulong off, void *a, ulong n)
{
	USED(base, len, off, a, n);
	return -1;
}

int
flashrgnprog(ulong base, ulong len, ulong off, void *a, ulong n)
{
	USED(base, len, off, a, n);
	return -1;
}

int
flashrgnerase(ulong base, ulong len, ulong off, ulong n)
{
	USED(base, len, off, n);
	return -1;
}
