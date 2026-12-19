/* gerado por hostbuild/mkroot.py -- nao editar */
/* rootimg: 533 qids, 479 arquivos, 2260435 bytes; secao .iromdata */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

/* as tabelas e os bytes do FS da particao ficam em rootfs.img */
/* magic, nqid, nbytes, soma (area de dados); rootsel.c confere */
__attribute__((section(".iromdata"))) ulong fullhdr[4] = {0x52465331, 533, 2260435, 0xe9440c6e};
