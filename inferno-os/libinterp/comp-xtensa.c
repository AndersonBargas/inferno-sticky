/*
 * Dis JIT for Xtensa LX7 (ESP32-S3), call0 ABI.
 *
 * A port of comp-arm.c: same structure (two passes per module, punts
 * to the C operators for everything that is not inlined, macros at the
 * end of the module for frame/ret/mcall/case/pointer counting), with
 * Xtensa instruction selection.
 *
 * Code memory.  Generated code lives in PSRAM and runs at the
 * instruction-bus alias of the same pages (os/esp32s3/jitmem.c): it is
 * written at its data-bus address and executed 0x06000000 higher.  A
 * block is laid out as
 *
 *	[literal words][back word][code ...]
 *
 * because L32R only reaches backwards (at most 256 KB).  The back word
 * holds the distance to the start of the allocation, so freecode() can
 * free a block given only the address of its code.  A module whose code
 * would not fit the reach of L32R or of J (128 KB) is left to the
 * interpreter, as is any module the compiler fails on.
 *
 * Registers (call0: a0 return address, a1 C stack, a12-a15 preserved
 * across C calls):
 *	a0	link for CALL0/CALLX0
 *	a2-a5	RA0-RA3 scratch (a2 is also the first C argument)
 *	a6	RTA	intermediate address for double indirection
 *	a7	RCON	constants
 *	a8-a10	more scratch
 *	a11	RADR	address of a memory operand whose offset does
 *			not fit the instruction (only mem() uses it)
 *	a12	RREG	&R
 *	a13	RFP	R.FP
 *	a14	RMP	R.MP
 *
 * comvec, generated once, is the C-callable entry from xec(): it saves
 * a0 and a12-a14 on the C stack, stores the address of its own exit
 * sequence in R.xpc and jumps to R.PC.  Compiled code returns to the
 * interpreter by jumping to R.xpc.
 */
#include "lib9.h"
#include "isa.h"
#include "interp.h"
#include "raise.h"

#define	RESCHED	1	/* check for interpreter reschedule */

/* os/esp32s3/jitmem.c */
extern	int	isjitmem(void*);
extern	void*	jitexec(void*, ulong);
extern	void*	jitdata(void*);
extern	ulong	jitibus(void*);

enum
{
	A0	= 0,
	ASP	= 1,
	RLINK	= 0,
	RA0	= 2,
	RA1	= 3,
	RA2	= 4,
	RA3	= 5,
	RTA	= 6,
	RCON	= 7,
	RT0	= 8,
	RT1	= 9,
	RT2	= 10,
	RADR	= 11,
	RREG	= 12,
	RFP	= 13,
	RMP	= 14,

	/* branch conditions (the r field of the RRI8 branches) */
	EQ	= 0x1,
	NE	= 0x9,
	LT	= 0x2,
	GE	= 0xA,
	LTU	= 0x3,
	GEU	= 0xB,
	/* pseudo conditions, rewritten by swapping operands */
	GT	= 0x102,
	LE	= 0x10A,
	GTU	= 0x103,
	LEU	= 0x10B,

	/* BRI12 compares with zero (the m field) */
	EQZ	= 0,
	NEZ	= 1,
	LTZ	= 2,
	GEZ	= 3,

	Lea	= 100,		/* memory operation kinds */
	Ldw,
	Ldb,
	Stw,
	Stb,

	Blo	= 0,		/* little endian */
	Bhi	= 4,
	Lg2Rune	= 2,

	SRCOP	= (1<<0),
	DSTOP	= (1<<1),
	WRTPC	= (1<<2),
	TCHECK	= (1<<3),
	NEWPC	= (1<<4),
	DBRAN	= (1<<5),
	THREOP	= (1<<6),

	MacFRP	= 0,
	MacRET,
	MacCASE,
	MacCOLR,
	MacMCAL,
	MacFRAM,
	MacMFRA,
	MacRELQ,
	MacBNDS,
	MacNIL,
	MacMOVP,
	MacPUNT,
	MacMFRM,
	MacIND0,
	MacIND2,
	MacIND3,
	NMACRO,

	MAXCODE	= 120*1024,	/* J reaches +-128 KB */
	MAXLIT	= 250*1024,	/* L32R reaches 256 KB back */
};

/* RRR and RRI8 formats (3 bytes); gen2() emits the 2-byte density forms */
static void gen2(ulong);
static void movi(int, long);
static void addi(int, int, long);
static void lsi(int, int, int, long);
#define	RRR(op0,op1,op2,r,s,t)	gen((op0)|((t)<<4)|((s)<<8)|((r)<<12)|((op1)<<16)|((op2)<<20))
#define	RRI8(op0,r,s,t,i)	gen((op0)|((t)<<4)|((s)<<8)|((r)<<12)|(((i)&0xFF)<<16))

/*
 * The instructions that have a 2-byte form in the code density option
 * (the S3's LX7 has it) take it whenever the operands fit: ~17% less code.
 * The choice depends only on the operands, so both passes agree.  Never
 * used for an instruction that is patched later (branches, J, L32R).
 */
#define	ADD(r,s,t)	gen2(0xA|((t)<<4)|((s)<<8)|((r)<<12))	/* ADD.N */
#define	SUB(r,s,t)	RRR(0,0,0xC,r,s,t)
#define	AND(r,s,t)	RRR(0,0,1,r,s,t)
#define	OR(r,s,t)	RRR(0,0,2,r,s,t)
#define	XOR(r,s,t)	RRR(0,0,3,r,s,t)
#define	ADDX2(r,s,t)	RRR(0,0,9,r,s,t)	/* r = (s<<1)+t */
#define	ADDX4(r,s,t)	RRR(0,0,0xA,r,s,t)
#define	ADDX8(r,s,t)	RRR(0,0,0xB,r,s,t)
#define	NEG(r,t)	RRR(0,0,6,r,0,t)
#define	ABS(r,t)	RRR(0,0,6,r,1,t)
#define	MULL(r,s,t)	RRR(0,2,8,r,s,t)
#define	MOV(r,s)	gen2(0xD|((r)<<4)|((s)<<8))	/* MOV.N */
#define	SSL(s)		RRR(0,0,4,1,s,0)
#define	SSR(s)		RRR(0,0,4,0,s,0)
#define	SLL(r,s)	RRR(0,1,0xA,r,s,0)
#define	SRA(r,t)	RRR(0,1,0xB,r,0,t)
#define	SRL(r,t)	RRR(0,1,9,r,0,t)
#define	SLLI(r,s,sa)	RRR(0,1,(32-(sa))>>4,r,s,(32-(sa))&15)
#define	SRAI(r,t,sa)	RRR(0,1,2|((sa)>>4),r,(sa)&15,t)
#define	SRLI(r,t,sa)	RRR(0,1,4,r,sa,t)		/* sa < 16 */
#define	MOVI(t,i)	movi(t,i)			/* -2048..2047 */
#define	ADDI(t,s,i)	addi(t,s,i)			/* -128..127 */
#define	ADDMI(t,s,i)	RRI8(2,0xD,s,t,(i)>>8)		/* multiple of 256 */
#define	L32I(t,s,o)	lsi(2,t,s,o)			/* 0..1020 */
#define	S32I(t,s,o)	lsi(6,t,s,o)
#define	L8UI(t,s,o)	RRI8(2,0,s,t,o)		/* 0..255 */
#define	S8I(t,s,o)	RRI8(2,4,s,t,o)
#define	CALLX0(s)	RRR(0,0,0,0,s,0xC)
#define	JX(s)		RRR(0,0,0,0,s,0xA)
#define	RET		gen2(0xF00D)	/* RET.N */
#define	NOP		gen(0x0020F0)
/* BGEI as, 1 (b4const index 1 is the value 1) */
#define	BGEI1(s,i)	gen(6|(2<<4)|(3<<6)|((s)<<8)|(1<<12)|(((i)&0xFF)<<16))

#define	RELPC(pc)	(ibase+(pc))
#define	T(r)		*((void**)(R.r))

static	uchar*	code;		/* data-bus address of the code (pass 1) */
static	ulong	pc;		/* offset of the next instruction */
static	ulong	ibase;		/* instruction-bus address of the code */
static	ulong*	litbase;	/* first literal word (pass 1) */
static	int	nlit;		/* literals used so far */
static	int	litmax;		/* literals counted in pass 0 */
static	int	pass;
static	Module*	mod;
static	ulong*	patch;
static	uchar*	tinit;
static	Type**	tdone;		/* types given code by this compilation */
static	int	ntdone;
static	ulong*	tb;		/* block of the type being compiled */
static	ulong	macro[NMACRO];
static	uchar	macused[NMACRO];	/* pass 0: which macros the module calls */
static	int	inmacro;
static	ulong	comvecbase;

	void	(*comvec)(void);

static	void	macfrp(void);
static	void	macret(void);
static	void	maccase(void);
static	void	maccolr(void);
static	void	macmcal(void);
static	void	macfram(void);
static	void	macmfra(void);
static	void	macrelq(void);
static	void	macbnds(void);
static	void	macnil(void);
static	void	macmovp(void);
static	void	macpunt(void);
static	void	macmfrm(void);
static	void	macind0(void);
static	void	macind2(void);
static	void	macind3(void);

struct
{
	int	idx;
	void	(*gen)(void);
	char*	name;
} mactab[] =
{
	MacFRP,		macfrp,		"FRP",	/* decrement and free pointer */
	MacRET,		macret,		"RET",	/* return instruction */
	MacCASE,	maccase,	"CASE",	/* case instruction */
	MacCOLR,	maccolr,	"COLR",	/* increment and color pointer */
	MacMCAL,	macmcal,	"MCAL",	/* mcall bottom half */
	MacFRAM,	macfram,	"FRAM",	/* frame instruction */
	MacMFRA,	macmfra,	"MFRA",	/* punt mframe because t->initialize==0 */
	MacRELQ,	macrelq,	"RELQ",	/* reschedule */
	MacBNDS,	macbnds,	"BNDS",	/* array bounds error */
	MacNIL,		macnil,		"NIL",	/* nil reference error */
	MacMOVP,	macmovp,	"MOVP",	/* store a pointer: colour new, free old */
	MacPUNT,	macpunt,	"PUNT",	/* call the C op in RT0 */
	MacMFRM,	macmfrm,	"MFRM",	/* mframe */
	MacIND0,	macind0,	"IND0",	/* indb */
	MacIND2,	macind2,	"IND2",	/* indw */
	MacIND3,	macind3,	"IND3",	/* indl, indf */
};

int	jitstats[4];	/* modules compiled, refused, failed; bytes of code */

