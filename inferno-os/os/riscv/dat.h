/*
 * RV32 kernel data (os/riscv).  The machine's directory gives mem.h.
 */
#ifndef USED
#define USED(...)	((void)0)
#endif
#ifndef SET
#define SET(...)	((void)0)
#endif

/* devroot's tables are allocated at boot (rootsel.c) */
#define ROOTTABPTR 1

typedef struct Conf	Conf;
typedef struct FPU	FPU;
typedef struct FPenv	FPenv;
typedef struct Label	Label;
typedef struct Lock	Lock;
typedef struct Mach	Mach;
typedef struct Ureg	Ureg;

typedef ulong Instr;

struct Conf
{
	ulong	nmach;			/* processors */
	ulong	nproc;			/* processes */
	ulong	npage0;			/* pages in bank 0 */
	ulong	npage1;			/* pages in bank 1 */
	ulong	topofmem;		/* highest physical address + 1 */
	ulong	npage;			/* total physical pages of memory */
	ulong	base0;			/* base of bank 0 */
	ulong	base1;			/* base of bank 1 */
	ulong	ialloc;			/* max interrupt time allocation in bytes */
};

/* FPenv.status */
enum
{
	FPINIT,
	FPACTIVE,
	FPINACTIVE,
};

/* the FPU stays off: Dis reals are doubles, done by libgcc's soft-float */
struct	FPenv
{
	ulong	status;
	ulong	control;
};

struct	FPU
{
	FPenv	env;
};

/* setlabel/gotolabel; the layout is known to l.S */
struct Label
{
	ulong	sp;
	ulong	pc;
	ulong	s[12];
};

struct Lock
{
	ulong	key;
	ulong	sr;
	ulong	pc;
	int	pri;
};

#include "../port/portdat.h"

struct Mach
{
	ulong	ticks;			/* of the clock since boot time */
	Proc	*proc;			/* current process on this processor */
	Label	sched;			/* scheduler wakeup */
	Lock	alarmlock;		/* access to alarm list */
	void	*alarm;			/* alarms bound to this clock */
	int	machno;
	int	nrdy;

	int	stack[1];
};

#define	MACHP(n)	((n) == 0 ? &Mach0 : (Mach*)0)

extern Mach Mach0;
extern Mach *m;
extern Proc *up;
