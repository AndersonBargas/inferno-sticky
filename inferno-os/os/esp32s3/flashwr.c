/*
 * Escrita na particao `data' do flash -- round 78.  (Desde a OTA, as
 * mesmas operacoes valem para qualquer regiao acima do bootloader e da
 * tabela: flashrgn*, usadas pelo ota.c.)
 *
 * O kernel deste port e' XIP: codigo no IROM, dados na DRAM/PSRAM, e ate'
 * agora a flash era so' leitura (o root FS vem pela janela da MMU do
 * cache, ver flash.c).  Este arquivo abre a unica porta de escrita:
 *
 *   - a particao `data' (partitions.csv: 0xE10000..0x1000000, 1,94 MB);
 *   - leitura pelo comando READ (0x03) em blocos de 64 bytes.  NAO ha
 *     janela da MMU para a `data': a janela seria lida pelo cache, e
 *     depois de um page program o D-cache devolve a linha velha (foi o
 *     que aconteceu no primeiro teste do round 78: o comando de leitura
 *     via o byte novo e a janela via 0xFF).  O log do datafs le' pouco
 *     (o replay para no primeiro registro invalido) e a leitura por
 *     comando nao tem esse problema;
 *   - escrita/erase pelos comandos da ROM (esp_rom_opiflash_exec_cmd, a
 *     mesma funcao que o psram.c usa para a PSRAM no CS1): WREN 0x06,
 *     PP 0x02, SE 0x20, RDSR 0x05, RDID 0x9F, READ 0x03.
 *
 * Por que a ROM e nao registradores na mao: a espera do fim do PP/SE tem
 * que acontecer SEM nenhum fetch de instrucao do IROM -- enquanto o chip
 * programa/apaga ele nao responde leitura, e o cache do S3 nao tem de
 * onde buscar.  O laco de espera do ROM roda da ROM (0x4000xxxx, mascara
 * de verdade), entao a unica condicao aqui e' nao deixar codigo nosso no
 * meio: os argumentos ficam na DRAM, `is_write_erase=1' faz o ROM
 * esperar o WIP, e a chamada roda com as interrupcoes mascaradas
 * (splhi/splx) -- nenhum ISR pode ser despachado nesse intervalo.
 *
 * (O caminho "registradores do SPI_MEM na mao" foi tentado primeiro
 * e nao escrevia no QEMU: o modelo do QEMU implementa o motor de
 * comandos do usuario, nao o bit dedicado flash_pp.  Ver
 * docs/port-plan.md §77.)
 *
 * Limite: TODA operacao de escrita/erase e' conferida contra a particao
 * `data'.  Os root FS e os kernels nao tem caminho de escrita aqui -- o
 * unico endereco que chega ao comando de flash e' flashwrbase + off, com
 * off dentro de flashwrlen.
 *
 * Diagnostico no boot: `flashwr: ...' com offset/tamanho da particao, o
 * JEDEC ID (RDID) e o status register (RDSR) lidos por comando.  O
 * autoteste (erase + PP + leitura de volta, SO' na `data') roda com
 * `make image FLASHWRTEST=1'.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	/* ROM: esp_rom_opiflash_exec_cmd (o mesmo endereco do psram.c) */
	ROM_OPIFLASH_EXEC_CMD	= 0x400008b8,

	/* modo de leitura do flash para os comandos (ESP_ROM_SPIFLASH_*) */
	MODE_SLOWRD	= 5,

	/* comandos SPI do NOR */
	CMD_WREN	= 0x06,
	CMD_PP		= 0x02,
	CMD_SE		= 0x20,
	CMD_RDSR	= 0x05,
	CMD_RDID	= 0x9f,
	CMD_READ	= 0x03,

	PAGESIZE	= 256,
	SECTORSIZE	= 4096,

	/* o data_buf do SPI_MEM e' de 64 bytes: um bloco por comando */
	MAXPROG		= 64,
};

extern ulong psram_romcall(void *fn, ulong *args, ulong *save);
extern int flashwr_safe(void *fn, ulong *args, ulong *save, void *dstack);

ulong	flashwrbase;		/* offset da particao `data' na flash */
ulong	flashwrlen;		/* tamanho da particao */
int	flashwrok;		/* 1 = janela mapeada e comandos ok */
ulong	flashwrid;		/* JEDEC ID lido por comando */
int	flashwrstatus = -1;	/* status register (RDSR), -1 = nao lido */

