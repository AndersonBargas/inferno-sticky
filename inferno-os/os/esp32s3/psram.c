/*
 * PSRAM octal (8 MB) do ESP32-S3: inicializacao e mapeamento no cache.
 *
 * O bootloader da IDF NAO inicializa a PSRAM (a IDF faz isso no app,
 * esp_psram_impl_enable()).  Este arquivo porta o minimo necessario:
 *
 *   1. pinos: o bootloader so' configura os pinos do flash (CS0, CLK,
 *      D0-D3).  CS1 (GPIO26) e D4-D7 (GPIO33-36) ficam por nossa conta;
 *      usamos a propria funcao da ROM (esp_rom_opiflash_pin_config), que
 *      programa os 11 pinos do barramento OPI a partir do efuse -- e' o
 *      que a IDF faz em esp_mspi_pin_init();
 *   2. CS1/timing de CS, ECC desligado;
 *   3. **fase lenta**: baixar o SPI1 (comandos) para 20 MHz antes de
 *      falar com a PSRAM.  E' o que a IDF faz em
 *      mspi_timing_enter_low_speed_early() e a diferenca que faltava no
 *      silicio: o barramento do bootloader esta' a 80 MHz com o
 *      din_mode/din_num zerado (flash em SLOW READ), e o primeiro
 *      comando OPI a 80 MHz amostra os dados da PSRAM fora da janela
 *      valida -- os tres registradores liam o MESMO lixo (0x2b);
 *   4. registradores de modo da PSRAM (MR0/MR8) via comandos OPI na
 *      SPI1, com esp_rom_opiflash_exec_cmd();
 *   5. fases do cache (SPI0) para leitura/escrita na PSRAM, a 40 MHz;
 *   6. MMU do cache: 128 paginas de 64 KB em 0x3C800000-0x3D000000
 *      (fora da pagina de DROM do app em 0x3C400000);
 *   7. teste de escrita/leitura *pelo cache*, que e' o caminho real.
 *
 * ABI: o kernel inteiro e' call0, mas as funcoes da ROM sao windowed
 * (entry/retw, argumentos em a2..a7 do quadro do chamado = a10..a15 do
 * chamador, e a1 = a9 do chamador).  Por isso a chamada passa por
 * psram_romcall (ver l.s), que monta a janela e usa callx8.  Foi assim
 * que o init do cache em _startup funcionou (docs/port-plan.md §46/§49).
 *
 * Clock: a PSRAM tem divisor proprio (SPI_MEM_SRAM_CLK_REG) para o
 * caminho do cache, mas os comandos de registrador vao pela SPI1 e usam
 * o divisor de *flash* do SPI1 (SPI_MEM_CLOCK_REG(1)) -- e' o que a IDF
 * faz em mspi_timing_psram_init().  O flash do cache (SPI0) continua a
 * 80 MHz: so' o divisor do SPI1 muda, e ele e' restaurado no fim.
 *
 * Se qualquer etapa falhar, psramok fica 0 e o kernel segue na DRAM
 * (main.c/conf.c/screen.c consultam psramok).
 *
 * Diagnostico: antes de cada etapa o estado dos registradores-chave vai
 * pelo UART (pstr/phex, porque print() ainda nao existe aqui).  As linhas
 * "psram: ..." saem antes do console do Inferno e sao a evidencia que
 * importa no silicio -- ver docs/port-plan.md §51.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	SPI0BASE	= 0x60003000,	/* MSPI: cache (flash+psram) */
	SPI1BASE	= 0x60002000,	/* MSPI: comandos (user) */
	MMUBASE		= 0x600C5000,	/* tabela MMU do cache */
	EXTMEMBASE	= 0x600C4000,	/* EXTMEM (ctrl dos caches) */
	SYSCONBASE	= 0x60026000,
	IOMUXBASE	= 0x60009000,

	/* offset dos registradores SPI_MEM (SPI0 e SPI1 tem o mesmo mapa) */
	R_CMD		= 0x00,
	R_ADDR		= 0x04,
	R_CTRL		= 0x08,
	R_CLOCK		= 0x14,
	R_USER		= 0x18,
	R_USER1		= 0x1C,
	R_USER2		= 0x20,
	R_MOSIDLEN	= 0x24,
	R_MISODLEN	= 0x28,
	R_MISC		= 0x34,
	R_CACHEFCTRL	= 0x3C,
	R_CACHESCTRL	= 0x40,
	R_SRAMCMD	= 0x44,
	R_SRAMDRDCMD	= 0x48,
	R_SRAMDWRCMD	= 0x4C,
	R_SRAMCLK	= 0x50,
	R_DINMODE	= 0xAC,		/* SPI_MEM_DIN_MODE: timing do flash */
	R_DINNUM	= 0xB0,		/* SPI_MEM_DIN_NUM */
	R_SMEMDINMODE	= 0xC0,		/* SPI_MEM_SPI_SMEM_DIN_MODE: da PSRAM */
	R_SMEMDINNUM	= 0xC4,		/* SPI_MEM_SPI_SMEM_DIN_NUM */
	R_SMEMAC	= 0xDC,
	R_DDR		= 0xE0,
	R_SMEMDDR	= 0xE4,
	R_CORECLKSEL	= 0xEC,
	R_DATE		= 0x3FC,

	/* SYSCON */
	R_ACE0ATTR	= 0x58,		/* SRAM_ACE0_ATTR */

	/* EXTMEM */
	R_DCACHECTRL1	= 0x04,		/* DCACHE_CTRL1: SHUT_COREx_BUS */

	/* IO_MUX: registrador do pad n = base + 4 + 4*n (igual a ROM) */
	IOMUXREG	= 4,
};

