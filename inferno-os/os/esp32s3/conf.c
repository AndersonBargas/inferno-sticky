/*
 * Tabela de devices do kernel.  No build original este arquivo e' gerado
 * pelo mkdevlist a partir de um arquivo de configuracao; aqui e' escrito a
 * mao com o conjunto minimo para o console.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

extern Dev consdevtab, dupdevtab, pipedevtab, rootdevtab, XXXdevtab, progdevtab, srvdevtab,
	envdevtab, drawdevtab, pointerdevtab, sensorsdevtab, buttonsdevtab,
	ramfsdevtab, datafsdevtab;

Dev *devtab[] =
{
	&consdevtab,
	&progdevtab,
	&srvdevtab,
	&envdevtab,
	&drawdevtab,
	&pointerdevtab,
	&sensorsdevtab,	/* #S: /dev/rtc, /dev/imu, /dev/th, /dev/buzzer */
	&buttonsdevtab,	/* #B: /dev/buttons (eventos dos 3 botoes) */
	&ramfsdevtab,	/* #R: FS na RAM (o boot monta em /tmp) */
	&datafsdevtab,	/* #P: FS log-estruturado na particao `data' (/data) */
	&rootdevtab,
	&XXXdevtab,
	&pipedevtab,	/* #|: pipes; o shell usa em `{cmd}' e `cmd | cmd'
			 * (sem ele: `panic: devno | 0x7c') */
	nil
};

void
links(void)
{
}