static int	flashwrerr;	/* primeiro erro (nao tenta de novo) */
static ulong	romargs[13], romsave[4];

/*
 * Incremented by the WIP poll in l.s when its 400000-RDSR cap expires
 * (marker `5' on the wire).  The poll runs with the caches suspended, so
 * it cannot print; flashcmd() turns the new count into one timeout line
 * after splx, with the command duration.  .bss is DRAM, which the poll can
 * touch (same reason flashio/safestack below live there).
 */
ulong	flashwipstall;
static ulong	flashwipseen;

/*
 * BUGFIX round 81 -- buffers da operacao de flash.
 *
 * Com os caches suspensos (ver flashwr_safe em l.s) o comando da ROM so'
 * pode ler/escrever DRAM: a pilha do kproc esta' na PSRAM e o data_buf do
 * SPI1 e' copiado pela ROM.  `flashio' e' o unico buffer que atravessa o
 * comando (64 B, o tamanho do data_buf); `safestack' e' a pilha de DRAM
 * usada no lugar da pilha do kproc.  Tudo em .bss = DRAM.
 */
static uchar	flashio[MAXPROG] __attribute__((aligned(4)));
static ulong	safestack[512] __attribute__((aligned(16)));
static uchar	flashprobe[64] __attribute__((aligned(4)));
static uchar	flashproberd[64] __attribute__((aligned(4)));

/*
 * 1 = print the one-byte markers of each command (the datafs debugging
 * of rounds 78-85: `w'/`p'/... here and `<123 64>' in flashwr_safe).  The region operations of ota.c turn them off: an
 * image is tens of thousands of commands.
 */
int	flashmarks = 1;		/* l.s reads it too (flashwr_safe) */

static int
flashmark(ulong cmd)
{
	switch(cmd){
	case CMD_WREN:	return 'w';
	case CMD_PP:	return 'p';
	case CMD_SE:	return 'e';
	case CMD_RDSR:	return 's';
	case CMD_RDID:	return 'i';
	case CMD_READ:	return 'r';
	default:	return '?';
	}
}

/*
 * Um comando de flash pela ROM.  Comprimentos em BITS, `wr' liga a
 * espera de "flash idle" do ROM (PP/SE/WREN).  Interrupcoes mascaradas
 * durante a chamada (splhi/splx): ver o comentario no topo.
 *
 * Round 81: escrita/erase (`wr') vai por `flashwr_safe', que suspende os
 * caches e troca para a pilha de DRAM; leitura/ID/status continua no
 * `psram_romcall' antigo.  A leitura e' curta e nunca foi o problema (o
 * replay do datafs ja' funcionava no silicio); o page program e' longo e
 * com o cache ligado a PSRAM (pilha do kproc) disputa o MSPI e trunca o
 * comando.  Marcador de 1 byte antes/depois (`w`/`W' para WREN, `p`/`P'
 * para PP, ...): o ultimo marcador em minuscula no log diz qual comando
 * nao voltou.
 */
static void
flashcmd(int mode, ulong cmd, int cmdlen, ulong addr, int addrlen,
	int dummy, void *mosi, int mosilen, void *miso, int misolen, int wr)
{
	int ps, mk;
	uvlong t0;

	romargs[0] = 1;			/* spi_num: SPI1 */
	romargs[1] = mode;
	romargs[2] = cmd;
	romargs[3] = cmdlen;
	romargs[4] = addr;
	romargs[5] = addrlen;
	romargs[6] = dummy;
	romargs[7] = (ulong)mosi;
	romargs[8] = mosilen;
	romargs[9] = (ulong)miso;
	romargs[10] = misolen;
	romargs[11] = 1<<0;		/* cs_mask: CS0 (o flash) */
	romargs[12] = wr;

	mk = flashmark(cmd);
	if(flashmarks)
		uartputc(mk);
	t0 = wr ? perfnowus() : 0;
	ps = splhi();
	if(wr)
		flashwr_safe((void*)ROM_OPIFLASH_EXEC_CMD, romargs, romsave,
			(void*)(((ulong)safestack + sizeof safestack) & ~15UL));
	else
		psram_romcall((void*)ROM_OPIFLASH_EXEC_CMD, romargs, romsave);
	splx(ps);
	/*
	 * A `5' from the WIP poll means the write/erase did not report idle
	 * within the ~0.5 s cap.  Log it now: the assembly path has no
	 * console.  The duration is the whole command (ROM + poll), which is
	 * the number the field needs to tell a slow erase from a stuck chip.
	 */
	if(wr && flashwipstall != flashwipseen){
		flashwipseen = flashwipstall;
		timeoutlog("flashwip", (ulong)(perfnowus() - t0), (int)flashwipstall);
	}
	if(flashmarks)
		uartputc(mk >= 'a' && mk <= 'z' ? mk - 32 : mk);
}

