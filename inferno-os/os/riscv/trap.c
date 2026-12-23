/*
 * RV32 traps: clock tick, machine interrupts and faults.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"
#include "trap.h"
#include "raise.h"

/* C and l.S must agree on the frame */
typedef char uregframecheck[
	(offsetof(Ureg, ra) == U_RA &&
	 offsetof(Ureg, sp) == U_SP &&
	 offsetof(Ureg, t6) == U_T6 &&
	 offsetof(Ureg, pc) == U_PC &&
	 offsetof(Ureg, status) == U_STATUS &&
	 offsetof(Ureg, cause) == U_CAUSE &&
	 offsetof(Ureg, tval) == U_TVAL &&
	 sizeof(Ureg) == U_FRAME) ? 1 : -1];

#define	INTR	(1UL<<31)	/* mcause: interrupt, not exception */
#define	MPIE	(1UL<<7)	/* mstatus: interrupts were enabled */
#define	NILSPAN	0x10000UL	/* largest offset taken for a nil reference */

ulong	intrspurious;

static char *excname[] = {
[0]	"instruction address misaligned",
[1]	"instruction access fault",
[2]	"illegal instruction",
[3]	"breakpoint",
[4]	"load address misaligned",
[5]	"load access fault",
[6]	"store address misaligned",
[7]	"store access fault",
[11]	"environment call",
};

/*
 * A Limbo reference to nil: H is -1, so the interpreter's access lands
 * just around address 0, where no machine has memory (mem.h).
 */
static int
isnilref(Ureg *ur, ulong code)
{
	if(code < 4 || code > 7)		/* not a load or store */
		return 0;
	if(ur->tval + NILSPAN >= 2*NILSPAN)	/* wraps: H+off or 0+off */
		return 0;
	/* only the VM itself, and never with interrupts masked (a lock) */
	return up != nil && up->type == Interp && up->iprog == nil &&
		(ur->status & MPIE) != 0;
}

/* resumed here by trap(), in the process: raise it in the Dis program */
static void
nilref(void)
{
	disfault(nil, exNilref);
}

static void
fault(Ureg *ur)
{
	ulong code;
	char *s;

	code = ur->cause & 0xfff;
	s = nil;
	if(code < nelem(excname))
		s = excname[code];
	setpanic();
	iprint("\n*** RISC-V exception %lud (%s) pc=%8.8ux tval=%8.8ux status=%8.8ux\n",
		code, s != nil ? s : "unknown", ur->pc, ur->tval, ur->status);
	iprint("ra %8.8ux sp %8.8ux gp %8.8ux tp %8.8ux\n", ur->ra, ur->sp, ur->gp, ur->tp);
	iprint("a0 %8.8ux a1 %8.8ux a2 %8.8ux a3 %8.8ux\n", ur->a0, ur->a1, ur->a2, ur->a3);
	iprint("a4 %8.8ux a5 %8.8ux a6 %8.8ux a7 %8.8ux\n", ur->a4, ur->a5, ur->a6, ur->a7);
	iprint("s0 %8.8ux s1 %8.8ux s2 %8.8ux s3 %8.8ux\n", ur->s0, ur->s1, ur->s2, ur->s3);
	iprint("t0 %8.8ux t1 %8.8ux t2 %8.8ux t3 %8.8ux\n", ur->t0, ur->t1, ur->t2, ur->t3);
	if(up != nil)
		iprint("proc %lud %s stack %8.8lux-%8.8lux\n", up->pid, up->text,
			(ulong)up->kstack, (ulong)up->kstack+KSTACK);
	panic("kernel fault");
}

void
trap(Ureg *ur)
{
	if((ur->cause & INTR) == 0){
		if(isnilref(ur, ur->cause & 0xfff)){
			ur->pc = (ulong)nilref;
			return;
		}
		fault(ur);
		return;
	}
	switch(machintr(ur->cause)){
	case MIclock:
		clocktick(ur);
		/*
		 * Preempt for a higher priority only.  The frame is on this
		 * process's own stack, so sched() may leave it there.
		 */
		if(up != nil && up->state == Running && !up->preempted && anyhigher()){
			trapdrop();
			up->preempted = 1;	/* a tick that nests does not switch */
			sched();
			splhi();
			up->preempted = 0;
		}
		break;
	case MInone:
		intrspurious++;
		break;
	}
}
