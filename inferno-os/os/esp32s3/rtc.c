/*
 * RTC do reTerminal Sticky: NXP PCF8563 no barramento dos sensores
 * (SCL=GPIO0/SDA=GPIO1), endereco 0x51.
 *
 * Mapa de registradores (datasheet PCF8563):
 *
 *   0x00  Control_status_1   TEST1(7) - STOP(5) TESTC(4) ...
 *   0x01  Control_status_2
 *   0x02  VL_seconds         bit7 VL = hora invalida (perda de tensao)
 *   0x03  minutes
 *   0x04  hours
 *   0x05  days
 *   0x06  weekdays
 *   0x07  months            bit7 C = century (convencao de software)
 *   0x08  years             00..99 em BCD
 *
 * O bit C e' so' um alternador na virada 99->00; a convencao que o
 * solar_os usa (e a que adotamos) e' C=0 => 20xx.  Ao ajustar a hora
 * gravamos C=0, entao a faixa util e' 2000..2099.
 *
 * O PCF8563 nao tem registrador de identidade: o probe e' o ACK em 0x51
 * mais os campos BCD fazerem sentido.  ACK sem BCD valido (VL=1, backup
 * perdido) continua sendo "o chip esta' la'": `rtcok=1`, o log avisa e
 * cabe ao usuario ajustar a hora com
 *
 *     echo 2026-11-28 15:00:00 > /dev/rtc
 *
 * Sem ACK (QEMU nao emula o chip, ou a placa sem a pilula de backup)
 * `rtcok=0`, o /dev/rtc responde "rtc ausente" e o boot segue igual.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	RTCADDR		= 0x51,
	REGCTL1		= 0x00,
	REGSEC		= 0x02,
	REGSTART	= 0x02,		/* primeiro registrador do calendario */
	NREG		= 7,		/* sec, min, hora, dia, semana, mes, ano */
	REGYEAR		= 0x08,

	CTL1TEST1	= 0x80,
	CTL1STOP	= 0x20,
	CTL1TESTC	= 0x10,

	SECVL		= 0x80,
	MONC		= 0x80,

	NTRY		= 3,		/* tentativas de probe (ruido no barramento) */
};

int	rtcok;			/* chip respondeu no boot */

static int
bcd2bin(int v)
{
	return (v>>4)*10 + (v & 0x0f);
}

static int
bin2bcd(int v)
{
	return (v/10)*16 + v%10;
}

static int
validbcd(int v)
{
	return (v>>4) <= 9 && (v & 0x0f) <= 9;
}

/*
 * Dias por mes; ano bissexto pela regra gregoriana completa (o seculo
 * importa em 2100, mas a conta e' a mesma).
 */
static int
daysin(int y, int m)
{
	static int d[] = {31,28,31,30,31,30,31,31,30,31,30,31};

	if(m < 1 || m > 12)
		return 0;
	if(m == 2 && (y%4 == 0 && (y%100 != 0 || y%400 == 0)))
		return 29;
	return d[m-1];
}

/* dia da semana 0=domingo (Sakamoto); o PCF8563 so' guarda o numero */
static int
weekday(int y, int m, int d)
{
	static int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};

	if(m < 3)
		y -= 1;
	return (y + y/4 - y/100 + y/400 + t[m-1] + d) % 7;
}

/*
 * Le' o calendario.  Devolve 0 e os campos em decimal, ou -1 se o I2C
 * falhar ou o BCD nao fizer sentido (hora nunca ajustada).  `vl` recebe
 * o bit de "hora invalida" do registrador de segundos.
 */
