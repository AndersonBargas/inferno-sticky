/*
 * Flash do ESP32-S3: janela do root FS na MMU do cache.
 *
 * A flash do Sticky tem 32 MB (W25Q256, JEDEC ef 4019), mas o app usa
 * so' os 16 MB de baixo: o cache do S3 mapeia a flash DROM em paginas de
 * 64 KB e, com o bootloader atual (sem CONFIG_BOOTLOADER_CACHE_32BIT_
 * ADDR_*), o endereco na flash e' de 24 bits.  Ver docs/port-plan.md
 * §67.
 *
 * A MMU do cache (0x600C5000, 512 entradas de 64 KB, compartilhada entre
 * os barramentos I e D) ja' esta' assim ocupada:
 *
 *   entradas   0..5    IROM do app    0x42000020 (as 6 paginas do codigo)
 *   entrada    64      DROM do app    0x3C400020 (app_desc; o FS nao mora
 *                                        mais aqui, ver §52/§67)
 *   entradas 128..255  PSRAM          0x3C800000 (8 MB, psram.c)
 *
 * O resto esta' livre.  Como o DROM/PSRAM linear e' 0x3C000000-0x3E000000
 * (32 MB / 512 entradas), as entradas 256..511 sao uma janela de 16 MB em
 * 0x3D000000.  Em vez de um cache de paginas ou de comandos pela SPI1,
 * mapeamos a particao `rootfs' INTEIRA de uma vez:
 *
 *   0x3D000000  janela do root FS (entradas 256..477; particao <= 13,875 MB)
 *   0x3DE00000  janela de 1 pagina para a tabela de particoes (entrada
 *               478 -> pagina 0 da flash, tabela em 0x8000)
 *
 * Depois do mapeamento o devroot le' byte a byte, exatamente como lia do
 * DROM: nenhum page cache, nenhum comando de usuario, nenhuma troca de
 * MMU em runtime (e portanto nenhum cache disable / codigo na IRAM).
 *
 * A tabela de particoes e' lida da flash (nao ha constante de build): o
 * kernel acha a particao pelo rotulo `rootfs', confere o alinhamento de
 * 64 KB e mapeia.  Se a tabela nao existir (imagem antiga), a particao
 * nao for encontrada ou a geometria nao servir, flashinit() devolve um
 * codigo negativo e o rootsel.c cai no FS de console embutido na DRAM.
 *
 * A janela e' montada uma vez no boot; a flash e' read-only para o
 * kernel, entao nao ha coerencia de cache a manter.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	MMUBASE		= 0x600C5000,	/* tabela da MMU do cache */
	MMUINVALID	= 1<<14,	/* 1 = entrada invalida */
	MMUTYPE		= 1<<15,	/* 1 = PSRAM, 0 = flash */
	MMUVADDRMASK	= 0x1ffffff,	/* 512 entradas * 64 KB = 32 MB */

	MMUPAGE		= 0x10000,
	FLASHMAX	= 0x1000000,	/* 16 MB: limite de 24 bits do cache */

	/* janelas livres (ver o comentario acima) */
	FLASHWIN	= 0x3D000000,	/* entradas 256..477 (222 paginas) */
	FLASHENTRY	= (FLASHWIN & MMUVADDRMASK) >> 16,
	FLASHWINMAX	= 0xDE0000,	/* 13.875 MB: a entrada 478 e' a tabela */
	PARTWIN		= 0x3DE00000,	/* entrada 478: pagina 0 da flash */
	PARTENTRY	= (PARTWIN & MMUVADDRMASK) >> 16,

	PARTOFF		= 0x8000,	/* tabela de particoes da IDF */
	PARTMAX		= 0x1000,	/* um setor */
	PARTLABEL	= 16,

	/* particao de dados (tipo 1); subtipo 0x40 = "nosso" */
	PTDATA		= 1,
};

int	flashok;			/* 1 = janela mapeada */
ulong	flashrootoff;			/* offset da particao rootfs */
ulong	flashrootlen;			/* tamanho da particao */

static int	flasherr;		/* primeiro erro (nao tenta de novo) */

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

/*
 * Procura a particao `label' na tabela (32 bytes por entrada; a ultima
 * entrada valida e' o MD5 com magic 0xEBEB, entao o laco para no
 * primeiro magic diferente de 0xAA50).
 *
 * Nao e' static: o flashwr.c usa a mesma busca para achar a particao
 * `data' (depois do flashinit, que e' quem mapeia a pagina 0 em PARTWIN).
 */