/*
 * FAULTTEST: `echo fail N > /dev/jit' makes the Nth allocation of the
 * next compilation fail (the ones after it are not touched), so each
 * place where the compiler can run out of memory is reached in turn.
 * /dev/jit then also reads the counters jitfault.dis checks.
 */
#ifdef FAULTTEST
int	jitfailat;		/* armed for the next xcompile */
static	int	jitfailn;	/* the allocation to fail in this one */
static	int	jitallocn;
static	int	jitfired;	/* failures injected so far */
static	int	ncode;		/* live blocks of codealloc */

static int
jitfault(void)
{
	if(jitfailn == 0 || ++jitallocn != jitfailn)
		return 0;
	jitfired++;
	return 1;
}

static void*
jmalloc(ulong n)
{
	if(jitfault())
		return nil;
	return malloc(n);
}

int
jitfaultstat(char *buf, int n)
{
	return snprint(buf, n, " %d %d %d %d %d", jitstats[0], jitstats[1],
		jitstats[2], jitfired, ncode);
}
#else
#define	jitfault()	0
#define	jmalloc(n)	malloc(n)
#endif

static void
urk(char *s)
{
	if(pass)
		print("jit: %s: %s\n", mod != nil ? mod->name : "?", s);
	error(exCompile);
}

static void
gen(ulong w)
{
#ifdef JITPROF
	if(pass){
		extern ulong jpnarrow;
		int op0 = w&15, r = (w>>12)&15, s = (w>>8)&15, t = (w>>4)&15;
		int i8 = (w>>16)&0xFF, op1 = (w>>16)&15, op2 = (w>>20)&15;

		if(w == 0x80)
			jpnarrow++;
		else if(op0 == 2 && (r == 2 || r == 6) && i8 <= 15)
			jpnarrow++;
		else if(op0 == 2 && r == 0xA){
			int v = (int)((((w>>8)&0xF)<<8)|i8);
			if(v & 0x800)
				v -= 0x1000;
			if(v >= -32 && v <= 95)
				jpnarrow++;
		}else if(op0 == 2 && r == 0xC){
			int v = (signed char)i8;
			if(v == -1 || (v >= 1 && v <= 15))
				jpnarrow++;
		}else if(op0 == 0 && op1 == 0 && (op2 == 8 || (op2 == 2 && s == t)))
			jpnarrow++;
	}
#endif
	if(pass){
		code[pc] = w;
		code[pc+1] = w>>8;
		code[pc+2] = w>>16;
	}
	pc += 3;
}

static void
gen2(ulong w)
{
	if(pass){
		code[pc] = w;
		code[pc+1] = w>>8;
	}
	pc += 2;
}

static void
movi(int t, long i)
{
	if(i >= -32 && i <= 95)		/* MOVI.N */
		gen2(0xC|(((i>>4)&7)<<4)|(t<<8)|((i&15)<<12));
	else
		RRI8(2, 0xA, (i>>8)&0xF, t, i);
}

static void
addi(int t, int s, long i)
{
	if(i == -1 || (i >= 1 && i <= 15))	/* ADDI.N */
		gen2(0xB|((i == -1 ? 0 : i)<<4)|(s<<8)|(t<<12));
	else
		RRI8(2, 0xC, s, t, i);
}

static void
lsi(int op, int t, int s, long o)
{
	if(o >= 0 && o <= 60 && (o&3) == 0)	/* L32I.N (8), S32I.N (9) */
		gen2((op == 2 ? 8 : 9)|(t<<4)|(s<<8)|((o>>2)<<12));
	else
		RRI8(2, op, s, t, o>>2);
}

static void
align4(void)
{
	while(pc & 3){
		if(pass)
			code[pc] = 0;	/* never executed */
		pc++;
	}
}

/*
 * A literal word: returns its index.  The value is only stored in pass
 * 1; pass 0 only counts, which is why every literal is used through a
 * fixed-size instruction whatever its value.
 */
static int
newlit(ulong v)
{
	int n;

	n = nlit++;
	if(pass){
		if(n >= litmax)
			urk("literal phase error");
		litbase[n] = v;
	}
	return n;
}

/* the instruction-bus address of literal n, relative to the code */
static long
litoff(int n)
{
	return -4 - 4*litmax + 4*n;
}

/* L32R r, literal n */
static void
l32r(int r, int n)
{
	long off;

	off = 0;
	if(pass){
		off = litoff(n) - (long)((pc+3)&~3);
		if(off >= 0 || off < -262144 || (off&3))
			urk("L32R out of range");
	}
	gen(1|(r<<4)|(((off>>2)&0xFFFF)<<8));
}

/*
 * Constants known in both passes (C functions, kernel data, numbers) get
 * one literal each per block: the same lookups happen in the same order
 * in both passes, so the indices agree.  A full table just stops sharing.
 */
enum { NLITTAB = 1024 };
typedef struct Littab Littab;
struct Littab {
	ulong	v;
	int	n;	/* literal index + 1; 0 = free */
};
/*
 * On the heap, allocated by the first compile: 8 KB of .bss pushed the
 * kernel's static data into the 16 KB boot stack (esp32s3/linker.ld),
 * and an image without the JIT never needs it.  No table: no sharing.
 */
static Littab	*littab;

static void
litreset(void)
{
	static int tried;

	nlit = 0;
	/* one try only: both passes must see the same table, or none */
	if(!tried){
		tried = 1;
		littab = malloc(NLITTAB * sizeof(Littab));
	}
	if(littab != nil)
		memset(littab, 0, NLITTAB * sizeof(Littab));
}

static int
sharedlit(ulong v)
{
	int h, k;

	if(littab == nil)
		return newlit(v);
	h = (v ^ (v>>11) ^ (v>>21)) & (NLITTAB-1);
	for(k = 0; k < 16; k++, h = (h+1) & (NLITTAB-1)){
		if(littab[h].n == 0){
			littab[h].v = v;
			littab[h].n = newlit(v) + 1;
			return littab[h].n - 1;
		}
		if(littab[h].v == v)
			return littab[h].n - 1;
	}
	return newlit(v);
}

/* load a constant: MOVI when it fits, a literal otherwise */
static void
con(ulong o, int r)
{
	long v;

	v = o;
	if(v >= -2048 && v <= 2047){
		MOVI(r, v);
		return;
	}
	l32r(r, sharedlit(o));
}

/* a constant whose value may only be known in pass 1 (code addresses) */
static void
conlit(ulong o, int r)
{
	l32r(r, newlit(o));
}

/*
 * The data-bus address of a word holding imm, stored in R.roff
 * (used where the C operators expect R.s/R.d/R.m to point at an
 * immediate operand).
 */
static void
literal(ulong imm, int roff)
{
	int n;

	n = newlit(imm);
	conlit((ulong)(litbase+n), RTA);
	S32I(RTA, RREG, roff);
}

static void
mem(int inst, long disp, int rm, int r)
{
	if(inst == Lea){
		if(disp == 0){
			if(rm != r)
				MOV(r, rm);
			return;
		}
		if(disp >= -128 && disp <= 127){
			ADDI(r, rm, disp);
			return;
		}
		if((disp & 0xFF) == 0 && disp >= -32768 && disp <= 32512){
			ADDMI(r, rm, disp);
			return;
		}
		con(disp, RADR);
		ADD(r, rm, RADR);
		return;
	}
	switch(inst){
	case Ldw:
	case Stw:
		if((disp & 3) == 0 && disp >= 0 && disp <= 1020)
			break;
		goto far;
	case Ldb:
	case Stb:
		if(disp >= 0 && disp <= 255)
			break;
	far:
		if(disp >= -128 && disp <= 127)
			ADDI(RADR, rm, disp);
		else{
			con(disp, RADR);
			ADD(RADR, rm, RADR);
		}
		rm = RADR;
		disp = 0;
		break;
	default:
		urk("mem");
	}
	switch(inst){
	case Ldw:
		L32I(r, rm, disp);
		break;
	case Stw:
		S32I(r, rm, disp);
		break;
	case Ldb:
		L8UI(r, rm, disp);
		break;
	case Stb:
		S8I(r, rm, disp);
		break;
	}
}

/*
 * Branches.  Conditional branches to Dis targets use the long form
 * (inverted short branch over a J) so every branch has the same size
 * in both passes; intra-instruction forward branches are short and
 * patched with patch8/patch12.
 */
static int
invcond(int c)
{
	switch(c){
	case EQ:	return NE;
	case NE:	return EQ;
	case LT:	return GE;
	case GE:	return LT;
	case LTU:	return GEU;
	case GEU:	return LTU;
	}
	urk("invcond");
	return 0;
}

/* normalise GT/LE into LT/GE by swapping the operands */
static int
normcond(int c, int *a, int *b)
{
	int t;

	if(c & 0x100){
		t = *a; *a = *b; *b = t;
		c &= 0xFF;
	}
	return c;
}

static void
jto(ulong target)
{
	long off;

	off = 0;
	if(pass){
		off = (long)target - (long)pc - 4;
		if(off < -131072 || off > 131071)
			urk("J out of range");
	}
	gen(6|((off&0x3FFFF)<<6));
}

/*
 * A jump to a Dis instruction or a macro.  In a module whose code is
 * larger than the reach of J (far), through a literal: L32R + JX.
 */
static int far;

static void
jdis(ulong target)
{
	if(!far){
		jto(target);
		return;
	}
	conlit(RELPC(target), RT0);
	JX(RT0);
}

static void
bshort(int c, int a, int b, long off)
{
	RRI8(7, c, a, b, off);
}

/* if(a c b) goto target, any distance */
static void
bcc(int c, int a, int b, ulong target)
{
	c = normcond(c, &a, &b);
	bshort(invcond(c), a, b, far ? 5 : 2);	/* skip the jump */
	jdis(target);
}

/* short forward branch, patched later; returns its position */
static ulong
bfwd(int c, int a, int b)
{
	ulong l;

	c = normcond(c, &a, &b);
	l = pc;
	bshort(c, a, b, 0);
	return l;
}

/* short forward compare with zero (BEQZ/BNEZ/BLTZ/BGEZ, 12-bit) */
static ulong
bzfwd(int m, int a)
{
	ulong l;

	l = pc;
	gen(6|(1<<4)|(m<<6)|(a<<8));
	return l;
}

/* backward compare with zero */
static void
bzback(int m, int a, ulong target)
{
	long off;

	off = (long)target - (long)pc - 4;
	if(off < -2048)
		urk("bzback");
	gen(6|(1<<4)|(m<<6)|(a<<8)|((off&0xFFF)<<12));
}