/* bits (soc/esp32s3/register/soc/spi_mem_reg.h, syscon_reg.h) */
enum {
	/* SPI_MEM_CLOCK: divisor do clock do flash */
	CLK_EQU_SYSCLK		= 1<<31,
	CLKCNT_N_S		= 16,
	CLKCNT_H_S		= 8,
	CLKCNT_L_S		= 0,
	/* SPI_MEM_SRAM_CLK: divisor do clock da PSRAM */
	SCLK_EQU_SYSCLK		= 1<<31,
	SCLKCNT_N_S		= 16,
	SCLKCNT_H_S		= 8,
	SCLKCNT_L_S		= 0,

	/* SPI_MEM_SPI_SMEM_AC: CS hold/setup da PSRAM */
	SMEM_CS_HOLD		= 1<<1,
	SMEM_CS_SETUP		= 1<<0,
	SMEM_CS_HOLD_TIME_S	= 7,
	SMEM_CS_SETUP_TIME_S	= 2,
	SMEM_CS_HOLD_DELAY_S	= 25,
	SMEM_CS_HOLD_DELAY_V	= 0x3f,
	SMEM_CS_HOLD_TIME_V	= 0x1f,
	SMEM_CS_SETUP_TIME_V	= 0x1f,

	/* SPI_MEM_DATE: drive do pino de clock */
	SPICLK_PAD_DRV_CTL_EN	= 1<<4,

	/* SPI_MEM_SPI_SMEM_DDR (SPI1): dummy variavel */
	SMEM_VAR_DUMMY		= 1<<1,
	SMEM_DDR_EN		= 1<<0,
	SMEM_DDR_WDAT_SWP	= 1<<3,
	SMEM_DDR_RDAT_SWP	= 1<<2,

	/* SPI_MEM_CACHE_SCTRL (SPI0, caminho do cache para a PSRAM) */
	CACHE_SRAM_USR_WCMD	= 1<<20,
	CACHE_SRAM_USR_WR_CMD_BITLEN_S = 28,
	CACHE_SRAM_USR_WR_CMD_BITLEN_V = 0xf,
	CACHE_SRAM_USR_WR_CMD_VALUE_S  = 0,
	CACHE_SRAM_USR_WR_CMD_VALUE_V  = 0xffff,
	CACHE_SRAM_USR_RCMD	= 1<<5,
	CACHE_SRAM_USR_RD_CMD_BITLEN_S = 28,
	CACHE_SRAM_USR_RD_CMD_BITLEN_V = 0xf,
	CACHE_SRAM_USR_RD_CMD_VALUE_S  = 0,
	CACHE_SRAM_USR_RD_CMD_VALUE_V  = 0xffff,
	SRAM_ADDR_BITLEN_S	= 14,
	SRAM_ADDR_BITLEN_V	= 0x3f,
	CACHE_USR_SCMD_4BYTE	= 1<<0,
	USR_RD_SRAM_DUMMY	= 1<<4,
	USR_WR_SRAM_DUMMY	= 1<<3,
	SRAM_RDUMMY_CYCLELEN_S	= 6,
	SRAM_RDUMMY_CYCLELEN_V	= 0x3f,
	SRAM_WDUMMY_CYCLELEN_S	= 22,
	SRAM_WDUMMY_CYCLELEN_V	= 0x3f,
	SRAM_OCT		= 1<<21,

	/* SPI_MEM_SRAM_CMD */
	SRAM_SDUMMY_OUT		= 1<<22,
	SRAM_SCMD_OCT		= 1<<21,
	SRAM_SADDR_OCT		= 1<<20,
	SRAM_SDOUT_OCT		= 1<<19,
	SRAM_SDIN_OCT		= 1<<18,

	/* SPI_MEM_DDR (SPI1): dummy variavel do flash */
	FMEM_VAR_DUMMY		= 1<<1,

	/* EXTMEM_DCACHE_CTRL1 */
	DCACHE_SHUT_CORE0_BUS	= 1<<0,
	DCACHE_SHUT_CORE1_BUS	= 1<<1,

	/* MMU: entrada = page[13:0] | invalid[14] | psram[15] */
	MMU_PSRAM		= 1<<15,
	MMU_INVALID		= 1<<14,
	MMU_VADDRMASK		= 0x1ffffff,

	/* comando OPI da PSRAM (esp_psram_impl_octal.c) */
	OPI_SYNC_READ		= 0x0000,
	OPI_SYNC_WRITE		= 0x8080,
	OPI_REG_READ		= 0x4040,
	OPI_REG_WRITE		= 0xc0c0,
	OCT_RD_CMD_BITLEN	= 16,
	OCT_WR_CMD_BITLEN	= 16,
	OCT_ADDR_BITLEN		= 32,
	OCT_RD_DUMMY		= 2*(10-1),
	OCT_RD_REG_DUMMY	= 2*(5-1),
	OCT_WR_DUMMY		= 2*(5-1),

