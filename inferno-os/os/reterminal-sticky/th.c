/*
 * Temperature/humidity on the Seeed reTerminal Sticky: Sensirion SHT40 on
 * the sensor bus (SCL=GPIO0/SDA=GPIO1), address 0x44.
 *
 * SHT4x protocol (Sensirion datasheet, "SHT4x datasheet" §4):
 *   - a measurement starts with a command byte (no register):
 *       0xFD high-precision measurement (T and RH), 0x94 soft reset;
 *   - the chip stretches the clock or, more simply, we wait 8.3 ms
 *     (worst case) and read 6 bytes:
 *       T_msb T_lsb T_crc H_msb H_lsb H_crc
 *   - CRC-8 per word: polynomial 0x31, init 0xFF;
 *   - T  = -45 + 175 * rawT/65535      [C]
 *     RH =  -6 + 125 * rawH/65535      [%], clamped to 0..100
 *
 * No floating point in the kernel (there is no libgcc in this link), so
 * everything is integer: we keep tenths of a degree and tenths of a %:
 * (t10 = -450 + 1750*rawT/65535, which fits in 32 bits because
 * 1750*65535 = 114.7 M).
 *
 * With no ACK (QEMU) or a bad CRC, `thok=0`, /dev/th answers "th ausente"
 * and the boot continues as usual.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	THADDR		= 0x44,
	CMDHIGH		= 0xfd,		/* high-precision measurement */
	CMDRESET	= 0x94,		/* soft reset */
	MEASMS		= 10,		/* 8.3 ms per the datasheet; delay(10) leaves slack */
	NTRY		= 3,
	NRESET		= 2,
};

int	thok;

/* CRC-8 of the SHT4x: poly 0x31, init 0xff, over 2 bytes */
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
 * One measurement.  Returns 0 and the values in tenths (t10 in tenths of
 * a degree C, h10 in tenths of %), or -1 on an I2C or CRC error.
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
 * Text of /dev/th: "23.5 48.2\n" (temperature in C and humidity in %,
 * one decimal place each).  Returns 0, or -1 if the measurement fails.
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
 * Called once at boot: soft reset, wait and a test measurement.
 * Returns 0 if the sensor answered with a valid CRC.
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
		print("th: SHT40 0x%.2ux no ACK (going on without temp/humidity)\n", THADDR);
		return -1;
	}
	delay(MEASMS+MEASMS);		/* reset takes ~1 ms; this leaves margin */
	for(i = 0; i < NTRY; i++){
		if(thread(&t10, &h10) == 0)
			break;
		delay(2);
	}
	if(i == NTRY){
		print("th: SHT40 0x%.2ux answers the reset but the measurement failed (CRC/I2C)\n", THADDR);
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