int
rtcread(int *year, int *mon, int *day, int *hour, int *min, int *sec, int *vl)
{
	uchar d[NREG];
	int y, mo, dy, h, mi, s, r;

	if((r = i2cread(I2CSENS, RTCADDR, REGSTART, 1, d, sizeof d)) < 0)
		return r;
	if(!validbcd(d[0] & 0x7f) || !validbcd(d[1] & 0x7f) || !validbcd(d[2] & 0x3f)
	|| !validbcd(d[3] & 0x3f) || !validbcd(d[4] & 0x07) || !validbcd(d[5] & 0x1f)
	|| !validbcd(d[6]))
		return I2CDATA;
	s = bcd2bin(d[0] & 0x7f);
	mi = bcd2bin(d[1] & 0x7f);
	h = bcd2bin(d[2] & 0x3f);
	dy = bcd2bin(d[3] & 0x3f);
	mo = bcd2bin(d[5] & 0x1f);
	y = 2000 + bcd2bin(d[6]);
	if(s > 59 || mi > 59 || h > 23 || mo < 1 || mo > 12
	|| dy < 1 || dy > daysin(y, mo))
		return I2CDATA;
	if(year) *year = y;
	if(mon) *mon = mo;
	if(day) *day = dy;
	if(hour) *hour = h;
	if(min) *min = mi;
	if(sec) *sec = s;
	if(vl) *vl = (d[0] & SECVL) != 0;
	return 0;
}

/*
 * Ajusta a hora.  Valida a data antes de escrever (um BCD invalido no
 * chip faz o driver recusar a leitura para sempre) e limpa o STOP do
 * Control_status_1, senao o relogio fica parado no valor gravado.
 */
int
rtcset(int year, int mon, int day, int hour, int min, int sec)
{
	uchar d[NREG];
	int r;

	if(year < 2000 || year > 2099 || mon < 1 || mon > 12
	|| day < 1 || day > daysin(year, mon)
	|| hour < 0 || hour > 23 || min < 0 || min > 59 || sec < 0 || sec > 59)
		return I2CDATA;
	d[0] = bin2bcd(sec);
	d[1] = bin2bcd(min);
	d[2] = bin2bcd(hour);
	d[3] = bin2bcd(day);
	d[4] = bin2bcd(weekday(year, mon, day));
	d[5] = bin2bcd(mon);			/* C=0 => 20xx */
	d[6] = bin2bcd(year % 100);
	if((r = i2cwrite(I2CSENS, RTCADDR, REGSTART, 1, d, sizeof d)) < 0)
		return r;
	d[0] = 0;				/* CTRL1: sem TEST1/STOP/TESTC */
	if((r = i2cwrite(I2CSENS, RTCADDR, REGCTL1, 1, d, 1)) < 0)
		return r;
	print("rtc: ajustado %4.4d-%2.2d-%2.2d %2.2d:%2.2d:%2.2d\n",
		year, mon, day, hour, min, sec);
	return 0;
}

/*
 * Texto do /dev/rtc: "2026-11-28 15:00:00\n".  Devolve 0, ou -1 se o
 * I2C falhar ou a hora for invalida (o chamador decide o que dizer).
 */
int
rtcstr(char *buf, int n)
{
	int y, mo, d, h, mi, s, vl, r;

	if((r = rtcread(&y, &mo, &d, &h, &mi, &s, &vl)) < 0)
		return r;
	snprint(buf, n, "%4.4d-%2.2d-%2.2d %2.2d:%2.2d:%2.2d\n", y, mo, d, h, mi, s);
	return 0;
}

/*
 * Segundos desde 1970-01-01 (epoch) para a data do PCF8563.  A hora do
 * chip e' a hora LOCAL (o RTC nao guarda fuso): o relogio de parede do
 * kernel fica, na pratica, no fuso da placa -- e' o que a regua da Mesa
 * mostra.  O /dev/time continua em microssegundos desde a epoch, entao o
 * `date' do shell e a regua concordam.
 */
static vlong
epochof(int y, int mo, int d, int h, int mi, int s)
{
	static int cum[] = {0,31,59,90,120,151,181,212,243,273,304,334};
	vlong days;
	int yy, leap;

	if(mo < 1 || mo > 12)
		return 0;
	days = 0;
	for(yy = 1970; yy < y; yy++){
		leap = (yy%4 == 0 && (yy%100 != 0 || yy%400 == 0));
		days += 365 + leap;
	}
	days += cum[mo-1];
	if(mo > 2 && (y%4 == 0 && (y%100 != 0 || y%400 == 0)))
		days++;
	days += d - 1;
	return days*86400 + (vlong)h*3600 + (vlong)mi*60 + s;
}