	PSRAM_CS1_IO		= 26,
	PSRAM_CLK_IO		= 30,
	IOMUX_FUNC_SPICS1	= 0,
	IOMUX_FUNC_SPIIO4	= 4,	/* GPIO33..36 = D4..D7 */
	IOMUX_MCU_SEL_S		= 12,
	IOMUX_FUN_DRV_S		= 10,
	IOMUX_FUN_DRV_V		= 3,

	/* MR0/MR8 (modo) */
	MR0_LT_FIXED		= 1<<5,
	MR0_READ_LATENCY_2	= 2<<2,
	MR0_DRIVE_STR		= 0<<0,
	MR8_BURST_1024		= 3<<0,

	/* frequencias */
	PSRAM_MHZ		= 40,	/* clock do cache (IDF: sem tuning ate' 40) */
	PSRAM_INIT_MHZ		= 20,	/* fase de comandos (mspi low speed early) */
	CORECLK_80		= 0,
	CORECLK_120		= 1,
	CORECLK_160		= 2,
	CORECLK_240		= 3,

	/* enderecos das funcoes da ROM (esp32s3.rom.ld) */
	ROM_OPIFLASH_PIN_CONFIG	= 0x40000894,
	ROM_OPIFLASH_EXEC_CMD	= 0x400008b8,
	ROM_SPI_SET_DTR_SWAP	= 0x4000093c,
	ROM_EFUSE_GET_SPICONFIG	= 0x400426e8,
	ROM_EFUSE_GET_OPICONFIG	= 0x4004273c,
	ROM_CACHE_INVALDC	= 0x4004e514,	/* Cache_Invalidate_DCache_Items */
};

/* estado publico (main.c imprime e consulta) */
int	psramok;
ulong	psramsize;
char	*psramstatus = "nao inicializada";
char	*psramdetail = "";
int	psrammr0, psrammr1, psrammr2, psrammr8;
int	psramclkcore, psramclkflash, psramclkpsram, psramclkinit;
ulong	psrambadaddr, psrambadexp, psrambadgot;
int	psramnbad;

extern ulong psram_romcall(void *fn, ulong *args, ulong *save);

/*
 * Buffer de argumentos das chamadas a ROM.  A PSRAM e' inicializada uma
 * vez, antes de existir processo, entao nao ha reentrancia.
 */
static ulong	romargs[13];
static ulong	romsave[4];

static ulong
get(int spi, int off)
{
	return *(volatile ulong*)(((ulong)(spi ? SPI1BASE : SPI0BASE)) + off);
}

static void
put(int spi, int off, ulong v)
{
	*(volatile ulong*)(((ulong)(spi ? SPI1BASE : SPI0BASE)) + off) = v;
}

static void
setb(int spi, int off, ulong m)
{
	put(spi, off, get(spi, off) | m);
}

static void
clrb(int spi, int off, ulong m)
{
	put(spi, off, get(spi, off) & ~m);
}

/* r = (r & ~(mask<<shift)) | ((v & mask) << shift) */
static void
setfield(int spi, int off, int shift, ulong mask, ulong v)
{
	ulong r;

	r = get(spi, off);
	r = (r & ~(mask << shift)) | ((v & mask) << shift);
	put(spi, off, r);
}

/* ---- console cru: o print() ainda nao existe quando isto roda ---- */
static void
pstr(char *s)
{
	int n;

	for(n = 0; s[n] != 0; n++)
		;
	uartputs(s, n);
}

static void
phex(ulong v, int n)
{
	char b[9];
	int i;

	if(n > 8)
		n = 8;
	for(i = 0; i < n; i++){
		b[n-1-i] = "0123456789abcdef"[v & 0xf];
		v >>= 4;
	}
	uartputs(b, n);
}

typedef struct {
	char	*n;
	ulong	v;
} Rv;

static void
pdump(char *tag, Rv *r, int n)
{
	int i;

	pstr("psram: ");
	pstr(tag);
	for(i = 0; i < n; i++){
		pstr(" ");
		pstr(r[i].n);
		pstr("=");
		phex(r[i].v, 8);
	}
	pstr("\n");
}

/* estado do MSPI que o bootloader deixou / que fomos programando */
static void
dumpspi0(char *tag)
{
	Rv r[16];
	int n;

	n = 0;
	r[n].n = "clk";   r[n++].v = get(0, R_CLOCK);
	r[n].n = "sclk";  r[n++].v = get(0, R_SRAMCLK);
	r[n].n = "ctrl";  r[n++].v = get(0, R_CTRL);
	r[n].n = "misc";  r[n++].v = get(0, R_MISC);
	r[n].n = "ac";    r[n++].v = get(0, R_SMEMAC);
	r[n].n = "date";  r[n++].v = get(0, R_DATE);
	r[n].n = "scmd";  r[n++].v = get(0, R_SRAMCMD);
	r[n].n = "sctrl"; r[n++].v = get(0, R_CACHESCTRL);
	r[n].n = "ddr";   r[n++].v = get(0, R_DDR);
	r[n].n = "sddr";  r[n++].v = get(0, R_SMEMDDR);
	r[n].n = "clksel"; r[n++].v = get(0, R_CORECLKSEL);
	r[n].n = "dinm";  r[n++].v = get(0, R_DINMODE);
	r[n].n = "dinn";  r[n++].v = get(0, R_DINNUM);
	r[n].n = "sdinm"; r[n++].v = get(0, R_SMEMDINMODE);
	r[n].n = "sdinn"; r[n++].v = get(0, R_SMEMDINNUM);
	pdump(tag, r, n);
}

