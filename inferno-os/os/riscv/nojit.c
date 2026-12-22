/*
 * No Dis compiler for RV32 yet: every module is interpreted.  These are
 * the entry points libinterp and devprog expect from a comp-*.c; compile()
 * refusing a module leaves it to xec().
 */
#include "lib9.h"
#include "isa.h"
#include "interp.h"

void	(*comvec)(void);
ulong	jitstats[4];		/* compiled, refused, failed, bytes */

int
compile(Module *m, int size, Modlink *ml)
{
	USED(m, size, ml);
	return 0;
}

void
typecom(Type *t)
{
	USED(t);
}

void
freecode(void *p)
{
	USED(p);
}

int
jitpcfind(Module *m, ulong v, ulong *start)
{
	USED(m, v, start);
	return -1;
}

void
jitwhere(char *e)
{
	USED(e);
}