static ulong
flashrdid(void)
{
	uchar *id;

	id = flashio;			/* DRAM: a ROM escreve; leitura pelo caminho antigo */
	id[0] = id[1] = id[2] = 0;
	flashcmd(MODE_SLOWRD, CMD_RDID, 8, 0, 0, 0, nil, 0, id, 24, 0);
	return (ulong)id[0]<<16 | (ulong)id[1]<<8 | id[2];
}

static int
flashrdsr(void)
{
	uchar *st;

	st = flashio;
	st[0] = 0;
	flashcmd(MODE_SLOWRD, CMD_RDSR, 8, 0, 0, 0, nil, 0, st, 8, 0);
	return st[0];
}

/*
 * Init: acha a particao `data' na tabela (que o flashinit/rootfsinit ja'
 * mapeou em PARTWIN), confere a geometria e mapeia a janela.  Devolve 0
 * ou um codigo negativo; falha nao e' fatal (o /data so' nao existe).
 *
 *   -1  sem a janela da tabela de particoes (flashinit falhou)
 *   -2  nao ha particao `data'
 *   -3  geometria ruim (offset/tamanho fora do que o comando aceita)
 */
int
flashwrinit(void)
{
	ulong off, size, npg;
	int e;

	if(flashwrok)
		return 0;
	if(flashwrerr)
		return flashwrerr;
	if(!flashok){
		flashwrerr = -1;
		return -1;
	}
	e = flashpart("data", &off, &size);
	if(e != 0){
		flashwrerr = -2;
		print("flashwr: partition 'data' not found in the table: %d\n", e);
		return -2;
	}
	if(off % SECTORSIZE || size == 0 || off + size > 0x1000000){
		flashwrerr = -3;
		print("flashwr: partition 'data' at 0x%ux with %lud bytes: invalid geometry\n",
			off, size);
		return -3;
	}

	flashwrbase = off;
	flashwrlen = size;
	flashwrid = flashrdid();
	flashwrstatus = flashrdsr();
	flashwrok = 1;

	print("flashwr: partition 'data' at 0x%ux (%lud KB, %lud sectors of 4 KB)\n",
		off, size/1024, size/SECTORSIZE);
	print("flashwr: JEDEC id %06lux status 0x%02ux%s\n", flashwrid,
		flashwrstatus < 0 ? 0 : flashwrstatus,
		(flashwrstatus >= 0 && (flashwrstatus & 0x7c)) ?
		" (BP!=0: protected -- writes will fail)" : "");
	return 0;
}

/*
 * Region operations (OTA, round of 2026-12-16).  The same commands as the
 * `data' partition, on any region [base, base+len) of the flash: ota.c
 * writes the other A/B slot and the `otadata' sectors with them.  The
 * policy of WHICH region may be written lives in ota.c; here only the
 * hard limits: never below FLASHGUARD (second-stage bootloader and the
 * partition table), never above 16 MB, and every operation inside the
 * region it names.
 *
 * flashio/romargs are shared, so the operations are serialised by
 * flashlk (the datafs and an OTA write can run in two procs).  At boot,
 * before the first proc (up == nil), there is nobody to race with.
 */
enum {
	FLASHGUARD	= 0x9000,	/* bootloader (0x0) + partition table (0x8000) */
	FLASHTOP	= 0x1000000,	/* 24-bit addresses (16 MB) */
};

static QLock	flashlk;

static void
flashlock(int marks)
{
	if(up != nil)
		qlock(&flashlk);
	flashmarks = marks;
}

static void
flashunlock(void)
{
	flashmarks = 1;
	if(up != nil)
		qunlock(&flashlk);
}

/*
 * Hold the flash (1) and let it go (0): the power is about to be cut, and
 * no erase or program may be under way.  /data and the update survive a
 * cut at any point; this only spares them the recovery.
 */