static void
dumpspi1(char *tag)
{
	Rv r[9];
	int n;

	n = 0;
	r[n].n = "clk";   r[n++].v = get(1, R_CLOCK);
	r[n].n = "ctrl";  r[n++].v = get(1, R_CTRL);
	r[n].n = "misc";  r[n++].v = get(1, R_MISC);
	r[n].n = "user";  r[n++].v = get(1, R_USER);
	r[n].n = "usr1";  r[n++].v = get(1, R_USER1);
	r[n].n = "usr2";  r[n++].v = get(1, R_USER2);
	r[n].n = "ddr";   r[n++].v = get(1, R_DDR);
	r[n].n = "dinm";  r[n++].v = get(1, R_DINMODE);
	r[n].n = "dinn";  r[n++].v = get(1, R_DINNUM);
	pdump(tag, r, n);
}

static ulong
iomux(int pin)
{
	return *(volatile ulong*)(IOMUXBASE + IOMUXREG + 4*pin);
}

static void
dumpsiomux(char *tag)
{
	Rv r[7];

	r[0].n = "cs1";  r[0].v = iomux(PSRAM_CS1_IO);
	r[1].n = "clk";  r[1].v = iomux(PSRAM_CLK_IO);
	r[2].n = "d4";   r[2].v = iomux(33);
	r[3].n = "d5";   r[3].v = iomux(34);
	r[4].n = "d6";   r[4].v = iomux(35);
	r[5].n = "d7";   r[5].v = iomux(36);
	r[6].n = "dqs";  r[6].v = iomux(37);
	pdump(tag, r, 7);
}

/*
 * Chama uma funcao da ROM (windowed ABI) com ate' 13 argumentos.
 * psram_romcall monta o quadro: 6 args em a10..a15 e os demais em
 * [a1+0..24] (a "pilha de saida" do chamador) -- ver l.s.  Devolve o a2
 * do chamado (o nosso a10 depois do retw).
 */
static ulong
romcall(ulong fn)
{
	return psram_romcall((void*)fn, romargs, romsave);
}

/*
 * esp_rom_opiflash_exec_cmd(1, OPI_DTR, cmd, cmdlen, addr, addrlen,
 *                           dummy, mosi, mosilen, miso, misolen, cs, 0)
 */
static void
opiflashcmd(ulong cmd, int cmdlen, ulong addr, int addrlen, int dummy,
	uchar *mosi, int mosilen, uchar *miso, int misolen)
{
	romargs[0] = 1;			/* spi_num: SPI1 */
	romargs[1] = 7;			/* ESP_ROM_SPIFLASH_OPI_DTR_MODE */
	romargs[2] = cmd;
	romargs[3] = cmdlen;
	romargs[4] = addr;
	romargs[5] = addrlen;
	romargs[6] = dummy;
	romargs[7] = (ulong)mosi;
	romargs[8] = mosilen;
	romargs[9] = (ulong)miso;
	romargs[10] = misolen;
	romargs[11] = 1<<1;		/* cs_mask: CS1 (a PSRAM) */
	romargs[12] = 0;
	romcall(ROM_OPIFLASH_EXEC_CMD);
}

/* Le `nbits` bits (via SPI1) do registrador `addr` da PSRAM. */
static void
psramregread(ulong addr, int nbits, uchar *buf)
{
	memset(buf, 0, (nbits + 7)/8);
	opiflashcmd(OPI_REG_READ, OCT_RD_CMD_BITLEN, addr, OCT_ADDR_BITLEN,
		OCT_RD_REG_DUMMY, nil, 0, buf, nbits);
}

static void
psramregwrite(ulong addr, int nbits, uchar *buf)
{
	opiflashcmd(OPI_REG_WRITE, OCT_WR_CMD_BITLEN, addr, OCT_ADDR_BITLEN,
		0, buf, nbits, nil, 0);
}

/* clock do MSPI (compartilhado por flash e PSRAM) em MHz */
static int
coreclkmhz(void)
{
	switch(get(0, R_CORECLKSEL) & 3){
	case CORECLK_80:	return 80;
	case CORECLK_120:	return 120;
	case CORECLK_160:	return 160;
	default:		return 240;
	}
}

/* MHz de um clock com divisor no formato CLKCNT/SCLKCNT */
static int
divmhz(int core, ulong r, ulong equ)
{
	int n;

	if(r & equ)
		return core;
	n = ((r >> CLKCNT_N_S) & 0xff) + 1;
	if(n <= 0)
		return 0;
	return core / n;
}

/* Programa um divisor (CLOCK ou SRAM_CLK) a partir de MHz. */
static void
setdivclk(int spi, int off, ulong equ, int mhz)
{
	int core, div;
	ulong v;

	core = coreclkmhz();
	if(mhz <= 0)
		return;
	div = core / mhz;
	if(div < 1)
		div = 1;
	if(div == 1)
		v = equ;
	else
		v = ((ulong)(div-1) << CLKCNT_N_S) |
		    ((ulong)(div/2 - 1) << CLKCNT_H_S) |
		    ((ulong)(div-1) << CLKCNT_L_S);
	put(spi, off, v);
}

/* clock da PSRAM no caminho do cache (SPI0, registrador proprio) */
static void
setpsramclk(int mhz)
{
	setdivclk(0, R_SRAMCLK, SCLK_EQU_SYSCLK, mhz);
}