int
flashpart(char *label, ulong *offp, ulong *sizep)
{
	uchar *p;
	char name[PARTLABEL+1];
	int i;

	p = (uchar*)(PARTWIN + PARTOFF);
	for(i = 0; i < PARTMAX/32; i++, p += 32){
		if(p[0] == 0xff && p[1] == 0xff)
			break;
		if(p[0] != 0xaa || p[1] != 0x50)
			break;
		if(p[2] != PTDATA)
			continue;
		memmove(name, p+12, PARTLABEL);
		name[PARTLABEL] = 0;
		if(strcmp(name, label) != 0)
			continue;
		*offp = le32(p+4);
		*sizep = le32(p+8);
		return 0;
	}
	return -2;
}

/*
 * Mapeia as paginas da particao na janela e invalida o D-cache da faixa
 * (nenhuma linha dessas pode estar valida de outro mapeamento).  A ROM
 * conta itens de 32 bytes -- ver cacheinvalidate() em psram.c.
 */
static void
flashmap(ulong off, ulong size)
{
	volatile ulong *mmu;
	ulong npg, i;

	mmu = (volatile ulong*)MMUBASE;
	npg = (size + MMUPAGE-1) / MMUPAGE;
	for(i = 0; i < npg; i++)
		mmu[FLASHENTRY + i] = (off >> 16) + i;
	cacheinvalidate(FLASHWIN, npg*MMUPAGE);
}

/*
 * Monta a janela do root FS.  Devolve 0 ou um codigo negativo:
 *
 *   -1  o que esta' em 0x8000 nao parece uma tabela de particoes
 *   -2  nao ha particao `rootfs'
 *   -3  geometria ruim (offset fora de 64 KB, tamanho 0, fim > 16 MB)
 *   -4  particao maior que a janela (13,875 MB)
 *
 * Depois do primeiro erro o resultado fica guardado (flasherr): chamadas
 * seguintes devolvem o mesmo codigo sem tentar de novo.
 */
int
flashinit(void)
{
	volatile ulong *mmu;
	ulong off, size;
	int e;

	if(flashok)
		return 0;
	if(flasherr){
		e = flasherr;
		return e;
	}
	mmu = (volatile ulong*)MMUBASE;

	/* a tabela de particoes esta' na pagina 0 da flash */
	mmu[PARTENTRY] = 0;		/* pagina 0, tipo flash */
	cacheinvalidate(PARTWIN, MMUPAGE);
	e = flashpart("rootfs", &off, &size);
	if(e != 0){
		flasherr = e;
		print("flash: particao 'rootfs' nao encontrada na tabela em %p: %d\n",
			(void*)(PARTWIN+PARTOFF), e);
		return e;
	}
	if((off & (MMUPAGE-1)) != 0 || size == 0 || off > FLASHMAX ||
	   size > FLASHMAX - off){
		flasherr = -3;
		print("flash: particao 'rootfs' em 0x%ux com %lud bytes: geometria invalida\n",
			off, size);
		return -3;
	}
	if(size > FLASHWINMAX){
		flasherr = -4;
		print("flash: particao 'rootfs' com %lud KB nao cabe na janela de %lud KB\n",
			size/1024, FLASHWINMAX/1024);
		return -4;
	}

	flashrootoff = off;
	flashrootlen = size;
	flashmap(off, size);
	flashok = 1;
	print("flash: root FS na particao 0x%ux (%lud KB, %lud paginas de 64 KB) na janela %p\n",
		off, size/1024, (size + MMUPAGE-1)/MMUPAGE, (void*)FLASHWIN);
	return 0;
}

/*
 * Le' n bytes da particao rootfs para buf.  `off' e' relativo ao inicio
 * da particao (o mesmo espaco da janela).  Devolve 0 ou -1.
 *
 * Para volumes grandes (a soma do FS no boot, o devroot) use flashat(),
 * que devolve o ponteiro direto na janela -- e' o mesmo tipo de acesso
 * que o devroot fazia no DROM.
 */
int
flashread(ulong off, void *buf, ulong n)
{
	if(!flashok || off > flashrootlen || n > flashrootlen - off)
		return -1;
	memmove(buf, (uchar*)FLASHWIN + off, n);
	return 0;
}

void*
flashat(ulong off)
{
	if(!flashok || off > flashrootlen)
		return nil;
	return (void*)(FLASHWIN + off);
}