void
flashquiet(int on)
{
	if(on)
		flashlock(1);
	else
		flashunlock();
}

static int
rgnok(ulong base, ulong len, ulong off, ulong n)
{
	if(base < FLASHGUARD || base >= FLASHTOP || len > FLASHTOP - base)
		return 0;
	if(off > len || n > len - off)
		return 0;
	return 1;
}

/*
 * Erase the sectors that cover [off, off+n) of the region.  `off' and `n'
 * are multiples of the 4 KB sector.
 */
static int
rgnerase(int marks, ulong base, ulong len, ulong off, ulong n)
{
	ulong a, st;
	int r, fault;

	if(n == 0 || !rgnok(base, len, off, n))
		return -1;
	if(base % SECTORSIZE || off % SECTORSIZE || n % SECTORSIZE)
		return -1;
	flashlock(marks);
	healthop("flash erase");
	r = 0;
	for(a = off; a < off+n; a += SECTORSIZE){
		fault = faultop(FaultErase, 0);
		if(fault == FaultErasefail){
			r = -1;
			break;
		}
		if(fault == FaultEraselost)
			continue;
		st = flashwipstall;
		flashcmd(MODE_SLOWRD, CMD_WREN, 8, 0, 0, 0, nil, 0, nil, 0, 1);
		flashcmd(MODE_SLOWRD, CMD_SE, 8, base + a, 24, 0,
			nil, 0, nil, 0, 1);
		if(flashwipstall == st)
			healthprogress();	/* a sector done, up to 0.4 s of it */
	}
	healthop(nil);
	flashunlock();
	return r;
}

/* FaultWritebit: the first bit to be programmed stays at 1 */
static void
losebit(uchar *p, ulong n)
{
	for(; n > 0; n--, p++)
		if(*p != 0xff){
			*p |= *p + 1;
			return;
		}
}

/*
 * Program n bytes at [off, off+n) of the region.  The bytes MUST be erased
 * (0xFF): page program only clears bits.  Chunks of up to 64 bytes (the
 * SPI_MEM data_buf) that never cross a 256-byte page.
 */
static int
rgnprog(int marks, ulong base, ulong len, ulong off, void *va, ulong n)
{
	uchar *p;
	ulong left, chunk, a;
	int r, fault;

	if(!rgnok(base, len, off, n))
		return -1;
	p = va;
	r = 0;
	flashlock(marks);
	while(n > 0){
		a = off & ~(PAGESIZE-1);
		left = PAGESIZE - (off - a);
		chunk = n < left ? n : left;
		if(chunk > MAXPROG)
			chunk = MAXPROG;

		/* o comando roda com o cache off: os dados tem que estar
		 * na DRAM (flashio), nao na pilha/PSRAM de quem chamou. */
		memset(flashio, 0xff, sizeof flashio);
		memmove(flashio, p, chunk);
		fault = faultop(FaultProg, 0);
		if(fault == FaultWritefail){
			r = -1;
			break;
		}
		if(fault == FaultWritebit)
			losebit(flashio, chunk);
		if(fault != FaultWritelost){
			flashcmd(MODE_SLOWRD, CMD_WREN, 8, 0, 0, 0, nil, 0, nil, 0, 1);
			flashcmd(MODE_SLOWRD, CMD_PP, 8, base + off, 24, 0,
				flashio, chunk*8, nil, 0, 1);
		}

		off += chunk;
		p += chunk;
		n -= chunk;
	}
	flashunlock();
	return r;
}

/*
 * Read n bytes at [off, off+n) of the region by command (0x03), 60 bytes
 * at a time: no cache in the path, so what comes back is what is in the
 * chip (see the comment at the top about the window and 0xFF).  The ROM
 * writes the MISO into flashio (DRAM) and the copy to `va' happens only
 * after the caches are back.
 */