static ulong
jfwd(void)
{
	ulong l;

	l = pc;
	gen(6);
	return l;
}

static void
patch8(ulong l)
{
	long off;

	if(!pass)
		return;
	off = (long)pc - (long)l - 4;
	if(off < -128 || off > 127)
		urk("patch8");
	code[l+2] = off;
}

static void
patch12(ulong l)
{
	long off;

	if(!pass)
		return;
	off = (long)pc - (long)l - 4;
	if(off < -2048 || off > 2047)
		urk("patch12");
	code[l+1] = (code[l+1] & 0x0F) | ((off & 0xF) << 4);
	code[l+2] = off >> 4;
}

static void
patchj(ulong l)
{
	long off;
	ulong w;

	if(!pass)
		return;
	off = (long)pc - (long)l - 4;
	w = 6|((off&0x3FFFF)<<6);
	code[l] = w;
	code[l+1] = w>>8;
	code[l+2] = w>>16;
}

/* CALL0 to a macro of this module (macros are 4-byte aligned) */
static void
callmac(int m)
{
	long off;

	off = 0;
	macused[m] = 1;
	if(pass){
		off = (long)macro[m] - (long)((pc & ~3) + 4);
		if(off & 3)
			urk("callmac align");
		off >>= 2;
	}
	gen(5|((off&0x3FFFF)<<6));
}

static void
jmac(int m)
{
	macused[m] = 1;
	jdis(macro[m]);
}

/* call a C function */
static void
ccall(void *fn)
{
	con((ulong)fn, RT0);
	CALLX0(RT0);
}

/* return to xec() */
static void
toxec(void)
{
	L32I(RT0, RREG, O(REG, xpc));
	JX(RT0);
}

/* if r == H skip the next n bytes is awkward: give the label instead */
static ulong
bh(int r, int ifh)
{
	ADDI(RT1, r, 1);
	return bzfwd(ifh ? EQZ : NEZ, RT1);
}

static void
notnil(int r)
{
	ulong l;

	l = bh(r, 0);
	callmac(MacNIL);
	patch12(l);
}

/* operand addressing, as in comp-arm.c */
static void
opx(int mode, Adr *a, int mi, int r, int li)
{
	int ir, rta;

	switch(mode){
	default:
		urk("opx");
	case AFP:
		mem(mi, a->ind, RFP, r);
		return;
	case AMP:
		mem(mi, a->ind, RMP, r);
		return;
	case AIMM:
		if(mi == Lea){
			con(a->imm, r);
			mem(Stw, li, RREG, r);
			mem(Lea, li, RREG, r);
			return;
		}
		if(mi == Ldb){
			con(a->imm & 0xFF, r);
			return;
		}
		if(mi != Ldw)
			urk("opx imm store");
		con(a->imm, r);
		return;
	case AIND|AFP:
		ir = RFP;
		break;
	case AIND|AMP:
		ir = RMP;
		break;
	}
	rta = RTA;
	if(mi == Lea)
		rta = r;
	mem(Ldw, a->i.f, ir, rta);
	mem(mi, a->i.s, rta, r);
}

static void
opwld(Inst *i, int op, int reg)
{
	opx(USRC(i->add), &i->s, op, reg, O(REG, st));
}

static void
opwst(Inst *i, int op, int reg)
{
	opx(UDST(i->add), &i->d, op, reg, O(REG, dt));
}

static void
mid(Inst *i, int mi, int r)
{
	int ir;

	switch(i->add&ARM){
	default:
		opwst(i, mi, r);
		return;
	case AXIMM:
		if(mi == Lea || mi == Stw || mi == Stb)
			urk("mid/imm");
		if(mi == Ldb)
			con((short)i->reg & 0xFF, r);
		else
			con((short)i->reg, r);
		return;
	case AXINF:
		ir = RFP;
		break;
	case AXINM:
		ir = RMP;
		break;
	}
	mem(mi, i->reg, ir, r);
}

static int
inprog(Inst *i)
{
	return mod != nil && i >= mod->prog && i < mod->prog+mod->nprog;
}

static ulong
nextpc(Inst *i)
{
	return RELPC(patch[i-mod->prog+1]);
}

static ulong
dispc(Inst *i)
{
	return patch[i->d.ins-mod->prog];
}

/*
 * Call the C operator fn with R set up as the interpreter would.
 * R.PC always holds the next instruction for an instruction of the
 * module, so an error raised by the operator finds the right handler.
 */
static void
punt(Inst *i, int m, void (*fn)(void))
{
	if((m & SRCOP) && USRC(i->add) != AXXX){
		if(UXSRC(i->add) == SRC(AIMM))
			literal(i->s.imm, O(REG, s));
		else{
			opwld(i, Lea, RA0);
			S32I(RA0, RREG, O(REG, s));
		}
	}
	if((m & DSTOP) && UDST(i->add) != AXXX){
		opwst(i, Lea, RA0);
		S32I(RA0, RREG, O(REG, d));
	}
	if(((m & WRTPC) || inprog(i)) && inmacro){
		conlit(nextpc(i), RA0);
		S32I(RA0, RREG, O(REG, PC));
	}
	if(m & DBRAN)
		literal(RELPC(dispc(i)), O(REG, d));

	switch(i->add&ARM){
	case AXNON:
		if(m & THREOP){
			L32I(RA0, RREG, O(REG, d));
			S32I(RA0, RREG, O(REG, m));
		}
		break;
	case AXIMM:
		literal((short)i->reg, O(REG, m));
		break;
	case AXINF:
		mem(Lea, i->reg, RFP, RA2);
		S32I(RA2, RREG, O(REG, m));
		break;
	case AXINM:
		mem(Lea, i->reg, RMP, RA2);
		S32I(RA2, RREG, O(REG, m));
		break;
	}
	if(!inmacro){
		/*
		 * The common tail in one macro: PUNT stores its return
		 * address (the code right after this call, nextpc) in R.PC,
		 * calls fn, goes to xec if R.t, and returns to R.PC, which
		 * is nextpc unless fn branched.  ~30 bytes less per op.
		 */
		con((ulong)fn, RT0);
		callmac(MacPUNT);
		return;
	}
	S32I(RFP, RREG, O(REG, FP));
	if(m & TCHECK){
		MOVI(RA0, 0);
		S32I(RA0, RREG, O(REG, t));
	}

	ccall(fn);

	if(m & TCHECK){
		ulong l;

		L32I(RA0, RREG, O(REG, t));
		l = bzfwd(EQZ, RA0);
		toxec();		/* if(R.t) return to xec */
		patch12(l);
	}
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	if(m & NEWPC){
		L32I(RT0, RREG, O(REG, PC));
		JX(RT0);
	}
}

static void
schedcheck(Inst *i)
{
	ulong l;

	if(RESCHED && i->d.ins <= i){
		L32I(RA0, RREG, O(REG, IC));
		ADDI(RA0, RA0, -1);
		S32I(RA0, RREG, O(REG, IC));
		l = pc;
		BGEI1(RA0, 0);		/* IC >= 1: keep going */
		callmac(MacRELQ);
		patch8(l);
	}
}

static void
cbra(Inst *i, int c)
{
	if(RESCHED)
		schedcheck(i);
	opwld(i, Ldw, RA0);
	mid(i, Ldw, RA1);
	bcc(c, RA0, RA1, dispc(i));
}

static void
cbrab(Inst *i, int c)
{
	if(RESCHED)
		schedcheck(i);
	opwld(i, Ldb, RA0);
	mid(i, Ldb, RA1);
	switch(c){
	case LT: c = LTU; break;
	case GE: c = GEU; break;
	case GT: c = GTU; break;
	case LE: c = LEU; break;
	}
	bcc(c, RA0, RA1, dispc(i));
}

static void
comcase(Inst *i, int w)
{
	if(w != 0){
		opwld(i, Ldw, RA1);		/* v */
		opwst(i, Lea, RA3);		/* table */
		jmac(MacCASE);
	}
}

static void
comgoto(Inst *i)
{
	opwld(i, Ldw, RA1);
	opwst(i, Lea, RA0);
	ADDX4(RA0, RA1, RA0);
	L32I(RT0, RA0, 0);
	JX(RT0);
}

/*
 * Rewrite the Dis pcs of the case and goto tables (in the module data)
 * as code addresses, once the code is final.  The limbo compiler can
 * share a table between instructions: a negative count marks a table
 * already done, and the counts are restored at the end.
 */
static void
reloctables(Module *m, int size, ulong base)
{
	int i, n;
	WORD *t, *e;
	Inst *ip;

	for(i = 0; i < size; i++){
		ip = &m->prog[i];
		switch(ip->op){
		case ICASE:
		case ICASEC:
			t = (WORD*)(m->origmp+ip->d.ind+4);
			n = t[-1];
			if(n < 0)
				break;
			t[-1] = -n-1;
			for(e = t + n*3; t < e; t += 3)
				t[2] = base+patch[t[2]];
			t[0] = base+patch[t[0]];
			break;
		case ICASEL:
			t = (WORD*)(m->origmp+ip->d.ind+8);
			n = t[-2];
			if(n < 0)
				break;
			t[-2] = -n-1;
			for(e = t + n*6; t < e; t += 6)
				t[4] = base+patch[t[4]];
			t[0] = base+patch[t[0]];
			break;
		case IGOTO:
			t = (WORD*)(m->origmp+ip->d.ind);
			n = t[-1];
			if(n < 0)
				break;
			t[-1] = -n-1;
			for(e = t + n; t < e; t++)
				t[0] = base+patch[t[0]];
			break;
		}
	}
	for(i = 0; i < size; i++){
		ip = &m->prog[i];
		switch(ip->op){
		case ICASE:
		case ICASEC:
		case IGOTO:
			t = (WORD*)(m->origmp+ip->d.ind+(ip->op == IGOTO ? 0 : 4));
			if(t[-1] < 0)
				t[-1] = -t[-1]-1;
			break;
		case ICASEL:
			t = (WORD*)(m->origmp+ip->d.ind+8);
			if(t[-2] < 0)
				t[-2] = -t[-2]-1;
			break;
		}
	}
}

/*
 * mframe and mcall with a constant link index (the only ones that get
 * here): the work is in MFRM and MCAL, the call site only loads the
 * operands (~12 bytes instead of ~35).
 */
static void
commframe(Inst *i)
{
	opwld(i, Ldw, RA0);		/* modlink */
	con(OA(Modlink, links)+i->reg*sizeof(Modl)+O(Modl, frame), RA1);
	callmac(MacMFRM);
	opwst(i, Stw, RA2);
}

