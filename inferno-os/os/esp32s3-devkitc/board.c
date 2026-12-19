/*
 * ESP32-S3-DevKitC-1: nothing to bring up beyond the SoC.
 * See ../reterminal-sticky/board.c for what the hooks are for.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "board.h"

void
boardearly(void)
{
}

void
boardinit(void)
{
	print("board: %s (no display, no sensors)\n", BOARDNAME);
}
