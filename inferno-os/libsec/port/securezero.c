#include "os.h"
#include <libsec.h>

/*
 * Clear memory that held a key or a secret in a way the compiler
 * cannot drop as a dead store: through a volatile pointer.
 * From InferNode (libsec/securezero.c), its portable branch.
 */
void
secureZero(void *p, ulong n)
{
	volatile uchar *vp;

	vp = p;
	while(n-- > 0)
		*vp++ = 0;
}
