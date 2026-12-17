/*
 * USED() is a builtin of the Plan 9 compiler (silences an unused
 * variable).  With GCC it becomes a variadic macro with no effect.
 */
#ifndef USED
#define USED(...)	((void)0)
#endif
#ifndef SET
#define SET(...)		((void)0)
#endif

/* devroot's roottab/rootdata are pointers allocated by rootsel.c at boot
 * (xalloc, PSRAM first): as arrays in .bss they grew with every file in
 * the root FS and ran into the boot stack at the top of DRAM. */
#define ROOTTABPTR 1

typedef struct Conf	Conf;
typedef struct FPU	FPU;
typedef struct FPenv	FPenv;
typedef struct Label	Label;
typedef struct Lock	Lock;
typedef struct Mach	Mach;
typedef struct Ureg	Ureg;
typedef struct ISAConf	ISAConf;
typedef struct Vmode	Vmode;

typedef ulong Instr;

#define ISAOPTLEN 16
#define NISAOPT 8

struct Conf
{
	ulong	nmach;			/* processors */
	ulong	nproc;			/* processes */
	ulong	npage0;			/* total physical pages of memory */
	ulong	npage1;			/* total physical pages of memory */
	ulong	topofmem;		/* highest physical address + 1 */
	ulong	npage;			/* total physical pages of memory */
	ulong	base0;			/* base of bank 0 */
	ulong	base1;			/* base of bank 1 */
	ulong	ialloc;			/* max interrupt time allocation in bytes */
	ulong	flashbase;
	ulong	cpuspeed;
	ulong	pagetable;

	int	useminicache;
	int	cansetbacklight;
	int	cansetcontrast;
	int	remaplo;		/* use alt ivec */
	int	textwrite;		/* writeable text segment, for debug */
};

struct ISAConf {
	char	type[KNAMELEN];
	ulong	port;
	ulong	irq;
	ulong	sairq;
	ulong	dma;
	ulong	mem;
	ulong	size;
	ulong	freq;

	int	nopt;
	char	opt[NISAOPT][ISAOPTLEN];
};

/*
 * FPenv.status
 */
enum
{
	FPINIT,
	FPACTIVE,
	FPINACTIVE,
};

struct	FPenv
{
	ulong	status;
	ulong	control;
	ushort	fpistate;	/* emulated fp */
	ulong	regs[8][3];	/* emulated fp */
};

/*
 * This structure must agree with fpsave and fprestore asm routines
 */
struct	FPU
{
	FPenv	env;
	uchar	regs[80];	/* floating point registers */
};

/*
 * Saved context for setlabel/gotolabel.  The exact layout is known to l.s.
 */
struct Label
{
	ulong	sp;
	ulong	pc;
	ulong	a[16];			/* a0..a15 */
	ulong	sar;
	ulong	ps;
};

struct Lock
{
	ulong	key;
	ulong	sr;
	ulong	pc;
	int	pri;
};

#include "../port/portdat.h"

/*
 *  machine dependent definitions not used by ../port/dat.h
 */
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

#define	MACHP(n)	(n == 0 ? (Mach*)(MACHADDR) : (Mach*)0)

extern Mach Mach0;
extern Mach *m;
extern Proc *up;

struct Vmode {
	int	wid;
	int	hgt;
	uchar	d;
	uchar	hz;
	ushort	flags;
};

enum {
	VMODE_MONO = 0x0001,
	VMODE_COLOR = 0x0002,
	VMODE_TFT = 0x0004,
	VMODE_STATIC = 0x0010,
	VMODE_PSEUDO = 0x0020,
	VMODE_LINEAR = 0x0100,
	VMODE_PAGED = 0x0200,
	VMODE_PLANAR = 0x1000,
	VMODE_PACKED = 0x2000,
	VMODE_LILEND = 0x4000,
	VMODE_BIGEND = 0x8000,
};