/*
 * Relogio de parede do kernel a partir do PCF8563 (round 85).  Chamado
 * uma vez no boot, depois do rtcinit(): sem isto o /dev/time comecava em
 * zero e a regua da Mesa mostrava 00:00 (uptime, nao hora).
 *
 * Hora invalida (VL = perda de tensao) ou chip ausente NAO ajustam nada:
 * o /dev/time fica no uptime e a Mesa mostra "--:--" em vez de inventar
 * uma hora.  Devolve 0 se ajustou.
 */
int
rtcsetclock(void)
{
	vlong t;
	int y, mo, d, h, mi, s, vl;

	if(!rtcok)
		return -1;
	if(rtcread(&y, &mo, &d, &h, &mi, &s, &vl) < 0 || vl != 0){
		print("rtc: hora invalida (VL=%d); kernel fica sem relogio de parede\n", vl);
		return -1;
	}
	t = epochof(y, mo, d, h, mi, s);
	settod(t);
	print("rtc: relogio do kernel = %4.4d-%2.2d-%2.2d %2.2d:%2.2d:%2.2d (%lud s)\n",
		y, mo, d, h, mi, s, (ulong)t);
	return 0;
}

/*
 * Chamado uma vez no boot.  Devolve 0 se o chip respondeu (mesmo com a
 * hora perdida).  Nunca derruba o boot: sem ACK, `rtcok=0` e nada mais.
 */
int
rtcinit(void)
{
	uchar c;
	int i, y, mo, d, h, mi, s, vl;

	rtcok = 0;
	for(i = 0; i < NTRY; i++){
		if(i2cread(I2CSENS, RTCADDR, REGSTART, 1, &c, 1) == 0)
			break;
		delay(2);
	}
	if(i == NTRY){
		print("rtc: PCF8563 0x%.2ux sem ACK (segue sem rtc)\n", RTCADDR);
		return -1;
	}
	rtcok = 1;

	/*
	 * TEST1/STOP/TESTC ligados: o chip esta' parado.  Limpar o
	 * Control_status_1 inteiro e' o que o datasheet manda no init
	 * (nao mexemos no calendario: se a hora estiver valida, ela fica).
	 */
	if(i2cread(I2CSENS, RTCADDR, REGCTL1, 1, &c, 1) == 0 && (c & (CTL1TEST1|CTL1STOP|CTL1TESTC))){
		print("rtc: control_status_1=%2.2ux (parado); limpando\n", c);
		c = 0;
		i2cwrite(I2CSENS, RTCADDR, REGCTL1, 1, &c, 1);
	}

	if(rtcread(&y, &mo, &d, &h, &mi, &s, &vl) < 0){
		uchar raw[NREG];

		print("rtc: PCF8563 0x%.2ux responde, mas a hora nao foi ajustada (VL=%d);\n",
			RTCADDR, vl);
		/* bruto ajuda a distinguir "hora perdida" de "outro chip em 0x51"
		 * (PCF85063/DS1307 usam outro mapa de registradores) */
		if(i2cread(I2CSENS, RTCADDR, REGSTART, 1, raw, sizeof raw) == 0)
			print("rtc: bruto 0x02..0x08: %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux %2.2ux\n",
				raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6]);
		print("rtc: ajuste com \"echo AAAA-MM-DD HH:MM:SS > /dev/rtc\"\n");
		return 0;
	}
	print("rtc: PCF8563 0x%.2ux, %4.4d-%2.2d-%2.2d %2.2d:%2.2d:%2.2d%s\n",
		RTCADDR, y, mo, d, h, mi, s, vl ? " (VL: hora invalida)" : "");
	return 0;
}
