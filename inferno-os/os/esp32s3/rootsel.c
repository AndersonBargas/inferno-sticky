/*
 * Montagem do root FS no boot: particao `rootfs' da flash ou fallback.
 *
 * O FS principal nao mora mais no DROM do app (era o teto de 4 paginas de
 * MMU = 262.144 B, ver docs/port-plan.md §52).  Ele e' gravado como uma
 * imagem 'RFS1' na particao `rootfs' (partitions.csv: 0x410000, 12 MB) e
 * o kernel a le' pela janela de 0x3D000000 que o flash.c mapeia na MMU do
 * cache.  Nada de page cache: o devroot le' byte a byte do mesmo jeito
 * que lia do DROM.
 *
 * O FS de console (rootimg-console/, 10 qids, ~19 KB) continua embutido
 * na DRAM (.iromdata) e e' o fallback quando a particao nao valida -- o
 * mesmo caminho de antes.
 *
 * As TABELAS tambem nao vem mais da flash: o hostbuild/mkroot.py gera as
 * tabelas C (nomes, qids, dotdot, primeiro filho, numero de filhos,
 * offsets) para o kernel e a imagem binaria para a particao.  Isso evita
 * um formato binario de tabela e mantem o devroot.c intacto (ele declara
 * rootdata[]/roottab[]/rootmaxq e ESCREVE nelas: rootattach ajusta
 * roottab[].length e rootdata[].size).
 *
 * A escolha e' feita por um teste de leitura na particao: cabecalho
 * 'RFS1' (magic, versao, nqid, nbytes, soma) + a soma de TODOS os bytes
 * da area de dados, pelo mesmo caminho que o devroot vai usar depois.  Se
 * a imagem nao for a que este kernel espera (outro build, particao nao
 * gravada, tabela de particoes antiga), a soma nao fecha e o FS de console
 * entra sozinho, com o motivo no console.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "rootfs-console.h"
#include "rootfs-full.h"

enum {
	MAXQ = CONSOLENQID > FULLNQID ? CONSOLENQID : FULLNQID,
	HDRMAGIC = 0x52465331,		/* 'RFS1' -- igual a hostbuild/mkroot.py */
	HDRVERSION = 2,
	HDRSIZE = 64,
	/* campos u32 LE do cabecalho da imagem (ver mkroot.py) */
	HDR_IDX_MAGIC = 0,
	HDR_IDX_VERSION = 1,
	HDR_IDX_NQID = 2,
	HDR_IDX_NFILES = 3,
	HDR_IDX_NBYTES = 4,
	HDR_IDX_SUM = 5,
	HDR_IDX_DATAOFF = 6,
	HDR_IDX_IMGSIZE = 7,
	HDR_IDX_DATASIZE = 8,
	HDR_NWORD = 16,
	HDRMAXBYTES = 16*1024*1024,
};

/*
 * Tabelas ativas do devroot (/).  MAXQ e' o maior dos dois FS, entao a
 * montagem sempre cabe.  Ver o comentario acima: precisam ser gravaveis.
 */
Dirtab		roottab[MAXQ];
Rootdata	rootdata[MAXQ];
int		rootmaxq;

int	rootfsfull;			/* 1 = FS da particao (flash) */

/* tamanhos dos arquivos do FS da particao: rootattach() le' *sizep */
static int	rootlen[MAXQ];

extern Dirtab	consoleroottab[];
extern Rootdata	consolerootdata[];
extern int	consolemaxq;

/* tabelas geradas pelo mkroot.py (modo --image) */
extern Dirtab	fullroottab[];
extern ulong	fulloff[];
extern int	fullchild[];
extern int	fullnchild[];
extern int	fulldotdot[];
extern ulong	fullhdr[4];

static char*
hdrerrstr(int e)
{
	switch(e){
	case -1: return "sem a particao (ver a linha do flash)";
	case -2: return "leitura do cabecalho falhou";
	case -3: return "magic != RFS1";
	case -4: return "versao do formato";
	case -5: return "nqid diferente deste kernel";
	case -6: return "nbytes/soma de outro build";
	case -7: return "geometria da imagem";
	case -8: return "soma dos dados nao confere";
	}
	return "erro desconhecido";
}

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

