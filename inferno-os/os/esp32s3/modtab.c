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

extern void keyringmodinit(void);
extern void cryptmodinit(void);
extern void mathmodinit(void);
extern void qmatmodinit(void);

void
modinit(void)
{
	sysmodinit();
	drawmodinit();
	tkmodinit();
#ifdef MATH
	mathmodinit();		/* Math: fdlibm, dtoa, %g/%e/%f in print (docs/float.md) */
#endif
	qmatmodinit();		/* Qmat: int8 matrix products (wm/chess) */
#ifdef KEYRING
	keyringmodinit();	/* Keyring (and IPints): authentication, certificates */
	cryptmodinit();		/* Crypt: hashes, ciphers, RSA/DSA/ElGamal for factotum */
#endif
}