static void
commcall(Inst *i)
{
	opwld(i, Ldw, RA2);		/* the new frame */
	opwst(i, Ldw, RA3);		/* modlink */
	con(OA(Modlink, links)+i->reg*sizeof(Modl)+O(Modl, u.pc), RA1);
	callmac(MacMCAL);		/* a0 = nextpc = the frame's lr */
}

static void
movmem(Inst *i)
{
	ulong l, loop;

	/* source address in RA1 */
	if((i->add&ARM) != AXIMM){
		mid(i, Ldw, RA3);
		MOVI(RT0, 0);
		l = bfwd(GE, RT0, RA3);		/* 0 >= n: nothing to move */
		opwst(i, Lea, RA2);
		loop = pc;
		L8UI(RA0, RA1, 0);
		S8I(RA0, RA2, 0);
		ADDI(RA1, RA1, 1);
		ADDI(RA2, RA2, 1);
		ADDI(RA3, RA3, -1);
		bzback(NEZ, RA3, loop);
		patch8(l);
		return;
	}
	switch(i->reg){
	case 0:
		break;
	case 4:
		L32I(RA2, RA1, 0);
		opwst(i, Stw, RA2);
		break;
	case 8:
		L32I(RA2, RA1, 0);
		opwst(i, Lea, RA3);
		L32I(RA1, RA1, 4);
		S32I(RA2, RA3, 0);
		S32I(RA1, RA3, 4);
		break;
	default:
		opwst(i, Lea, RA2);
		if((i->reg&3) == 0){
			con(i->reg>>2, RA3);
			loop = pc;
			L32I(RA0, RA1, 0);
			S32I(RA0, RA2, 0);
			ADDI(RA1, RA1, 4);
			ADDI(RA2, RA2, 4);
		}else{
			con(i->reg, RA3);
			loop = pc;
			L8UI(RA0, RA1, 0);
			S8I(RA0, RA2, 0);
			ADDI(RA1, RA1, 1);
			ADDI(RA2, RA2, 1);
		}
		ADDI(RA3, RA3, -1);
		bzback(NEZ, RA3, loop);
		break;
	}
}

/* store RA1 (a pointer) into the destination, counting references */
static void
commovp(Inst *i)
{
	/* new pointer in RA1; MOVP colours it, stores it and frees the old */
	opwst(i, Lea, RA2);
	callmac(MacMOVP);
}

static void
arithw(Inst *i, int op)
{
	mid(i, Ldw, RA1);
	opwld(i, Ldw, RA0);
	switch(op){
	case IADDW:	ADD(RA0, RA1, RA0); break;
	case ISUBW:	SUB(RA0, RA1, RA0); break;
	case IANDW:	AND(RA0, RA1, RA0); break;
	case IORW:	OR(RA0, RA1, RA0); break;
	case IXORW:	XOR(RA0, RA1, RA0); break;
	case IMULW:	MULL(RA0, RA1, RA0); break;
	}
	opwst(i, Stw, RA0);
}

static void
arithb(Inst *i, int op)
{
	mid(i, Ldb, RA1);
	opwld(i, Ldb, RA0);
	switch(op){
	case IADDB:	ADD(RA0, RA1, RA0); break;
	case ISUBB:	SUB(RA0, RA1, RA0); break;
	case IANDB:	AND(RA0, RA1, RA0); break;
	case IORB:	OR(RA0, RA1, RA0); break;
	case IXORB:	XOR(RA0, RA1, RA0); break;
	case IMULB:	MULL(RA0, RA1, RA0); break;
	}
	opwst(i, Stb, RA0);
}

static void
shiftw(Inst *i, int left, int byte)
{
	int sa;

	mid(i, byte ? Ldb : Ldw, RA1);
	if(UXSRC(i->add) == SRC(AIMM) && (ulong)i->s.imm < 32){
		sa = i->s.imm;
		if(sa == 0)
			MOV(RA0, RA1);
		else if(left)
			SLLI(RA0, RA1, sa);
		else
			SRAI(RA0, RA1, sa);
	}else{
		opwld(i, Ldw, RA0);
		if(left){
			SSL(RA0);
			SLL(RA0, RA1);
		}else{
			SSR(RA0);
			SRA(RA0, RA1);
		}
	}
	opwst(i, byte ? Stb : Stw, RA0);
}

/* a[i] for word/byte/big/real arrays: address into the middle operand */
static void
indexop(Inst *i, int lg2)
{
	ulong l;

	opwld(i, Ldw, RA0);		/* a */
	opwst(i, Ldw, RA1);		/* index */
	switch(lg2){			/* nil and bounds checks, RA0 = &a[i] */
	case 0:	callmac(MacIND0); break;
	case 2:	callmac(MacIND2); break;
	case 3:	callmac(MacIND3); break;
	}
	USED(l);
	mid(i, Stw, RA0);
}

static void
comp(Inst *i)
{
	char buf[64];
	ulong l, l2;

	switch(i->op){
	default:
		/* anything else: the C operator, then continue at R.PC */
		punt(i, SRCOP|DSTOP|THREOP|WRTPC|TCHECK|NEWPC, optab[i->op]);
		break;
	case INOP:
		break;
	case IRUNT:
	case IECLR:
		snprint(buf, sizeof buf, "no '%D'", i);
		urk(buf);
		break;
	case IMCALL:
		if((i->add&ARM) == AXIMM)
			commcall(i);
		else
			punt(i, SRCOP|DSTOP|THREOP|WRTPC|NEWPC, optab[i->op]);
		break;
	case ISEND:
	case IRECV:
	case IALT:
		punt(i, SRCOP|DSTOP|TCHECK|WRTPC, optab[i->op]);
		break;
	case ISPAWN:
		punt(i, SRCOP|DBRAN, optab[i->op]);
		break;
	case IBNEC:
	case IBEQC:
	case IBLTC:
	case IBLEC:
	case IBGTC:
	case IBGEC:
		punt(i, SRCOP|DBRAN|NEWPC|WRTPC, optab[i->op]);
		break;
	case ICASEC:
		comcase(i, 0);
		punt(i, SRCOP|DSTOP|NEWPC, optab[i->op]);
		break;
	case ICASEL:
		punt(i, SRCOP|DSTOP|NEWPC, optab[i->op]);
		break;
	case IADDC:
	case IMULL:
	case IDIVL:
	case IMODL:
	case IMNEWZ:
	case ILSRW:
	case ILSRL:
	case IMODW:
	case IMODB:
	case IDIVW:
	case IDIVB:
	case IADDL:
	case ISUBL:
	case IORL:
	case IANDL:
	case IXORL:
	case ISHLL:
	case ISHRL:
	case INEWCM:
	case INEWCMP:
	case IDIVF:
	case IMULF:
	case ISUBF:
	case IADDF:
	case IMULX:
	case IDIVX:
	case ICVTXX:
	case IMULX0:
	case IDIVX0:
	case ICVTXX0:
	case IMULX1:
	case IDIVX1:
	case ICVTXX1:
	case ICVTFX:
	case ICVTXF:
	case IEXPW:
	case IEXPL:
	case IEXPF:
		punt(i, SRCOP|DSTOP|THREOP, optab[i->op]);
		break;
	case ILOAD:
	case INEWA:
	case INEWAZ:
	case INEW:
	case INEWZ:
	case ISLICEA:
	case ISLICELA:
	case ICONSB:
	case ICONSW:
	case ICONSL:
	case ICONSF:
	case ICONSM:
	case ICONSMP:
	case ICONSP:
	case IMOVMP:
	case IHEADMP:
	case IHEADB:
	case IHEADW:
	case IHEADL:
	case IHEADF:
	case IINSC:
	case ICVTAC:
	case ICVTCW:
	case ICVTWC:
	case ICVTLC:
	case ICVTCL:
	case ICVTFC:
	case ICVTCF:
	case ICVTRF:
	case ICVTFR:
	case ICVTWS:
	case ICVTSW:
	case IMSPAWN:
	case ICVTCA:
	case ISLICEC:
	case INBALT:
	case ICVTFL:
	case ICVTLF:
	case INEGF:
	case ICVTWF:
	case ICVTFW:
	case IMOVF:
	case ITCMP:
		punt(i, SRCOP|DSTOP, optab[i->op]);
		break;
	case IBEQF:
	case IBNEF:
	case IBLTF:
	case IBLEF:
	case IBGTF:
	case IBGEF:
	case IBEQL:
	case IBNEL:
	case IBLEL:
	case IBGTL:
	case IBLTL:
	case IBGEL:
		if(RESCHED)
			schedcheck(i);
		punt(i, SRCOP|THREOP|DBRAN|NEWPC|WRTPC, optab[i->op]);
		break;
	case IMFRAME:
		if((i->add&ARM) == AXIMM)
			commframe(i);
		else
			punt(i, SRCOP|DSTOP|THREOP, optab[i->op]);
		break;
	case ICASE:
		comcase(i, 1);
		break;
	case IGOTO:
		comgoto(i);
		break;
	case IMOVL:
		opwld(i, Lea, RA1);
		L32I(RA2, RA1, 0);
		L32I(RA3, RA1, 4);
		opwst(i, Lea, RA1);
		S32I(RA2, RA1, 0);
		S32I(RA3, RA1, 4);
		break;
	case IHEADM:
		opwld(i, Ldw, RA1);
		notnil(RA1);
		mem(Lea, OA(List, data), RA1, RA1);
		movmem(i);
		break;
	case IMOVM:
		opwld(i, Lea, RA1);
		movmem(i);
		break;
	case IFRAME:
		if(UXSRC(i->add) != SRC(AIMM)){
			punt(i, SRCOP|DSTOP, optab[i->op]);
			break;
		}
		tinit[i->s.imm] = 1;
		con((ulong)mod->type[i->s.imm], RA3);
		callmac(MacFRAM);
		opwst(i, Stw, RA2);
		break;
	case INEWCB:
	case INEWCW:
	case INEWCF:
	case INEWCP:
	case INEWCL:
		punt(i, DSTOP|THREOP, optab[i->op]);
		break;
	case IEXIT:
		punt(i, 0, optab[i->op]);
		break;
	case ISELF:
		punt(i, DSTOP, optab[i->op]);
		break;
	case IRAISE:
		punt(i, SRCOP|WRTPC|NEWPC, optab[i->op]);
		break;
	case ICVTBW:
		opwld(i, Ldb, RA0);
		opwst(i, Stw, RA0);
		break;
	case ICVTWB:
		opwld(i, Ldw, RA0);
		opwst(i, Stb, RA0);
		break;
	case ILEA:
		opwld(i, Lea, RA0);
		opwst(i, Stw, RA0);
		break;
	case IMOVW:
		opwld(i, Ldw, RA0);
		opwst(i, Stw, RA0);
		break;
	case IMOVB:
		opwld(i, Ldb, RA0);
		opwst(i, Stb, RA0);
		break;
	case IMOVPC:
		conlit(RELPC(patch[i->s.imm]), RA0);
		opwst(i, Stw, RA0);
		break;
	case ICVTWL:
		opwld(i, Ldw, RA0);
		opwst(i, Lea, RA2);
		SRAI(RA1, RA0, 31);
		S32I(RA0, RA2, Blo);
		S32I(RA1, RA2, Bhi);
		break;
	case ICVTLW:
		opwld(i, Lea, RA0);
		L32I(RA0, RA0, Blo);
		opwst(i, Stw, RA0);
		break;
	case ITAIL:
		opwld(i, Ldw, RA0);
		notnil(RA0);
		mem(Ldw, O(List, tail), RA0, RA1);
		commovp(i);
		break;
	case IMOVP:
		opwld(i, Ldw, RA1);
		commovp(i);
		break;
	case IHEADP:
		opwld(i, Ldw, RA0);
		notnil(RA0);
		mem(Ldw, OA(List, data), RA0, RA1);
		commovp(i);
		break;
	case ILENA:
		opwld(i, Ldw, RA1);
		MOVI(RA0, 0);
		l = bh(RA1, 1);
		L32I(RA0, RA1, O(Array, len));
		patch12(l);
		opwst(i, Stw, RA0);
		break;
	case ILENC:
		opwld(i, Ldw, RA1);
		MOVI(RA0, 0);
		l = bh(RA1, 1);
		L32I(RA0, RA1, O(String, len));
		ABS(RA0, RA0);
		patch12(l);
		opwst(i, Stw, RA0);
		break;
	case ILENL:
		MOVI(RA0, 0);
		opwld(i, Ldw, RA1);
		l2 = pc;
		l = bh(RA1, 1);
		mem(Ldw, O(List, tail), RA1, RA1);
		ADDI(RA0, RA0, 1);
		jto(l2);
		patch12(l);
		opwst(i, Stw, RA0);
		break;
	case ICALL:
		opwld(i, Ldw, RA0);
		conlit(nextpc(i), RA1);
		mem(Stw, O(Frame, lr), RA0, RA1);
		mem(Stw, O(Frame, fp), RA0, RFP);
		MOV(RFP, RA0);
		jdis(dispc(i));
		break;
	case IJMP:
		if(RESCHED)
			schedcheck(i);
		jdis(dispc(i));
		break;
	case IBEQW:	cbra(i, EQ); break;
	case IBNEW:	cbra(i, NE); break;
	case IBLTW:	cbra(i, LT); break;
	case IBLEW:	cbra(i, LE); break;
	case IBGTW:	cbra(i, GT); break;
	case IBGEW:	cbra(i, GE); break;
	case IBEQB:	cbrab(i, EQ); break;
	case IBNEB:	cbrab(i, NE); break;
	case IBLTB:	cbrab(i, LT); break;
	case IBLEB:	cbrab(i, LE); break;
	case IBGTB:	cbrab(i, GT); break;
	case IBGEB:	cbrab(i, GE); break;
	case IRET:
		mem(Ldw, O(Frame, t), RFP, RA1);
		jmac(MacRET);
		break;
	case IADDW:
	case ISUBW:
	case IANDW:
	case IORW:
	case IXORW:
	case IMULW:
		arithw(i, i->op);
		break;
	case IADDB:
	case ISUBB:
	case IANDB:
	case IORB:
	case IXORB:
	case IMULB:
		arithb(i, i->op);
		break;
	case ISHLW:	shiftw(i, 1, 0); break;
	case ISHRW:	shiftw(i, 0, 0); break;
	case ISHLB:	shiftw(i, 1, 1); break;
	case ISHRB:	shiftw(i, 0, 1); break;
	case IINDC:
		opwld(i, Ldw, RA1);		/* string */
		notnil(RA1);
		mid(i, Ldw, RA2);		/* index */
		L32I(RA0, RA1, O(String, len));	/* < 0: runes */
		ABS(RA3, RA0);
		l = bfwd(LTU, RA2, RA3);
		callmac(MacBNDS);
		patch8(l);
		mem(Lea, O(String, data), RA1, RA1);
		l = bzfwd(LTZ, RA0);
		ADD(RA1, RA2, RA1);
		L8UI(RA3, RA1, 0);
		l2 = jfwd();
		patch12(l);
		ADDX4(RA1, RA2, RA1);
		L32I(RA3, RA1, 0);
		patchj(l2);
		opwst(i, Stw, RA3);
		break;
	case IINDW:
		indexop(i, 2);
		break;
	case IINDB:
		indexop(i, 0);
		break;
	case IINDL:
	case IINDF:
		indexop(i, 3);
		break;
	case IINDX:
		opwld(i, Ldw, RA0);		/* a */
		l = bh(RA0, 0);
		callmac(MacBNDS);
		patch12(l);
		opwst(i, Ldw, RA1);		/* index */
		L32I(RA2, RA0, O(Array, len));
		l = bfwd(LTU, RA1, RA2);
		callmac(MacBNDS);
		patch8(l);
		L32I(RA2, RA0, O(Array, t));
		L32I(RA0, RA0, O(Array, data));
		L32I(RA2, RA2, O(Type, size));
		MULL(RA1, RA2, RA1);
		ADD(RA0, RA1, RA0);
		mid(i, Stw, RA0);
		break;
	}
}