/*
 * Clock do flash do SPI1 (o que os comandos de registrador da PSRAM
 * usam -- ver mspi_timing_psram_init na IDF).  O SPI0/flash do cache
 * tem registrador proprio e nao e' tocado.
 */
static void
setspi1clk(int mhz)
{
	setdivclk(1, R_CLOCK, CLK_EQU_SYSCLK, mhz);
}

/*
 * (1) pinos do barramento OPI.  O bootloader nao conhece a PSRAM, entao
 * CS1 e D4-D7 nao foram configurados.  esp_rom_opiflash_pin_config()
 * programa os 11 pinos do barramento OPI (CLK, CS0, D0-D3, HD, WP, D4-D7,
 * DQS) a partir do efuse -- e' o que a IDF faz em esp_mspi_pin_init().
 */
static void
initpins(void)
{
	int pin;

	romargs[0] = 0;
	romcall(ROM_OPIFLASH_PIN_CONFIG);

	/* CS1 (GPIO26): funcao SPICS1 + drive 3 (a ROM nao mexe no CS1;
	 * s_init_psram_pins da IDF faz exatamente isto) */
	{
		volatile ulong *r = (volatile ulong*)(IOMUXBASE + IOMUXREG +
					4*PSRAM_CS1_IO);
		ulong v = *r;

		v = (v & ~(7UL << IOMUX_MCU_SEL_S)) |
		    ((ulong)IOMUX_FUNC_SPICS1 << IOMUX_MCU_SEL_S);
		v = (v & ~((ulong)IOMUX_FUN_DRV_V << IOMUX_FUN_DRV_S)) |
		    (3UL << IOMUX_FUN_DRV_S);
		*r = v;
	}

	/* D4..D7 = GPIO33..36 -> funcao SPIIO4..7 (a tabela default da ROM
	 * tambem usa 4; reescrever e' inofensivo e cobre o caso efuse) */
	for(pin = 33; pin <= 36; pin++){
		volatile ulong *r = (volatile ulong*)(IOMUXBASE + IOMUXREG +
						4*pin);
		ulong v = *r;

		v = (v & ~(7UL << IOMUX_MCU_SEL_S)) |
		    ((ulong)IOMUX_FUNC_SPIIO4 << IOMUX_MCU_SEL_S);
		*r = v;
	}

	/* drive do pino de clock vindo do MSPI (nao do IO_MUX) */
	setb(0, R_DATE, SPICLK_PAD_DRV_CTL_EN);
	setfield(0, R_DATE, 0, 3, 3);		/* SPI_SMEM_SPICLK_FUN_DRV */
}

/* (2) CS1: hold/setup do CS, ECC desligado. */
static void
initcs(void)
{
	ulong r;

	r = get(0, R_SMEMAC);
	r |= SMEM_CS_HOLD | SMEM_CS_SETUP;
	r = (r & ~(SMEM_CS_HOLD_TIME_V << SMEM_CS_HOLD_TIME_S)) |
	    (3UL << SMEM_CS_HOLD_TIME_S);
	r = (r & ~(SMEM_CS_SETUP_TIME_V << SMEM_CS_SETUP_TIME_S)) |
	    (3UL << SMEM_CS_SETUP_TIME_S);
	r = (r & ~(SMEM_CS_HOLD_DELAY_V << SMEM_CS_HOLD_DELAY_S)) |
	    (2UL << SMEM_CS_HOLD_DELAY_S);
	put(0, R_SMEMAC, r);

	/* ECC da PSRAM desligado (bit 8 de SYSCON_SRAM_ACE0_ATTR) */
	*(volatile ulong*)(SYSCONBASE + R_ACE0ATTR) &= ~(1UL<<8);
}

static int
vendorok(int mr1)
{
	int v;

	v = mr1 & 0x1f;
	return v == 0x0d || v == 0x1a;
}

/*
 * (3) fase lenta + primeiro contato: le' MR0/MR1 e MR2/MR3 no clock `mhz`
 * do SPI1 (e no divisor da PSRAM, caso o hardware use o SRAM_CLK no CS1).
 * Duas leituras de MR0 seguidas: se diferirem, o barramento esta'
 * instavel e nao e' so' questao de latencia.
 *
 * Criterio de "o chip respondeu": vendor id 0x0d (AP) ou 0x1a (UnilC),
 * como na IDF; se o vendor for outro mas MR1 e MR2 tiverem cara de
 * registrador (nem 0x00 nem 0xff, densidade != 0), seguimos assim mesmo
 * -- a IDF so' avisa nesse caso, e o teste do cache e' quem decide.
 */
static int
psramprobe(int mhz, char *tag)
{
	uchar mr[2], mr2[2], mr0b[2];
	int ok;

	setspi1clk(mhz);
	setpsramclk(mhz);
	psramregread(0, 16, mr);
	psramregread(2, 16, mr2);
	psramregread(0, 16, mr0b);

	pstr("psram: ");
	pstr(tag);
	pstr(" spi1clk=");
	phex(mhz, 2);
	pstr(" sramclk=");
	phex(get(0, R_SRAMCLK), 8);
	pstr(" mr0=");
	phex(mr[0], 2);
	pstr(" mr1=");
	phex(mr[1], 2);
	pstr(" mr2=");
	phex(mr2[0], 2);
	pstr(" mr0b=");
	phex(mr0b[0], 2);
	pstr("\n");

	psrammr0 = mr[0];
	psrammr1 = mr[1];
	psrammr2 = mr2[0];

	ok = vendorok(mr[1]);
	if(!ok && mr[1] != 0x00 && mr[1] != 0xff && (mr2[0] & 0x07) != 0){
		ok = 1;
		pstr("psram: vendor ");
		phex(mr[1] & 0x1f, 2);
		pstr(" desconhecido, seguindo (a IDF so' avisa)\n");
	}
	return ok;
}

