/*
 * Excecoes do Xtensa: instala a tabela de vetores e imprime a causa.
 *
 * O trap.S monta um Ureg (a0..a15, PS, PC, SAR, lacos, EXCCAUSE/EXCVADDR)
 * e chama exchandler() com ele.  Este arquivo tambem confere, no build,
 * que o Ureg do C e o quadro do assembler tem os mesmos offsets.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"

#include "trap.h"

/* o C e o trap.S tem que concordar sobre o quadro */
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
		print("trapinit: vecbase=%p (esperado %p)\n", r, v);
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

	if(ur == nil){
		uartputc('!');
		uartputc('n');
		uartputc('i');
		uartputc('l');
		uartputc('\n');
		for(;;)
			;
	}
	cause = ur->cause;
	epc = ur->pc;
	vaddr = ur->vaddr;

	/* Marcador pelo UART *antes* do print: print() e' silencioso antes
	 * do uartinstall (screenputs nulo), e uma excecao nessa fase tem
	 * que aparecer no console de qualquer jeito. */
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

	/* o console pode estar adiado (perf.c/klog.c): solta o que faltou
	 * antes de imprimir a falha, senao o diagnostico do boot se perde */
	klogconsole(1);
	print("\n*** excecao Xtensa: cause=%d epc=%p vaddr=%p ra=%p ps=%p\n",
		cause, epc, vaddr, ur->a0, ur->ps);
	/* sem fbdump: 96 KB de hex travam o console (pedido do bring-up) */

	/* despeja a0..a15 do contexto interrompido: com -mabi=call0 a0 e'
	 * scratch (nao e' um "ra" confiavel), entao o dump completo e' o que
	 * permite achar a variavel culpada no disassembly. */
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
	case 4: print("  (Level1Interrupt fora do dispatcher!)\n"); break;
	case 6: print("  (integer divide by zero)\n"); break;
	case 9: print("  (load/store alignment)\n"); break;
	case 20: print("  (instruction fetch prohibited: cache attr nao permite)\n"); break;
	case 28: print("  (load prohibited)\n"); break;
	case 29: print("  (store prohibited)\n"); break;
	}
	for(;;)
		;
}