/*
 * comvec: the entry from xec(), generated once.
 *	[lit &R][lit exit][back][code]
 */
/*
 * Memory for generated code.  Code is written at a PSRAM data address
 * and run at its instruction-bus alias (os/esp32s3/jitmem.c), so it
 * can come from the ordinary pool; but it should not share a page with
 * data.  On the chip a shared cache line at the edge is harmless, but
 * QEMU treats every store to a page that holds translated code as
 * self-modifying code and takes its slow path: the engine of wm/chess,
 * whose prog's stack was malloc'd right after the module's code, ran
 * ~50 times slower there.  So module code gets whole pages of its own,
 * and the small blocks (comvec, the initialiser and destructor of each
 * Type) are carved in 64-byte units out of pages that hold only code.
 */
enum
{
	CODEPAGE	= 4096,
	CODEUNIT	= 64,
	NUNIT		= CODEPAGE/CODEUNIT,	/* 64: one uvlong of bits */
	CODEBIG		= CODEPAGE/2,
};

/*
 * Pages of executable memory come from arenas: one malloc of Arenapages
 * pages (more for a module that needs more), aligned once, with a run
 * length per page.  A page used to be its own malloc of two pages to
 * get one aligned (the small blocks), and a module's code its length
 * plus up to a page to align it: ~100 KB of alignment with the wm idle.
 * An arena goes back to the pool when its last page is freed.
 */
enum {
	Arenapages	= 8,
	Runmore		= 0xFFFF,	/* a page inside a run (not its first) */
};

typedef struct Codearena Codearena;
struct Codearena
{
	Codearena*	next;
	void*	mem;		/* the malloc'd block */
	uchar*	base;		/* CODEPAGE aligned, inside mem */
	int	npage;
	int	nused;
	ushort	run[1];		/* per page: 0 free, n first of n, Runmore */
};

static Codearena *codearenas;

static void*
pagealloc(int np)
{
	Codearena *a;
	uchar *mem;
	int i, j, n;

	for(a = codearenas; a != nil; a = a->next){
		if(a->npage - a->nused < np)
			continue;
		for(i = 0; i+np <= a->npage; i = j+1){
			for(j = i; j < i+np && a->run[j] == 0; j++)
				;
			if(j == i+np)
				goto found;
		}
	}
	n = np > Arenapages ? np : Arenapages;
	a = jmalloc(sizeof(*a) + n*sizeof(a->run[0]));
	mem = jmalloc(n*CODEPAGE + CODEPAGE-1);
	if(a == nil || mem == nil || !isjitmem(mem)){
		free(a);
		free(mem);
		return nil;
	}
	memset(a, 0, sizeof(*a) + n*sizeof(a->run[0]));
	a->mem = mem;
	a->base = (uchar*)(((ulong)mem + CODEPAGE-1) & ~(CODEPAGE-1));
	a->npage = n;
	a->next = codearenas;
	codearenas = a;
	i = 0;
found:
	a->run[i] = np;
	for(j = i+1; j < i+np; j++)
		a->run[j] = Runmore;
	a->nused += np;
	return a->base + i*CODEPAGE;
}

/* p: the first page of a run from pagealloc */
static void
pagefree(void *p)
{
	Codearena *a, **l;
	int i, j, np;

	for(l = &codearenas; (a = *l) != nil; l = &a->next){
		if((uchar*)p < a->base || (uchar*)p >= a->base + a->npage*CODEPAGE)
			continue;
		i = ((uchar*)p - a->base)/CODEPAGE;
		np = a->run[i];
		if(np == 0 || np == Runmore)
			return;
		for(j = i; j < i+np; j++)
			a->run[j] = 0;
		a->nused -= np;
		if(a->nused == 0){
			*l = a->next;
			free(a->mem);
			free(a);
		}
		return;
	}
}

typedef struct Codepage Codepage;
struct Codepage
{
	Codepage*	next;
	uchar*	page;		/* from pagealloc */
	uvlong	used;		/* a bit per unit */
	uchar	len[NUNIT];	/* units of the block starting at each unit */
};

static Codepage *codepages;

static void*
codealloc1(ulong n)
{
	Codepage *c;
	uvlong m;
	int k, i;

	if(n >= CODEBIG)
		return pagealloc((n + CODEPAGE-1)/CODEPAGE);
	k = (n + CODEUNIT-1)/CODEUNIT;
	m = ((uvlong)1<<k) - 1;
	for(c = codepages; c != nil; c = c->next)
		for(i = 0; i+k <= NUNIT; i++)
			if((c->used & (m<<i)) == 0)
				goto found;
	c = jmalloc(sizeof(*c));
	if(c == nil)
		return nil;
	memset(c, 0, sizeof(*c));
	c->page = pagealloc(1);
	if(c->page == nil){
		free(c);
		return nil;
	}
	c->next = codepages;
	codepages = c;
	i = 0;
found:
	c->used |= m<<i;
	c->len[i] = k;
	return c->page + i*CODEUNIT;
}

