/*
 * Registry of native modules (the original build generates this file from
 * the module list; here only the ones we link).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "interp.h"

void
modinit(void)
{
	sysmodinit();
	drawmodinit();
	tkmodinit();
}
