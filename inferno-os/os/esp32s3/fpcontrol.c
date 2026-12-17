/*
 * Math->FPcontrol and Math->FPstatus for the soft-float kernel.
 *
 * Dis `real' arithmetic is libgcc's soft-float (softfp/): always
 * round-to-nearest-even, no exception traps and no sticky status flags.
 * There is no control register to set, so the control word reads as
 * RND_NR with every trap disabled, and the status word as zero; a
 * program that asks for another mode gets back the mode it really has.
 * Overflow, division by zero and invalid operations give Inf and NaN, as
 * IEEE 754 says for untrapped exceptions.
 */
#include "lib9.h"
#include "mathi.h"

void
FPinit(void)
{
}

ulong
getFPstatus(void)
{
	return 0;
}

ulong
FPstatus(ulong fsr, ulong mask)
{
	USED(fsr);
	return getFPstatus() & mask;
}

ulong
getFPcontrol(void)
{
	return RND_NR;
}

ulong
FPcontrol(ulong fcr, ulong mask)
{
	USED(fcr);
	return getFPcontrol() & mask;
}