/* (4) registradores de modo: MR0 (latencia fixa/10 ciclos/drive 0) e MR8. */
static int
initmodereg(void)
{
	uchar mr[2], mr8;
	int mr0read;

	/* MR0: mesma mascara da IDF (lt=1, read_latency=2, drive=0) */
	psramregread(0, 16, mr);
	mr[0] = (mr[0] & ~(0x03 | (0x07<<2) | (1<<5))) |
		MR0_DRIVE_STR | MR0_READ_LATENCY_2 | MR0_LT_FIXED;
	psramregwrite(0, 16, mr);

	/* MR8: burst de 1024 B.  A IDF (sem ECC) nao escreve este registrador;
	 * escrevemos apenas quando o valor lido nao e' sao -- o chip NAO perde
	 * os mode registers num reset do SoC, entao uma PSRAM que ficou
	 * energizada com MR8 estragado por um build anterior (o nosso gravava
	 * MR8 a partir de leitura invalida) continuaria errada. */
	psramregread(8, 8, &mr8);
	if((mr8 & ~0x0f) != 0 || (mr8 & 0x03) == 0){
		mr8 = MR8_BURST_1024 | (1<<2);	/* bl=3, bt=1 (1K hybrid wrap) */
		psramregwrite(8, 8, &mr8);
		psramregread(8, 8, &mr8);
	}
	psrammr8 = mr8;

	/* le' de volta para conferir/registrar */
	psramregread(0, 16, mr);
	psrammr0 = mr[0];
	psrammr1 = mr[1];
	mr0read = mr[0];
	psramregread(2, 16, mr);
	psrammr2 = mr[0];
	psramregread(8, 8, &mr8);
	psrammr8 = mr8;

	pstr("psram: mr0 readback=");
	phex(mr0read, 2);
	pstr(mr0read == (MR0_DRIVE_STR | MR0_READ_LATENCY_2 | MR0_LT_FIXED) ?
		" ok\n" : " (escrita nao pegou)\n");

	/* vendor id 0xd (AP) ou 0x1a (UnilC) = chip respondeu */
	if(!vendorok(psrammr1))
		return -1;
	if((psrammr2 & 0x07) == 0)
		return -1;
	return 0;
}

/*
 * (5) caminho de dados: escrita/leitura sincrona de 32 bits no inicio da
 * PSRAM (s_check_psram_connected da IDF).  Informativo: o teste do cache
 * e' o juiz, mas no silicio esta linha diz se o chip responde antes de
 * mapear o cache (e o QEMU da Espressif tambem modela este caminho).
 */
static void
synccheck(void)
{
	uint ref, got;

	ref = 0x5a6b7c8d;
	got = 0;
	opiflashcmd(OPI_SYNC_WRITE, OCT_WR_CMD_BITLEN, 0, OCT_ADDR_BITLEN,
		OCT_WR_DUMMY, (uchar*)&ref, 32, nil, 0);
	opiflashcmd(OPI_SYNC_READ, OCT_RD_CMD_BITLEN, 0, OCT_ADDR_BITLEN,
		OCT_RD_DUMMY, nil, 0, (uchar*)&got, 32);

	pstr("psram: sync w=");
	phex(ref, 8);
	pstr(" r=");
	phex(got, 8);
	pstr(got == ref ? " ok\n" : " FALHOU\n");
}

/*
 * (6) fases do cache (SPI0) para acessar a PSRAM.  Equivale a
 * s_config_psram_spi_phases() da IDF: comando/endereco/dummy de leitura
 * e escrita em modo octal DDR.
 */
