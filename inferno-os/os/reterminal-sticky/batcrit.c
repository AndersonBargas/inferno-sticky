/*
 * When is the battery too low to go on?  Only the decision, with no
 * hardware, so that scripts/test-bus.sh can run it on the host; the
 * readings come from bq27220.c and the power off is in power.c (batoff).
 *
 * One reading is not enough: the voltage dips under load (a refresh of the
 * panel, the radio), and the gauge can be wrong about the percent.  So it
 * takes BatCritN readings in a row, bqbeat() takes them BatCritMs apart
 * instead of a minute, and each must have the battery discharging and
 *
 *	the voltage under the limit, whatever the percent says; or
 *	the gauge at 1% or less, and a voltage that agrees with it.
 *
 * The cell's own protection cuts at about 3.0 V, without notice.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

int
batcritical(int *n, int limit, int discharging, int mv, int pct)
{
	if(limit <= 0 || !discharging || mv > limit && (pct > 1 || mv > limit+BatCritEmpty)){
		*n = 0;
		return 0;
	}
	if(*n < BatCritN)
		(*n)++;
	return *n >= BatCritN;
}