/* n bytes of executable memory, CODEUNIT aligned, or nil */
static void*
codealloc(ulong n)
{
	void *p;

	if(jitfault())
		return nil;
	p = codealloc1(n);
#ifdef FAULTTEST
	if(p != nil)
		ncode++;
#endif
	return p;
}

static void
codefree(void *p)
{
	Codepage *c, **l;
	int i;

	if(p == nil)
		return;
#ifdef FAULTTEST
	ncode--;
#endif
	for(l = &codepages; (c = *l) != nil; l = &c->next){
		if(c->page != (uchar*)((ulong)p & ~(CODEPAGE-1)))
			continue;
		i = ((uchar*)p - c->page)/CODEUNIT;
		c->used &= ~(((((uvlong)1<<c->len[i]) - 1))<<i);
		c->len[i] = 0;
		if(c->used == 0){
			*l = c->next;
			pagefree(c->page);
			free(c);
		}
		return;
	}
	pagefree(p);
}

static void
preamble(void)
{
	ulong *b, exit;
	int n;

	if(comvec != nil)
		return;
	n = 2;
	b = codealloc(4*n + 4 + 30*3 + 8);
	if(b == nil)
		error(exNomem);
	mod = nil;
	litbase = b;
	litmax = n;
	b[n] = 4*n + 4;
	code = (uchar*)(b+n+1);
	ibase = jitibus(code);
	pass = 1;
	pc = 0;
	litreset();

	ADDI(ASP, ASP, -32);
	S32I(A0, ASP, 0);
	S32I(RREG, ASP, 4);
	S32I(RFP, ASP, 8);
	S32I(RMP, ASP, 12);
	con((ulong)&R, RREG);
	exit = 0;
	conlit(0, RT0);			/* exit address, patched below */
	S32I(RT0, RREG, O(REG, xpc));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	L32I(RT0, RREG, O(REG, PC));
	JX(RT0);
	exit = pc;
	L32I(A0, ASP, 0);
	L32I(RREG, ASP, 4);
	L32I(RFP, ASP, 8);
	L32I(RMP, ASP, 12);
	ADDI(ASP, ASP, 32);
	RET;
	litbase[1] = RELPC(exit);
	comvecbase = (ulong)b;
	jitexec(b, 4*n + 4 + pc);
	comvec = (void(*)(void))ibase;
}

static void
rdestroy(void)
{
	destroy(R.s);
}

static void
rmcall(void)
{
	Frame *f;
	Prog *p;

	if((void*)R.dt == H)
		error(exModule);

	f = (Frame*)R.FP;
	if(f == H)
		error(exModule);

	f->mr = nil;
	((void(*)(Frame*))R.dt)(f);
	R.SP = (uchar*)f;
	R.FP = f->fp;
	if(f->t == nil)
		unextend(f);
	else
		freeptrs(f, f->t);
	p = currun();
	if(p->kill != nil)
		error(p->kill);
}

static void
rmfram(void)
{
	Type *t;
	Frame *f;
	uchar *nsp;

	if(R.d == H)
		error(exModule);
	t = (Type*)R.s;
	if(t == H)
		error(exModule);
	nsp = R.SP + t->size;
	if(nsp >= R.TS){
		R.s = t;
		extend();
		T(d) = R.s;
		return;
	}
	f = (Frame*)R.SP;
	R.SP = nsp;
	f->t = t;
	f->mr = nil;
	initmem(t, f);
	T(d) = f;
}

/*
 * The pc table of a compiled module (Module.pctab): the native offset of
 * each Dis pc, for the debugger, the profiler and jitwhere.  It was the
 * compiler's patch array as it stood, a word for every Dis instruction
 * (~100 KB with the wm idle).  It is only searched, and rarely, so it is
 * kept packed: the offsets rise, so each is the one before plus a small
 * number, a byte or two as a varint, with the whole offset (and where
 * its varints start) every Pcblk entries to search from: ~1.3 bytes an
 * instruction.
 *
 *	ulong	n, nblk;
 *	struct { ulong off, pos; } blk[nblk];	entry b*Pcblk, its varints
 *	uchar	d[];				the other entries' deltas
 */
enum {
	Pcblk	= 32,
};

static ulong*
jitpcpack(ulong *t, int n)
{
	ulong *h, d, nblk, nb;
	uchar *p;
	int i;

	nblk = (n + Pcblk-1)/Pcblk;
	nb = 0;
	for(i = 0; i < n; i++){
		if(i > 0 && t[i] < t[i-1])
			return nil;	/* not rising: no table (never seen) */
		if(i % Pcblk == 0)
			continue;
		for(d = t[i]-t[i-1]; d >= 0x80; d >>= 7)
			nb++;
		nb++;
	}
	h = jmalloc((2 + 2*nblk)*sizeof(ulong) + nb);
	if(h == nil)
		return nil;
	h[0] = n;
	h[1] = nblk;
	p = (uchar*)(h + 2 + 2*nblk);
	nb = 0;
	for(i = 0; i < n; i++){
		if(i % Pcblk == 0){
			h[2 + 2*(i/Pcblk)] = t[i];
			h[3 + 2*(i/Pcblk)] = nb;
			continue;
		}
		for(d = t[i]-t[i-1]; d >= 0x80; d >>= 7)
			p[nb++] = d | 0x80;
		p[nb++] = d;
	}
	return h;
}

/*
 * The last Dis pc of m whose code starts at or before native offset v
 * (*start: where it starts), or -1 if v is before the first.
 */
int
jitpcfind(Module *m, ulong v, ulong *start)
{
	ulong *h, *blk, off, d, n, nblk;
	uchar *p;
	int l, u, k, i, sh;

	h = m->pctab;
	if(h == nil)
		return -1;
	n = h[0];
	nblk = h[1];
	blk = h + 2;
	if(nblk == 0 || blk[0] > v)
		return -1;
	l = 0;
	u = nblk-1;
	while(l < u){
		k = (l+u+1)/2;
		if(blk[2*k] <= v)
			l = k;
		else
			u = k-1;
	}
	off = blk[2*l];
	p = (uchar*)(blk + 2*nblk) + blk[2*l+1];
	i = l*Pcblk;
	for(k = 1; k < Pcblk && i+1 < n; k++){
		d = 0;
		for(sh = 0; *p & 0x80; sh += 7)
			d |= (ulong)(*p++ & 0x7F) << sh;
		d |= (ulong)*p++ << sh;
		if(off + d > v)
			break;
		off += d;
		i++;
	}
	if(start != nil)
		*start = off;
	return i;
}

/* with /dev/jit at 2 or more, say where a compiled module raised e */
void
jitwhere(char *e)
{
	Module *m;
	ulong off, start;
	int i;

	if(cflag < 2 || R.M == H || R.M->m == nil)
		return;
	m = R.M->m;
	if(!m->compiled || m->pctab == nil){
		print("jit: %s in %s (interpreted)\n", e, m->name);
		return;
	}
	off = (ulong)R.PC - (ulong)m->prog - 1;
	i = jitpcfind(m, off, &start);
	if(i < 0){
		i = 0;
		start = off;
	}
	print("jit: %s in %s at dis pc %d (+%lud)\n", e, m->name, i, off - start);
}

static void
bounds(void)
{
	jitwhere(exBounds);
	error(exBounds);
}

static void
nullity(void)
{
	jitwhere(exNilref);
	error(exNilref);
}

/* the errors: R.PC is the return address, inside the faulting instruction */
static void
macbnds(void)
{
	S32I(RFP, RREG, O(REG, FP));
	S32I(A0, RREG, O(REG, PC));
	ccall(bounds);
}

static void
macnil(void)
{
	S32I(RFP, RREG, O(REG, FP));
	S32I(A0, RREG, O(REG, PC));
	ccall(nullity);
}

static void
macfrp(void)
{
	ulong l, l2;

	/* destroy the pointer in RA0 */
	l = bh(RA0, 0);
	RET;			/* H: nothing to do */
	patch12(l);
	mem(Ldw, O(Heap, ref)-sizeof(Heap), RA0, RA2);
	ADDI(RA2, RA2, -1);
	l2 = bzfwd(EQZ, RA2);
	mem(Stw, O(Heap, ref)-sizeof(Heap), RA0, RA2);
	RET;			/* --h->ref != 0 */
	patch12(l2);

	S32I(RFP, RREG, O(REG, FP));
	S32I(A0, RREG, O(REG, st));
	S32I(RA0, RREG, O(REG, s));
	ccall(rdestroy);
	L32I(A0, RREG, O(REG, st));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	RET;
}

static void
maccolr(void)
{
	ulong l;

	/* colour the pointer in RA1 */
	mem(Ldw, O(Heap, ref)-sizeof(Heap), RA1, RA0);
	ADDI(RA0, RA0, 1);
	mem(Stw, O(Heap, ref)-sizeof(Heap), RA1, RA0);	/* h->ref++ */
	con((ulong)&mutator, RA2);
	mem(Ldw, O(Heap, color)-sizeof(Heap), RA1, RA0);
	L32I(RA2, RA2, 0);
	l = bfwd(NE, RA0, RA2);
	RET;			/* h->color == mutator */
	patch8(l);
	con(propagator, RA2);
	mem(Stw, O(Heap, color)-sizeof(Heap), RA1, RA2);
	con((ulong)&nprop, RA2);
	S32I(RA2, RA2, 0);	/* nprop = !0 */
	RET;
}

/*
 * movp and friends (27% of all Dis instructions): the whole store in one
 * macro, so each one costs ~9 bytes instead of ~27.  New pointer in RA1,
 * destination address in RA2.  Same work as COLR + swap + FRP, with the
 * colour step on RT0/RT2 so that RA2 survives; FRP is a tail jump.
 */
static void
macmovp(void)
{
	ulong l, l2;

	l = bh(RA1, 1);			/* H: nothing to colour */
	mem(Ldw, O(Heap, ref)-sizeof(Heap), RA1, RT0);
	ADDI(RT0, RT0, 1);
	mem(Stw, O(Heap, ref)-sizeof(Heap), RA1, RT0);	/* h->ref++ */
	con((ulong)&mutator, RT2);
	mem(Ldw, O(Heap, color)-sizeof(Heap), RA1, RT0);
	L32I(RT2, RT2, 0);
	l2 = bfwd(EQ, RT0, RT2);	/* h->color == mutator */
	con(propagator, RT2);
	mem(Stw, O(Heap, color)-sizeof(Heap), RA1, RT2);
	con((ulong)&nprop, RT2);
	S32I(RT2, RT2, 0);		/* nprop = !0 */
	patch8(l2);
	patch12(l);
	L32I(RA0, RA2, 0);
	S32I(RA1, RA2, 0);
	jmac(MacFRP);			/* destroy the old one in RA0 */
}

