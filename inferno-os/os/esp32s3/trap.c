/*
 * Xtensa exceptions: install the vector table and print the cause.
 *
 * trap.S builds a Ureg (a0..a15, PS, PC, SAR, loops, EXCCAUSE/EXCVADDR)
 * and calls exchandler() with it.  This file also checks at build time
 * that the C Ureg and the assembler frame have the same offsets.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

#include "trap.h"

/* C and trap.S must agree on the frame */
typedef char uregframecheck[
	(__builtin_offsetof(Ureg, a0) == U_A0 &&
	 __builtin_offsetof(Ureg, a1) == U_A1 &&
	 __builtin_offsetof(Ureg, a15) == U_A15 &&
	 __builtin_offsetof(Ureg, ps) == U_PS &&
	 __builtin_offsetof(Ureg, pc) == U_PC &&
	 __builtin_offsetof(Ureg, sar) == U_SAR &&
	 __builtin_offsetof(Ureg, lcount) == U_LCOUNT &&
	 __builtin_offsetof(Ureg, lbeg) == U_LBEG &&
	 __builtin_offsetof(Ureg, lend) == U_LEND &&
	 __builtin_offsetof(Ureg, cause) == U_CAUSE &&
	 __builtin_offsetof(Ureg, vaddr) == U_VADDR &&
	 sizeof(Ureg) == U_FRAME) ? 1 : -1];

extern uchar _vecbase[];

void
trapinit(void)
{
	ulong v;

	v = (ulong)_vecbase;
	asm volatile("wsr %0, vecbase; rsync" :: "r"(v));
	{
		ulong r;
		asm volatile("rsr %0, vecbase" : "=r"(r));
		print("trapinit: vecbase=%p (expected %p)\n", r, v);
	}
}

static void
hexput(ulong v)
{
	int i, d;

	for(i = 28; i >= 0; i -= 4){
		d = (v >> i) & 0xf;
		uartputc(d < 10 ? '0'+d : 'a'+d-10);
	}
}

void
exchandler(Ureg *ur)
{
	int cause;
	ulong epc, vaddr;

	excmoff();
	if(ur == nil){
		uartputc('!');
		uartputc('n');
		uartputc('i');
		uartputc('l');
		uartputc('\n');
		crashrecord(CrashTrap, 0, 0, 0, 0, nil, "no frame");
		crashreset();
	}
	cause = ur->cause;
	epc = ur->pc;
	vaddr = ur->vaddr;

	/*
	 * The record in RTC memory comes first (health.c): this handler's
	 * output may never reach the USB console.  In the radio's bring-up
	 * (WiFi round 17) the window state matters too: fatalfault() keeps
	 * it in the fault record, with code 0x80+cause, and resets.
	 */
	{
		ulong a[16];

		a[0] = ur->a0; a[1] = ur->a1; a[2] = ur->a2; a[3] = ur->a3;
		a[4] = ur->a4; a[5] = ur->a5; a[6] = ur->a6; a[7] = ur->a7;
		a[8] = ur->a8; a[9] = ur->a9; a[10] = ur->a10; a[11] = ur->a11;
		a[12] = ur->a12; a[13] = ur->a13; a[14] = ur->a14; a[15] = ur->a15;
		crashrecord(CrashTrap, cause, epc, vaddr, ur->ps, a, nil);
		faultregs(epc, ur->ps, a);
		if(radioinit)
			fatalfault(0x80 | cause, epc, vaddr, ur->a0);
	}

	/* Marker on the UART *before* print: print() is silent before
		 * uartinstall (null screenputs), and an exception in that phase must
		 * reach the console anyway. */
	uartputc('!');
	uartputc('0' + cause/10);
	uartputc('0' + cause%10);
	uartputc(' ');
	hexput(epc);
	uartputc(' ');
	hexput(vaddr);
	uartputc(' ');
	hexput(ur->a0);
	uartputc('\n');

	/* the console may be deferred (perf.c/klog.c): flush what is missing
		 * before printing the failure, otherwise the boot diagnostics are lost */
	uartquiet = 0;		/* the failure must reach the UART */
	klogconsole(1);
	print("\n*** excecao Xtensa: cause=%d epc=%p vaddr=%p ra=%p ps=%p\n",
		cause, epc, vaddr, ur->a0, ur->ps);
	/* no fbdump: 96 KB of hex stalls the console (bring-up request) */

	/* dump a0..a15 of the interrupted context: with -mabi=call0 a0 is
		 * scratch (not a trustworthy "ra"), so the full dump is what lets us
		 * find the guilty variable in the disassembly. */
	print("regs:");
	print(" a0=%p a1=%p a2=%p a3=%p", ur->a0, ur->a1, ur->a2, ur->a3);
	print(" a4=%p a5=%p a6=%p a7=%p", ur->a4, ur->a5, ur->a6, ur->a7);
	print("\n     ");
	print(" a8=%p a9=%p a10=%p a11=%p", ur->a8, ur->a9, ur->a10, ur->a11);
	print(" a12=%p a13=%p a14=%p a15=%p", ur->a12, ur->a13, ur->a14, ur->a15);
	print("\n");

	switch(cause){
	case 0: print("  (illegal instruction)\n"); break;
	case 1: print("  (syscall)\n"); break;
	case 2: print("  (instruction fetch error)\n"); break;
	case 3: print("  (load/store error)\n"); break;
	case 4: print("  (Level1Interrupt outside the dispatcher!)\n"); break;
	case 6: print("  (integer divide by zero)\n"); break;
	case 9: print("  (load/store alignment)\n"); break;
	case 20: print("  (instruction fetch prohibited: cache attr does not allow it)\n"); break;
	case 28: print("  (load prohibited)\n"); break;
	case 29: print("  (store prohibited)\n"); break;
	}
	crashreset();
}
