/* gerado por hostbuild/mkroot.py -- nao editar */
/* rootimg: 530 qids, 478 arquivos, 2154624 bytes; secao .iromdata */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

/* as tabelas e os bytes do FS da particao ficam em rootfs.img */
/* magic, nqid, nbytes, soma (area de dados); rootsel.c confere */
__attribute__((section(".iromdata"))) ulong fullhdr[4] = {0x52465331, 530, 2154624, 0x6cd7bfca};