/* the tail of punt(): C op in RT0, its operands already in R */
static void
macpunt(void)
{
	ulong l;

	S32I(A0, RREG, O(REG, PC));	/* nextpc */
	S32I(RFP, RREG, O(REG, FP));
	MOVI(RA0, 0);
	S32I(RA0, RREG, O(REG, t));
	CALLX0(RT0);
	L32I(RA0, RREG, O(REG, t));
	l = bzfwd(EQZ, RA0);
	toxec();			/* if(R.t) return to xec */
	patch12(l);
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	L32I(A0, RREG, O(REG, PC));
	RET;				/* to R.PC: nextpc, or where fn branched */
}

static void
macret(void)
{
	Inst i;
	ulong cp1, cp2, cp3, cp4, cp5, linterp;

	/* RA1 = t(fp) */
	cp1 = bzfwd(EQZ, RA1);
	L32I(RA0, RA1, O(Type, destroy));
	cp2 = bzfwd(EQZ, RA0);
	L32I(RA2, RFP, O(Frame, fp));
	cp3 = bzfwd(EQZ, RA2);
	L32I(RA3, RFP, O(Frame, mr));
	cp4 = bzfwd(EQZ, RA3);

	L32I(RA2, RREG, O(REG, M));
	mem(Ldw, O(Heap, ref)-sizeof(Heap), RA2, RA3);
	ADDI(RA3, RA3, -1);
	cp5 = bzfwd(EQZ, RA3);
	mem(Stw, O(Heap, ref)-sizeof(Heap), RA2, RA3);

	L32I(RA1, RFP, O(Frame, mr));
	S32I(RA1, RREG, O(REG, M));
	L32I(RMP, RA1, O(Modlink, MP));
	S32I(RMP, RREG, O(REG, MP));
	L32I(RA3, RA1, O(Modlink, compiled));
	linterp = bzfwd(EQZ, RA3);

	patch12(cp4);
	CALLX0(RA0);		/* destroy(t(fp)) */
	S32I(RFP, RREG, O(REG, SP));
	L32I(RA1, RFP, O(Frame, lr));
	L32I(RFP, RFP, O(Frame, fp));
	S32I(RFP, RREG, O(REG, FP));
	JX(RA1);		/* goto lr(fp), compiled */

	patch12(linterp);
	CALLX0(RA0);
	S32I(RFP, RREG, O(REG, SP));
	L32I(RA1, RFP, O(Frame, lr));
	L32I(RFP, RFP, O(Frame, fp));
	S32I(RA1, RREG, O(REG, PC));
	S32I(RFP, RREG, O(REG, FP));
	toxec();		/* the caller is interpreted */

	patch12(cp1);
	patch12(cp2);
	patch12(cp3);
	patch12(cp5);
	memset(&i, 0, sizeof(i));
	i.add = AXNON;
	punt(&i, TCHECK|NEWPC, optab[IRET]);
}

static void
maccase(void)
{
	ulong loop, inner, out, l;

	/*
	 * RA1 = value, RA3 = table: n, then n (lo, hi, pc), then default pc
	 * RA2 = n, RA0 = n/2, RCON = pivot entry, RT1 = initial table
	 */
	L32I(RA2, RA3, 0);
	MOV(RT1, RA3);
	ADDI(RA3, RA3, 4);
	loop = pc;
	out = bzfwd(EQZ, RA2);
	l = bzfwd(LTZ, RA2);
	inner = pc;
	SRAI(RA0, RA2, 1);		/* n2 = n>>1 */
	ADDX2(RT2, RA0, RA0);		/* 3*n2 */
	ADDX4(RCON, RT2, RA3);		/* l = t + n2*3 */
	L32I(RTA, RCON, 0);
	{
		ulong s;

		s = bfwd(GE, RA1, RTA);
		MOV(RA2, RA0);		/* v < l[0]: n = n2 */
		jto(loop);
		patch8(s);
		L32I(RTA, RCON, 4);
		s = bfwd(GE, RA1, RTA);
		L32I(RT0, RCON, 8);	/* found: goto l[2] */
		JX(RT0);
		patch8(s);
	}
	ADDI(RA3, RCON, 12);		/* t = l+3 */
	ADDI(RTA, RA0, 1);
	SUB(RA2, RA2, RTA);		/* n -= n2+1 */
	{
		ulong s;

		s = bzfwd(EQZ, RA2);
		bzback(GEZ, RA2, inner);	/* n > 0 */
		patch12(s);
	}
	patch12(out);
	patch12(l);
	L32I(RA2, RT1, 0);		/* initial n */
	ADDX2(RA2, RA2, RA2);		/* 3*n */
	ADDX4(RT1, RA2, RT1);		/* &table[1+3n] - 4 */
	L32I(RT0, RT1, 4);		/* default */
	JX(RT0);
}

static void
macmcal(void)
{
	ulong l, l2, lab, interp;

	/* RA2 = new frame, RA3 = modlink, RA1 = offset of the link's pc */
	mem(Stw, O(Frame, lr), RA2, A0);
	mem(Stw, O(Frame, fp), RA2, RFP);
	L32I(RT0, RREG, O(REG, M));
	mem(Stw, O(Frame, mr), RA2, RT0);
	MOVI(RA0, -1);			/* nil module: rmcall raises exModule */
	l = bh(RA3, 1);
	ADD(RT0, RA3, RA1);
	L32I(RA0, RT0, 0);		/* RA0 = pc */
	patch12(l);

	l = bh(RA0, 1);
	mem(Ldw, O(Modlink, prog), RA3, RA1);
	lab = bzfwd(NEZ, RA1);		/* RA0 != H && m->prog != nil */
	patch12(l);

	S32I(A0, RREG, O(REG, st));
	S32I(RA2, RREG, O(REG, FP));
	S32I(RA0, RREG, O(REG, dt));
	ccall(rmcall);			/* a built-in (C) module */
	L32I(A0, RREG, O(REG, st));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	RET;

	patch12(lab);
	MOV(RFP, RA2);
	S32I(RA3, RREG, O(REG, M));
	mem(Ldw, O(Heap, ref)-sizeof(Heap), RA3, RA1);
	ADDI(RA1, RA1, 1);
	mem(Stw, O(Heap, ref)-sizeof(Heap), RA3, RA1);
	L32I(RMP, RA3, O(Modlink, MP));
	S32I(RMP, RREG, O(REG, MP));
	L32I(RA1, RA3, O(Modlink, compiled));
	interp = bzfwd(EQZ, RA1);
	JX(RA0);			/* compiled callee */
	patch12(interp);
	S32I(RFP, RREG, O(REG, FP));
	S32I(RA0, RREG, O(REG, PC));
	toxec();			/* interpreted callee */
	USED(l2);
}

static void
macfram(void)
{
	ulong ext;

	/* RA3 = type; returns the frame in RA2 */
	L32I(RA0, RREG, O(REG, SP));
	L32I(RA1, RA3, O(Type, size));
	ADD(RA0, RA0, RA1);		/* nsp = R.SP + t->size */
	L32I(RA1, RREG, O(REG, TS));
	ext = bfwd(GEU, RA0, RA1);	/* nsp >= R.TS: extend */

	L32I(RA2, RREG, O(REG, SP));
	S32I(RA0, RREG, O(REG, SP));
	S32I(RA3, RA2, O(Frame, t));
	MOVI(RA0, 0);
	S32I(RA0, RA2, O(Frame, mr));
	L32I(RT0, RA3, O(Type, initialize));
	JX(RT0);			/* t->initialize(RA2) returns to our caller */

	patch8(ext);
	S32I(RA3, RREG, O(REG, s));
	S32I(A0, RREG, O(REG, st));
	S32I(RFP, RREG, O(REG, FP));
	ccall(extend);
	L32I(A0, RREG, O(REG, st));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RA2, RREG, O(REG, s));
	L32I(RMP, RREG, O(REG, MP));
	RET;
}

/* mframe: RA0 = modlink, RA1 = offset of the link's frame type; frame in RA2 */
static void
macmfrm(void)
{
	ulong l, fast;

	l = bh(RA0, 1);			/* nil module: rmfram raises exModule */
	ADD(RT0, RA0, RA1);
	L32I(RA3, RT0, 0);		/* type */
	L32I(RT1, RA3, O(Type, initialize));
	fast = bzfwd(NEZ, RT1);
	mem(Lea, O(REG, dt), RREG, RA0);	/* rmfram leaves the frame in R.dt */
	patch12(l);
	S32I(A0, RREG, O(REG, st));
	S32I(RA3, RREG, O(REG, s));
	S32I(RA0, RREG, O(REG, d));
	S32I(RFP, RREG, O(REG, FP));
	ccall(rmfram);
	L32I(A0, RREG, O(REG, st));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	L32I(RA2, RREG, O(REG, dt));
	RET;
	patch12(fast);
	jmac(MacFRAM);			/* returns the frame in RA2 */
}

/* indw/indb/indl: RA0 = array, RA1 = index; returns RA0 = &a[i] */
static void
macind(int lg2)
{
	ulong l;

	l = bh(RA0, 0);
	jmac(MacBNDS);			/* nil array: bounds error, as xec.c */
	patch12(l);
	L32I(RA2, RA0, O(Array, len));
	l = bfwd(LTU, RA1, RA2);
	jmac(MacBNDS);
	patch8(l);
	L32I(RA0, RA0, O(Array, data));
	switch(lg2){
	case 0:	ADD(RA0, RA1, RA0); break;
	case 2:	ADDX4(RA0, RA1, RA0); break;
	case 3:	ADDX8(RA0, RA1, RA0); break;
	}
	RET;
}

static void macind0(void) { macind(0); }
static void macind2(void) { macind(2); }
static void macind3(void) { macind(3); }

static void
macmfra(void)
{
	S32I(A0, RREG, O(REG, st));
	S32I(RA3, RREG, O(REG, s));	/* type */
	S32I(RA0, RREG, O(REG, d));	/* destination */
	S32I(RFP, RREG, O(REG, FP));
	ccall(rmfram);
	L32I(A0, RREG, O(REG, st));
	L32I(RFP, RREG, O(REG, FP));
	L32I(RMP, RREG, O(REG, MP));
	RET;
}

static void
macrelq(void)
{
	S32I(RFP, RREG, O(REG, FP));
	S32I(A0, RREG, O(REG, PC));	/* resume after the call */
	toxec();
}

/*
 * Frame initialisers and destructors (t->initialize, t->destroy): the
 * interpreter does this with initmem/freeptrs; compiled frames call
 * these.  comi: RA2 = frame, stores H in each pointer.  comd: RFP =
 * frame, MacFRP on each pointer.
 */