static int
rgnread(int marks, ulong base, ulong len, ulong off, void *va, ulong n)
{
	uchar *p, chunk;
	int lead, r, fault;

	/* reading the table/bootloader is harmless: only the write guard */
	if(base >= FLASHTOP || len > FLASHTOP - base || off > len || n > len - off)
		return -1;
	/*
	 * 2026-12-16: on the silicon the FIRST byte of a READ comes back
	 * with a bit flipped now and then ('G' -> 'O', 'p' -> 't'), which
	 * made the datafs replay stop in the middle of the log and lose
	 * files and writes.  Each read now starts 4 bytes early and drops
	 * them, so the byte that can come back wrong is never used.
	 */
	p = va;
	r = 0;
	flashlock(marks);
	while(n > 0){
		fault = faultop(FaultRead, 0);
		if(fault == FaultReadfail){
			r = -1;
			break;
		}
		lead = base + off >= 4 ? 4 : base + off;
		chunk = n < MAXPROG-4 ? n : MAXPROG-4;
		memset(flashio, 0, sizeof flashio);
		flashcmd(MODE_SLOWRD, CMD_READ, 8, base + off - lead, 24, 0,
			nil, 0, flashio, (chunk+lead)*8, 0);
		if(fault == FaultReadbit)
			flashio[lead] ^= 1;
		memmove(p, flashio+lead, chunk);
		off += chunk;
		p += chunk;
		n -= chunk;
	}
	flashunlock();
	return r;
}

int
flashrgnerase(ulong base, ulong len, ulong off, ulong n)
{
	return rgnerase(0, base, len, off, n);
}

int
flashrgnprog(ulong base, ulong len, ulong off, void *va, ulong n)
{
	return rgnprog(0, base, len, off, va, n);
}

int
flashrgnread(ulong base, ulong len, ulong off, void *va, ulong n)
{
	return rgnread(0, base, len, off, va, n);
}

/*
 * The `data' partition (datafs): the same operations on its region.
 * `off' is the offset INSIDE the partition.  The mkflash.sh image already
 * comes with the partition at 0xFF (erased); erase is only needed to
 * reuse sectors (the datafs compaction does that).
 */
int
flashwrerase(ulong off, ulong n)
{
	if(!flashwrok)
		return -1;
	return rgnerase(1, flashwrbase, flashwrlen, off, n);
}

int
flashwrprog(ulong off, void *va, ulong n)
{
	if(!flashwrok)
		return -1;
	if(n == 0)
		return off <= flashwrlen ? 0 : -1;
	return rgnprog(1, flashwrbase, flashwrlen, off, va, n);
}

int
flashwrread(ulong off, void *va, ulong n)
{
	if(!flashwrok)
		return -1;
	return rgnread(1, flashwrbase, flashwrlen, off, va, n);
}

/*
 * Autoteste (make image FLASHWRTEST=1): apaga o setor 0 da particao,
 * programa a primeira pagina com um padrao, le' de volta (pela janela e
 * por comando 0x03), apaga de novo e confere que ficou 0xFF.  Escreve
 * SO' na `data'.  Devolve 0 ok.
 */
int
flashwrprobe(void)
{
	uchar *buf, *rd;
	int i, e;

	if(!flashwrok){
		print("flashwr: self-test skipped (partition unavailable)\n");
		return -1;
	}
	buf = flashprobe;
	rd = flashproberd;
	for(i = 0; i < sizeof flashprobe; i++)
		buf[i] = (uchar)(0x5a ^ i*7);

	if((e = flashwrerase(0, SECTORSIZE)) != 0){
		print("flashwr: test: erase of sector 0 failed (%d)\n", e);
		return e;
	}
	e = flashwrread(0, rd, sizeof flashproberd);
	for(i = 0; i < sizeof flashproberd && e == 0; i++)
		if(rd[i] != 0xff)
			e = -1;
	print("flashwr: test erase: %s (first byte 0x%02ux)\n",
		e ? "sector is NOT 0xff" : "ok, sector 0xff", rd[0]);

	if((e = flashwrprog(0, buf, sizeof flashprobe)) != 0){
		print("flashwr: test: page program failed (%d)\n", e);
		return e;
	}
	memset(rd, 0, sizeof flashproberd);
	flashwrread(0, rd, sizeof flashproberd);
	if(memcmp(buf, rd, sizeof flashprobe) != 0){
		print("flashwr: test READ MISMATCH: %02ux %02ux %02ux %02ux (expected 5a 5d 54 4f)\n",
			rd[0], rd[1], rd[2], rd[3]);
		e = -2;
	} else
		print("flashwr: test read-back ok (%d bytes match)\n",
			(int)sizeof flashprobe);

	if(flashwrerase(0, SECTORSIZE) != 0)
		print("flashwr: test: final erase FAILED\n");
	return e;
}