static void
initcachephases(void)
{
	ulong r;

	/* escrita: comando OPI_SYNC_WRITE (16 bits) */
	setb(0, R_CACHESCTRL, CACHE_SRAM_USR_WCMD);
	setfield(0, R_SRAMDWRCMD, CACHE_SRAM_USR_WR_CMD_BITLEN_S,
		CACHE_SRAM_USR_WR_CMD_BITLEN_V, OCT_WR_CMD_BITLEN - 1);
	setfield(0, R_SRAMDWRCMD, CACHE_SRAM_USR_WR_CMD_VALUE_S,
		CACHE_SRAM_USR_WR_CMD_VALUE_V, OPI_SYNC_WRITE);

	/* leitura: comando OPI_SYNC_READ (16 bits) */
	setb(0, R_CACHESCTRL, CACHE_SRAM_USR_RCMD);
	setfield(0, R_SRAMDRDCMD, CACHE_SRAM_USR_RD_CMD_BITLEN_S,
		CACHE_SRAM_USR_RD_CMD_BITLEN_V, OCT_RD_CMD_BITLEN - 1);
	setfield(0, R_SRAMDRDCMD, CACHE_SRAM_USR_RD_CMD_VALUE_S,
		CACHE_SRAM_USR_RD_CMD_VALUE_V, OPI_SYNC_READ);

	/* endereco de 32 bits */
	setfield(0, R_CACHESCTRL, SRAM_ADDR_BITLEN_S, SRAM_ADDR_BITLEN_V,
		OCT_ADDR_BITLEN - 1);
	setb(0, R_CACHESCTRL, CACHE_USR_SCMD_4BYTE);

	/* dummy de leitura/escrita + dummy variavel */
	setb(0, R_CACHESCTRL, USR_RD_SRAM_DUMMY | USR_WR_SRAM_DUMMY);
	setfield(0, R_CACHESCTRL, SRAM_RDUMMY_CYCLELEN_S,
		SRAM_RDUMMY_CYCLELEN_V, OCT_RD_DUMMY - 1);
	setb(0, R_SMEMDDR, SMEM_VAR_DUMMY);
	setfield(0, R_CACHESCTRL, SRAM_WDUMMY_CYCLELEN_S,
		SRAM_WDUMMY_CYCLELEN_V, OCT_WR_DUMMY - 1);

	/* DDR sem troca de bytes */
	clrb(0, R_SMEMDDR, SMEM_DDR_WDAT_SWP | SMEM_DDR_RDAT_SWP);
	setb(0, R_SMEMDDR, SMEM_DDR_EN);

	/* todas as fases em octal */
	r = get(0, R_SRAMCMD);
	r |= SRAM_SDUMMY_OUT | SRAM_SCMD_OCT | SRAM_SADDR_OCT |
	     SRAM_SDOUT_OCT | SRAM_SDIN_OCT;
	put(0, R_SRAMCMD, r);
	setb(0, R_CACHESCTRL, SRAM_OCT);
}

/* (7) mapeia a janela toda (128 paginas de 64 KB) na MMU do cache. */
static void
mmumap(void)
{
	volatile ulong *mmu;
	ulong entry;
	int i, n;

	mmu = (volatile ulong*)MMUBASE;
	entry = (PSRAM_MAP_BASE & MMU_VADDRMASK) >> 16;
	n = PSRAM_MAP_SIZE / 65536;
	for(i = 0; i < n; i++)
		mmu[entry + i] = (ulong)i | MMU_PSRAM;
}

static void
mmuunmap(void)
{
	volatile ulong *mmu;
	ulong entry;
	int i, n;

	mmu = (volatile ulong*)MMUBASE;
	entry = (PSRAM_MAP_BASE & MMU_VADDRMASK) >> 16;
	n = PSRAM_MAP_SIZE / 65536;
	for(i = 0; i < n; i++)
		mmu[entry + i] = MMU_INVALID;
}

/*
 * Invalida o D-cache numa faixa (linhas de 32 B).  A ROM conta ITENS de
 * 32 bytes, nao bytes.  Usado (a) entre duas tentativas do teste da
 * PSRAM e (b) pela janela do root FS (flash.c), para nao deixar linha
 * valida de outro mapeamento no vaddr recem-mapeado.
 */
void
cacheinvalidate(ulong addr, ulong nbytes)
{
	romargs[0] = addr;
	romargs[1] = (nbytes + 31)/32;
	romargs[2] = 0;
	psram_romcall((void*)ROM_CACHE_INVALDC, romargs, romsave);
}

static void
cacheinval(void)
{
	cacheinvalidate(PSRAM_MAP_BASE, PSRAM_MAP_SIZE);
}

/*
 * (8) teste real: escreve e le' de volta cada pagina pelo cache.  Usa
 * 4 KB por pagina (mais que os 32 KB do D-cache no total, entao boa parte
 * das leituras vem mesmo da PSRAM).
 */
static int
psramtest(void)
{
	volatile ulong *p;
	ulong v;
	int i, j, n;

	n = 0;
	psrambadaddr = psrambadexp = psrambadgot = 0;

	for(i = 0; i < PSRAM_MAP_SIZE/65536; i++){
		p = (volatile ulong*)(PSRAM_MAP_BASE + i*65536);
		for(j = 0; j < 1024; j++){
			v = ((ulong)i << 24) ^ ((ulong)j * 0x9e3779b1UL) ^ 0xa5a5a5a5UL;
			p[j] = v;
		}
	}
	for(i = 0; i < PSRAM_MAP_SIZE/65536; i++){
		p = (volatile ulong*)(PSRAM_MAP_BASE + i*65536);
		for(j = 0; j < 1024; j++){
			v = ((ulong)i << 24) ^ ((ulong)j * 0x9e3779b1UL) ^ 0xa5a5a5a5UL;
			if(p[j] != v){
				if(n == 0){
					psrambadaddr = (ulong)&p[j];
					psrambadexp = v;
					psrambadgot = p[j];
				}
				n++;
			}
		}
	}
	psramnbad = n;
	return n ? -1 : 0;
}

/*
 * Ordem do init (a IDF faz o mesmo em esp_psram_impl_enable):
 *
 *   a pinos   b CS/ECC   c dummy variavel + dtr swap
 *   d fase lenta (20 MHz) e MR0/MR8   f caminho de dados
 *   g fases do cache     h MMU + teste
 */
