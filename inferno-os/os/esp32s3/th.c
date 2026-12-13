/*
 * Temperatura/umidade do reTerminal Sticky: Sensirion SHT40 no barramento
 * dos sensores (SCL=GPIO0/SDA=GPIO1), endereco 0x44.
 *
 * Protocolo do SHT4x (datasheet Sensirion, "SHT4x datasheet" §4):
 *   - a medida dispara com um byte de comando (sem registrador):
 *       0xFD medida de alta precisao (T e RH), 0x94 soft reset;
 *   - o chip segura o barramento (clock stretching) ou, mais simpleS,
 *     espera-se 8,3 ms (maximo) e leem-se 6 bytes:
 *       T_msb T_lsb T_crc H_msb H_lsb H_crc
 *   - CRC-8 por palavra: polinomio 0x31, init 0xFF;
 *   - T  = -45 + 175 * rawT/65535      [C]
 *     RH =  -6 + 125 * rawH/65535      [%], preso em 0..100
 *
 * Sem float no kernel (nao ha' libgcc neste link), tudo em inteiros:
 * guardamos decimos de grau e decimos de % (t10 = -450 + 1750*rawT/65535,
 * que cabe em 32 bits porque 1750*65535 = 114,7 M).
 *
 * Sem ACK (QEMU) ou CRC errado, `thok=0`, o /dev/th responde "th
 * ausente" e o boot segue igual.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	THADDR		= 0x44,
	CMDHIGH		= 0xfd,		/* medida de alta precisao */
	CMDRESET	= 0x94,		/* soft reset */
	MEASMS		= 10,		/* 8,3 ms no datasheet; delay(10) sobra */
	NTRY		= 3,
	NRESET		= 2,
};

int	thok;

/* CRC-8 do SHT4x: poly 0x31, init 0xff, sobre 2 bytes */
static int
crc8(uchar *p, int n)
{
	int b, crc;

	crc = 0xff;
	while(n-- > 0){
		crc ^= *p++;
		for(b = 0; b < 8; b++)
			crc = (crc & 0x80) ? ((crc<<1) ^ 0x31) & 0xff : (crc<<1) & 0xff;
	}
	return crc;
}

/*
 * Uma medida.  Devolve 0 e os valores em decimos (t10 de grau C, h10 de
 * %), ou -1 em erro de I2C ou CRC.
 */
int
thread(int *t10, int *h10)
{
	uchar cmd, d[6];
	int t, h, r;

	cmd = CMDHIGH;
	if((r = i2cwrite(I2CSENS, THADDR, 0, 0, &cmd, 1)) < 0)
		return r;
	delay(MEASMS);
	if((r = i2cread(I2CSENS, THADDR, 0, 0, d, sizeof d)) < 0)
		return r;
	if(crc8(d, 2) != d[2] || crc8(d+3, 2) != d[5])
		return I2CDATA;
	t = (d[0]<<8) | d[1];
	h = (d[3]<<8) | d[4];
	*t10 = -450 + (1750*t)/65535;
	*h10 = -60 + (1250*h)/65535;
	if(*h10 < 0)
		*h10 = 0;
	if(*h10 > 1000)
		*h10 = 1000;
	return 0;
}

/*
 * Texto do /dev/th: "23.5 48.2\n" (temperatura em C e umidade em %,
 * uma casa decimal cada).  Devolve 0, ou -1 se a medida falhar.
 */
int
thstr(char *buf, int n)
{
	char *p, *e;
	int t10, h10, r;

	if((r = thread(&t10, &h10)) < 0)
		return r;
	e = buf + n;
	p = buf;
	if(t10 < 0){
		*p++ = '-';
		t10 = -t10;
	}
	p = seprint(p, e, "%d.%d ", t10/10, t10%10);
	p = seprint(p, e, "%d.%d\n", h10/10, h10%10);
	return 0;
}

/*
 * Chamado uma vez no boot: soft reset, espera e uma medida de prova.
 * Devolve 0 se o sensor respondeu com CRC valido.
 */
int
thinit(void)
{
	uchar cmd;
	char *sign;
	int i, t10, h10;

	thok = 0;
	for(i = 0; i < NRESET; i++){
		cmd = CMDRESET;
		if(i2cwrite(I2CSENS, THADDR, 0, 0, &cmd, 1) == 0)
			break;
		delay(2);
	}
	if(i == NRESET){
		print("th: SHT40 0x%.2ux sem ACK (segue sem temp/umid)\n", THADDR);
		return -1;
	}
	delay(MEASMS+MEASMS);		/* reset leva ~1 ms; sobra folga */
	for(i = 0; i < NTRY; i++){
		if(thread(&t10, &h10) == 0)
			break;
		delay(2);
	}
	if(i == NTRY){
		print("th: SHT40 0x%.2ux responde ao reset mas a medida falhou (CRC/I2C)\n", THADDR);
		return -1;
	}
	thok = 1;
	sign = "";
	if(t10 < 0){
		sign = "-";
		t10 = -t10;
	}
	print("th: SHT40 0x%.2ux, %s%d.%dC %d.%d%%\n", THADDR, sign, t10/10, t10%10, h10/10, h10%10);
	return 0;
}