static ulong frpaddr;

static void
comi(Type *t)
{
	int i, j, m, c;

	MOVI(RA0, -1);
	for(i = 0; i < t->np; i++){
		c = t->map[i];
		j = i<<5;
		for(m = 0x80; m != 0; m >>= 1){
			if(c & m)
				mem(Stw, j, RA2, RA0);
			j += sizeof(WORD*);
		}
	}
	RET;
}

static void
comd(Type *t)
{
	int i, j, m, c;

	S32I(A0, RREG, O(REG, dt));
	for(i = 0; i < t->np; i++){
		c = t->map[i];
		j = i<<5;
		for(m = 0x80; m != 0; m >>= 1){
			if(c & m){
				mem(Ldw, j, RFP, RA0);
				l32r(RT0, 0);		/* MacFRP */
				CALLX0(RT0);
			}
			j += sizeof(WORD*);
		}
	}
	L32I(A0, RREG, O(REG, dt));
	RET;
}

static void
typecom(Type *t)
{
	ulong *b, n, nl, ioff, doff;
	Module *om;

	if(t == nil || t->initialize != 0)
		return;
	om = mod;
	mod = nil;

	/* pass 0: count */
	pass = 0;
	pc = 0;
	litreset();
	l32r(RT0, newlit(0));	/* keep literal 0 for MacFRP */
	pc = 0;
	comi(t);
	ioff = 0;
	doff = pc;
	comd(t);
	n = pc;
	nl = nlit;

	b = codealloc(4*nl + 4 + n);
	if(b == nil){
		mod = om;
		error(exNomem);
	}
	tb = b;
	litbase = b;
	litmax = nl;
	b[nl] = 4*nl + 4;
	code = (uchar*)(b+nl+1);
	ibase = jitibus(code);
	pass = 1;
	pc = 0;
	litreset();
	newlit(frpaddr);
	comi(t);
	if(pc != doff)
		urk("typecom phase");
	comd(t);
	if(pc != n || nlit != nl)
		urk("typecom phase");
	jitexec(b, 4*nl + 4 + n);
	t->initialize = (void*)(ibase+ioff);
	t->destroy = (void*)(ibase+doff);
	tb = nil;
	tdone[ntdone++] = t;
	mod = om;
}

void
freecode(void *p)
{
	uchar *d;

	if(p == nil)
		return;
	d = jitdata(p);
	codefree(d - ((ulong*)d)[-1]);
}

static void
patchex(Module *m, ulong *p)
{
	Handler *h;
	Except *e;

	if((h = m->htab) == nil)
		return;
	for( ; h->etab != nil; h++){
		h->pc1 = p[h->pc1];
		h->pc2 = p[h->pc2];
		for(e = h->etab; e->s != nil; e++)
			e->pc = p[e->pc];
		if(e->pc != -1)
			e->pc = p[e->pc];
	}
}

#ifdef JITPROF
static ulong jpn[256], jpb[256], jpl[256];
ulong jpnarrow;
static void
jitprof(Module *m, ulong n, ulong lits)
{
	int o;

	print("jitsz %s %lud %lud %lud\n", m->name, n, lits, (ulong)patch[m->nprog]);
	print("jitnarrow %s %lud\n", m->name, jpnarrow);
	jpnarrow = 0;
	for(o = 0; o < 256; o++)
		if(jpn[o])
			print("jitop %s %d %lud %lud %lud\n", m->name, o, jpn[o], jpb[o], jpl[o]);
	memset(jpn, 0, sizeof jpn);
	memset(jpb, 0, sizeof jpb);
	memset(jpl, 0, sizeof jpl);
}
#endif

static void
gencode(Module *m, int size)
{
	int i;

	for(i = 0; i < size; i++){
#ifdef JITPROF
		int l0 = nlit;
#endif
		if(pass == 0)
			patch[i] = pc;
		else if(patch[i] != pc)
			urk("phase error");
		comp(&m->prog[i]);
#ifdef JITPROF
		if(pass){
			jpn[m->prog[i].op]++;
			jpb[m->prog[i].op] += pc - patch[i];
			jpl[m->prog[i].op] += nlit - l0;
		}
#endif
	}
	patch[size] = pc;
	/* only the macros this module calls, and the ones they jump to */
	macused[MacFRP] = 1;		/* frpaddr, the type destructors */
	if(macused[MacMOVP])
		macused[MacFRP] = 1;
	if(macused[MacMFRM])
		macused[MacFRAM] = 1;
	if(macused[MacIND0] || macused[MacIND2] || macused[MacIND3])
		macused[MacBNDS] = 1;
	inmacro = 1;
	for(i = 0; i < nelem(mactab); i++){
		if(!macused[mactab[i].idx])
			continue;
		align4();
		if(pass == 0)
			macro[mactab[i].idx] = pc;
		else if(macro[mactab[i].idx] != pc)
			urk("macro phase error");
		mactab[i].gen();
	}
	inmacro = 0;
}

/*
 * A module is compiled all or nothing.  Until the last allocation has
 * succeeded nothing of the module points at the new code: the links,
 * the exception and case tables and the entry are rewritten only then
 * (the "commit" in xcompile), by code that cannot fail.  The types are
 * the exception, since typecom publishes each as it goes; tdone lists
 * them, and xcompileundo takes their code back, as their destructors
 * call MacFRP in the module's code, which is freed.
 *
 * It used to rewrite each link before compiling its frame type: when a
 * type found no memory the module stayed interpreted with links that
 * were addresses in freed code, taken for Dis instructions at the next
 * call.
 */
static ulong *xb;

static void
xcompileundo(void)
{
	Type *t;

	while(ntdone > 0){
		t = tdone[--ntdone];
		freecode(t->initialize);
		t->initialize = 0;
		t->destroy = 0;
	}
	codefree(tb);
	codefree(xb);
	free(tdone);
	free(patch);
	free(tinit);
	tb = nil;
	xb = nil;
	tdone = nil;
	patch = nil;
	tinit = nil;
	mod = nil;
}

/*
 * Called by compile() in os/esp32s3/jitmem.c, which catches the
 * errors (urk, exNomem): failed is then called to clean up and the
 * module stays interpreted.
 */
void
xcompilefailed(Module *m, char *why)
{
	jitstats[2]++;
	print("jit: %s: not compiled: %s\n", m->name, why);
	xcompileundo();
}

int
xcompile(Module *m, int size, Modlink *ml)
{
	Link *l;
	Modl *e;
	int i, nt;
	ulong n, *b, total, mibase, *pctab;
	char *why;

#ifdef FAULTTEST
	jitfailn = jitfailat;
	jitfailat = 0;
	jitallocn = 0;
#endif
	b = nil;
	xb = nil;
	tb = nil;
	ntdone = 0;
	/* at most one type a link and one a type descriptor get code */
	nt = m->ntype;
	for(l = m->ext; l->name; l++)
		nt++;
	if(ml != nil)
		nt += ml->nlinks;
	patch = jmalloc((size+1)*sizeof(*patch));
	tinit = jmalloc(m->ntype*sizeof(*tinit)+1);
	tdone = jmalloc((nt+1)*sizeof(*tdone));
	if(patch == nil || tinit == nil || tdone == nil){
		why = "no memory";
		goto bad;
	}
	memset(tinit, 0, m->ntype*sizeof(*tinit)+1);
	preamble();

	/* pass 0: sizes and literal count, at a provisional address */
	mod = m;
	pass = 0;
	pc = 0;
	litreset();
	memset(macused, 0, sizeof macused);
	ibase = 0x42800000;
	litbase = nil;
	far = 0;
	gencode(m, size);
	n = pc;
	if(n > MAXCODE){
		/* too big for J: again, with every jump through a literal */
		far = 1;
		pc = 0;
		litreset();
		memset(macused, 0, sizeof macused);
		gencode(m, size);
		n = pc;
	}
	litmax = nlit;
	total = 4*litmax + 4 + n;
	if(total > MAXLIT){
		jitstats[1]++;
		print("jit: %s: %lud bytes of code, left to the interpreter\n", m->name, n);
		goto refused;
	}
	b = codealloc(total);
	xb = b;
	if(b == nil){
		why = "no executable memory";
		goto bad;
	}
	litbase = b;
	b[litmax] = 4*litmax + 4;
	code = (uchar*)(b+litmax+1);
	ibase = jitibus(code);

	/* pass 1: the code */
	pass = 1;
	pc = 0;
	litreset();
	gencode(m, size);
	if(pc != n || nlit != litmax)
		urk("phase error at end");
#ifdef JITPROF
	jitprof(m, n, litmax);
#endif

	/* what is left that can fail: the types' code (and the pc table) */
	frpaddr = RELPC(macro[MacFRP]);
	mibase = ibase;
	for(l = m->ext; l->name; l++)
		typecom(l->frame);
	if(ml != nil)
		for(i = 0; i < ml->nlinks; i++)
			typecom(ml->links[i].frame);
	for(i = 0; i < m->ntype; i++){
		if(tinit[i] != 0)
			typecom(m->type[i]);
	}
	/* native offset of each Dis pc, packed: debug, prof (jitpcfind) */
	pctab = jitpcpack(patch, size+1);	/* nil: the module runs without */

	/* commit: from here on nothing fails */
	ibase = mibase;
	for(l = m->ext; l->name; l++)
		l->u.pc = (Inst*)(mibase+patch[l->u.pc-m->prog]);
	if(ml != nil){
		e = &ml->links[0];
		for(i = 0; i < ml->nlinks; i++){
			e->u.pc = (Inst*)(mibase+patch[e->u.pc-m->prog]);
			e++;
		}
	}
	patchex(m, patch);
	reloctables(m, size, mibase);
	m->entry = (Inst*)RELPC(patch[m->entry-m->prog]);
	m->pctab = pctab;
	xb = nil;
	ntdone = 0;
	free(tdone);
	free(patch);
	free(tinit);
	tdone = nil;
	patch = nil;
	tinit = nil;
	free(m->prog);
	m->prog = (Inst*)ibase;
	m->compiled = 1;
	jitexec(b, total);
	jitstats[0]++;
	jitstats[3] += total;
	if(cflag > 1)
		print("jit: %s: %d dis -> %lud bytes at %#lux%s\n",
			m->name, size, total, ibase, far ? " (far)" : "");
	mod = nil;
	return 1;

bad:
	jitstats[2]++;
	print("jit: %s: not compiled: %s\n", m->name, why);
refused:
	xcompileundo();
	return 0;
}
