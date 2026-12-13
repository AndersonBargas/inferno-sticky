/*
 * Registro dos modulos nativos (o build original gera este arquivo a partir
 * da lista de modulos; aqui estao so os que linkamos).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "interp.h"

void
modinit(void)
{
	sysmodinit();
	drawmodinit();
	tkmodinit();
}