/*
 * Valida a imagem do FS na particao.  Devolve 0 ou um codigo negativo no
 * primeiro problema (sai no console do boot).
 *
 *   -1  flashinit falhou (sem particao: ver o motivo no print dele)
 *   -2  nao conseguiu ler o cabecalho
 *   -3  magic != 'RFS1'
 *   -4  versao/formato diferente
 *   -5  nqid diferente do que este kernel conhece (FULLNQID)
 *   -6  nbytes/soma nao batem com as tabelas compiladas (outro build)
 *   -7  dataoff/imgsize/datasize inconsistentes ou imagem maior que a particao
 *   -8  a soma dos bytes da area de dados nao confere
 */
static int
flashcheck(void)
{
	uchar hdr[HDRSIZE], *p;
	ulong w[HDR_NWORD];
	ulong magic, ver, nqid, nfiles, nbytes, sum, dataoff, imgsize, datasize;
	ulong s, i;
	int e;

	if((e = flashinit()) != 0)
		return -1;	/* o motivo sai no print do flash.c */
	if(flashread(0, hdr, sizeof hdr) != 0)
		return -2;
	for(i = 0; i < HDR_NWORD; i++)
		w[i] = le32(hdr + 4*i);
	magic = w[HDR_IDX_MAGIC];
	ver = w[HDR_IDX_VERSION];
	nqid = w[HDR_IDX_NQID];
	nfiles = w[HDR_IDX_NFILES];
	nbytes = w[HDR_IDX_NBYTES];
	sum = w[HDR_IDX_SUM];
	dataoff = w[HDR_IDX_DATAOFF];
	imgsize = w[HDR_IDX_IMGSIZE];
	datasize = w[HDR_IDX_DATASIZE];

	if(magic != HDRMAGIC || magic != fullhdr[0])
		return -3;
	if(ver != HDRVERSION)
		return -4;
	if(nqid != FULLNQID || nqid < 2 || nqid > MAXQ)
		return -5;
	if(nbytes != fullhdr[2] || sum != fullhdr[3])
		return -6;
	if(dataoff != HDRSIZE || datasize == 0 || dataoff > imgsize ||
	   dataoff + datasize != imgsize || imgsize > flashrootlen ||
	   imgsize > HDRMAXBYTES)
		return -7;

	/* o mesmo laco de leitura que o devroot vai fazer depois */
	p = flashat(dataoff);
	if(p == nil)
		return -7;
	s = 0;
	for(i = 0; i < datasize; i++)
		s = s*31 + p[i];
	if(s != sum)
		return -8;

	print("rootfs: particao 0x%ux (%lud KB): %lud qids, %lud arquivos, "
		"%lud bytes (imagem %lud), soma %8.8ux ok\n",
		flashrootoff, flashrootlen/1024, nqid, nfiles, nbytes,
		imgsize, sum);
	return 0;
}

/*
 * Monta as tabelas ativas a partir das tabelas C e da janela da flash.
 * Para arquivo, `rootdata[i].ptr' aponta direto na janela (zero copy) e
 * `sizep' aponta para rootlen[]; para diretorio, ptr/size sao o primeiro
 * filho e o numero de filhos, como o mkroot.py sempre gerou.
 */
static void
flashmount(void)
{
	int i;

	for(i = 0; i < FULLNQID; i++){
		roottab[i] = fullroottab[i];
		rootdata[i].dotdot = fulldotdot[i];
		if(roottab[i].qid.type & QTDIR){
			rootdata[i].ptr = fullnchild[i] ? &roottab[fullchild[i]] : nil;
			rootdata[i].size = fullnchild[i];
			rootdata[i].sizep = nil;
		}else{
			rootlen[i] = (int)roottab[i].length;
			rootdata[i].ptr = flashat(fulloff[i]);
			rootdata[i].size = 0;
			rootdata[i].sizep = &rootlen[i];
		}
	}
	rootmaxq = FULLNQID;
}

static void
consolemount(void)
{
	memmove(roottab, consoleroottab, CONSOLENQID*sizeof(Dirtab));
	memmove(rootdata, consolerootdata, CONSOLENQID*sizeof(Rootdata));
	rootmaxq = consolemaxq;
}

void
rootfsinit(void)
{
	int e;

	e = flashcheck();
	rootfsfull = (e == 0);
	if(rootfsfull){
		flashmount();
	}else{
		consolemount();
		print("rootfs: console na DRAM (%d qids); FS da particao recusado: %d (%s)\n",
			rootmaxq, e, hdrerrstr(e));
	}
}