int
psraminit(void)
{
	static int cand[] = { PSRAM_INIT_MHZ, 10, 5, PSRAM_MHZ, 0 };
	static char *candtag[] = { "probe20", "probe10", "probe5", "probe40" };
	ulong s0sclk, s1clk;
	int i, clk, ok, cacheclk;

	psramok = 0;
	psramsize = 0;
	psramnbad = 0;
	psramstatus = "falhou";
	psramdetail = "";
	psrammr0 = psrammr1 = psrammr2 = psrammr8 = 0;
	psramclkinit = 0;

	psramclkcore = coreclkmhz();
	psramclkflash = divmhz(psramclkcore, get(0, R_CLOCK), CLK_EQU_SYSCLK);
	psramclkpsram = divmhz(psramclkcore, get(0, R_SRAMCLK), SCLK_EQU_SYSCLK);
	s0sclk = get(0, R_SRAMCLK);
	s1clk = get(1, R_CLOCK);

	/* 0. o que o bootloader deixou (diagnostico) */
	pstr("\n");
	dumpspi0("boot0");
	dumpspi1("boot1");
	dumpsiomux("bootio");
	romargs[0] = 0;
	pstr("psram: efuse spiconfig=");
	phex(romcall(ROM_EFUSE_GET_SPICONFIG), 8);
	romargs[0] = 0;
	pstr(" opiconfig=");
	phex(romcall(ROM_EFUSE_GET_OPICONFIG), 8);
	pstr("\n");

	/* 1. pinos */
	uartputc('a');
	initpins();
	dumpsiomux("iomux");

	/* 2. CS1/ECC */
	uartputc('b');
	initcs();

	/* 3. dummy variavel + dtr swap (mesma ordem da IDF) */
	uartputc('c');
	setb(0, R_SMEMDDR, SMEM_VAR_DUMMY);
	setb(1, R_DDR, FMEM_VAR_DUMMY);
	romargs[0] = 1;
	romargs[1] = 0;
	romargs[2] = 0;
	romcall(ROM_SPI_SET_DTR_SWAP);

	/* 4. primeiro contato na fase lenta: e' aqui que o silicio falhava
	 * a 80 MHz (leitura dos MRs fora da janela valida).  Tentamos 20
	 * (o valor da IDF), depois 10/5 (caso o atraso seja grande) e 40. */
	uartputc('d');
	ok = 0;
	clk = 0;
	for(i = 0; cand[i] > 0; i++){
		if(psramprobe(cand[i], candtag[i])){
			ok = 1;
			clk = cand[i];
			break;
		}
	}
	if(!ok){
		psramdetail = "sem resposta nos registradores de modo";
		put(1, R_CLOCK, s1clk);
		put(0, R_SRAMCLK, s0sclk);
		dumpsiomux("failio");
		dumpspi1("fail1");
		if(get(1, R_DINMODE) != 0 || get(1, R_DINNUM) != 0)
			pstr("psram: ATENCAO din_mode/num != 0 no SPI1: a IDF zera\n"
			     "       isso na fase lenta, mas so' da' para fazer da\n"
			     "       IRAM com o cache desligado (ver port-plan 51.3)\n");
		return -1;
	}

	/* 5. registradores de modo no clock que respondeu */
	uartputc('e');
	if(initmodereg() != 0){
		psramdetail = "MR0/MR8 nao aceitos";
		put(1, R_CLOCK, s1clk);
		put(0, R_SRAMCLK, s0sclk);
		return -1;
	}

	/* 6. caminho de dados (informativo; o teste do cache e' o juiz) */
	uartputc('f');
	synccheck();

	/* 7. comandos prontos: o divisor do flash do SPI1 volta ao que o
	 * bootloader deixou (nao usamos mais a SPI1 para a PSRAM). */
	put(1, R_CLOCK, s1clk);
	psramclkinit = clk;
	dumpspi0("cfg0");
	dumpspi1("cfg1");

	/* 8. fases do cache */
	uartputc('g');
	initcachephases();
	*(volatile ulong*)(EXTMEMBASE + R_DCACHECTRL1) &=
		~(DCACHE_SHUT_CORE0_BUS | DCACHE_SHUT_CORE1_BUS);

	/* 9. MMU + teste pelo cache.  Tenta 40 MHz (o valor da IDF) e, se
	 * o teste falhar, repete no clock em que os comandos funcionaram
	 * -- invalidando o D-cache antes, senao as linhas sujas da primeira
	 * tentativa fariam o segundo teste passar sem tocar na PSRAM. */
	uartputc('h');
	cacheinval();		/* teste de fumaca da chamada ROM + cache limpo */
	cacheclk = PSRAM_MHZ;
	for(;;){
		setpsramclk(cacheclk);
		psramclkpsram = cacheclk;
		mmumap();
		if(psramtest() == 0)
			break;
		pstr("psram: teste do cache a ");
		phex(cacheclk, 2);
		pstr(" MHz falhou: nbad=");
		phex(psramnbad, 8);
		pstr(" 1o=");
		phex(psrambadaddr, 8);
		pstr(" exp=");
		phex(psrambadexp, 8);
		pstr(" got=");
		phex(psrambadgot, 8);
		pstr("\n");
		mmuunmap();
		if(cacheclk <= clk){
			psramdetail = "teste de escrita/leitura falhou";
			psramstatus = "falhou";
			return -1;
		}
		cacheinval();
		cacheclk = clk;
	}
	psramnbad = 0;

	uartputc('i');
	psramok = 1;
	psramsize = PSRAM_MAP_SIZE;
	psramstatus = "ok";
	psramdetail = "8 MB mapeados em 0x3C800000";
	return 0;
}
