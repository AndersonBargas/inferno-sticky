/*
 * IMU on the Seeed reTerminal Sticky: ST LSM6DS3TR-C (6 axes) on the
 * sensor bus (SCL=GPIO0/SDA=GPIO1), address 0x6A (SA0=0; 0x6B if the
 * board straps SA0 to VDD).  INT (GPIO7) is not used: we poll instead.
 *
 * Registers used (LSM6DS3TR-C datasheet):
 *   0x0F  WHO_AM_I          0x6A on this chip (0x69 LSM6DS3, 0x6C LSM6DSO)
 *   0x10  CTRL1_XL          ODR_XL(7:4) FS_XL(3:2): 0x40 = 104 Hz, +-2 g
 *   0x11  CTRL2_G           ODR_G(7:4)  FS_G(3:2):  0x40 = 104 Hz, +-250 dps
 *   0x12  CTRL3_C           BDU(6) IF_INC(2): 0x44 = coherent read
 *   0x1E  STATUS            bits 1:0 = gyro/xl data ready
 *   0x22  OUTX_L_G          12 bytes: gyro x,y,z and acceleration x,y,z
 *                           (little-endian int16 each)
 *
 * Scales: acceleration 0.061 mg/LSB (+-2 g) and gyro 8.75 mdps/LSB
 * (+-250 dps).  All integer (no float/libgcc):
 *   mg   = raw * 61 / 1000
 *   mdps = raw * 875 / 100
 *
 * If WHO_AM_I reads 0x69/0x6C (another family member, same data map) we
 * accept it and the log says which one came back; if nothing answers at
 * 0x6A or 0x6B, `imuok=0`, /dev/imu answers "imu ausente" and the boot
 * continues.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

enum {
	IMULOW		= 0x6a,		/* SA0 = 0 */
	IMUHIGH		= 0x6b,		/* SA0 = 1 */
	REGWHO		= 0x0f,
	REGCTRL1	= 0x10,
	REGCTRL2	= 0x11,
	REGCTRL3	= 0x12,
	REGOUT		= 0x22,
	NOUT		= 12,

	WHO_DS3TRC	= 0x6a,
	WHO_DS3		= 0x69,
	WHO_DSO		= 0x6c,

	CTRL3RESET	= 0x01,
	CTRL3CONF	= 0x44,		/* BDU | IF_INC */
	CTRL_104HZ	= 0x40,		/* 104 Hz, +-2 g / +-250 dps */

	NTRY		= 3,
};

int	imuok;
static int imuaddr = IMULOW;

static int
regwrite1(int addr, int reg, int v)
{
	uchar b;

	b = v;
	return i2cwrite(I2CSENS, addr, reg, 1, &b, 1);
}

static int
regread1(int addr, int reg, uchar *b)
{
	return i2cread(I2CSENS, addr, reg, 1, b, 1);
}

/* little-endian int16 from the output stream */
static int
i16(uchar *p)
{
	return (short)(p[0] | p[1]<<8);
}

/*
 * One sample.  Returns 0 and the six axes in mg (acceleration) and mdps
 * (gyro), in the order ax ay az gx gy gz.
 */
int
imuread(int *ax, int *ay, int *az, int *gx, int *gy, int *gz)
{
	uchar d[NOUT];
	short v[6];
	int i, r;

	if((r = i2cread(I2CSENS, imuaddr, REGOUT, 1, d, sizeof d)) < 0)
		return r;
	for(i = 0; i < 6; i++)
		v[i] = i16(d + 2*i);
	*gx = (int)v[0]*875/100;
	*gy = (int)v[1]*875/100;
	*gz = (int)v[2]*875/100;
	*ax = (int)v[3]*61/1000;
	*ay = (int)v[4]*61/1000;
	*az = (int)v[5]*61/1000;
	return 0;
}

/* "%d.%03d" for mg (3 decimals: 12 mg -> "0.012") */
static char*
put3(char *p, char *e, int v)
{
	char *sign;

	sign = "";
	if(v < 0){
		sign = "-";
		v = -v;
	}
	return seprint(p, e, "%s%d.%03d", sign, v/1000, v%1000);
}

/* "%d.%02d" for mdps (2 decimals: -210 mdps -> "-0.21") */
static char*
put2(char *p, char *e, int v)
{
	char *sign;

	sign = "";
	if(v < 0){
		sign = "-";
		v = -v;
	}
	return seprint(p, e, "%s%d.%02d", sign, v/100, v%100);
}

/*
 * Text of /dev/imu: "0.012 -0.003 0.998 -0.21 0.05 -0.12\n"
 * (ax ay az in g, gx gy gz in degrees/s).  Returns 0 or -1.
 */
int
imustr(char *buf, int n)
{
	char *p, *e;
	int ax, ay, az, gx, gy, gz, r;

	if((r = imuread(&ax, &ay, &az, &gx, &gy, &gz)) < 0)
		return r;
	p = buf;
	e = buf + n;
	p = put3(p, e, ax);
	p = seprint(p, e, " ");
	p = put3(p, e, ay);
	p = seprint(p, e, " ");
	p = put3(p, e, az);
	p = seprint(p, e, " ");
	p = put2(p, e, gx);
	p = seprint(p, e, " ");
	p = put2(p, e, gy);
	p = seprint(p, e, " ");
	p = put2(p, e, gz);
	seprint(p, e, "\n");
	return 0;
}

static int
whoami(int addr, int *who)
{
	uchar b;
	int i;

	for(i = 0; i < NTRY; i++){
		if(regread1(addr, REGWHO, &b) == 0){
			*who = b;
			return 0;
		}
		delay(2);
	}
	return -1;
}

/*
 * Called once at boot: find the address (SA0), check WHO_AM_I, do the
 * soft reset and enable the accelerometer and gyro at 104 Hz.
 * Returns 0 if everything worked.
 */
int
imuinit(void)
{
	uchar c;
	int i, addr, who, ok;

	c = 0xff;
	imuok = 0;
	addr = IMULOW;
	if(whoami(addr, &who) < 0){
		addr = IMUHIGH;
		if(whoami(addr, &who) < 0){
			print("imu: LSM6DS3TR-C 0x%.2ux/0x%.2ux no ACK (going on without imu)\n",
				IMULOW, IMUHIGH);
			return -1;
		}
	}
	if(who != WHO_DS3TRC && who != WHO_DS3 && who != WHO_DSO){
		print("imu: 0x%.2ux answers WHO_AM_I=%2.2ux (not an LSM6DS3TR-C); going on without imu\n",
			addr, who);
		return -1;
	}
	/* soft reset: SW_RESET(0) rises and falls by itself (~1 ms) */
	if(regwrite1(addr, REGCTRL3, CTRL3RESET) < 0){
		print("imu: 0x%.2ux did not accept the reset; going on without imu\n", addr);
		return -1;
	}
	ok = 0;
	for(i = 0; i < 10; i++){
		delay(2);
		/* SW_RESET (bit 0) and BOOT (bit 7) fall by themselves when the
		 * chip has finished reloading the trim registers */
		if(regread1(addr, REGCTRL3, &c) == 0 && (c & (CTRL3RESET|0x80)) == 0){
			ok = 1;
			break;
		}
	}
	if(!ok)
		print("imu: reset not confirmed (CTRL3_C=%2.2ux), going on anyway\n", c);

	ok = regwrite1(addr, REGCTRL3, CTRL3CONF) == 0
		&& regwrite1(addr, REGCTRL1, CTRL_104HZ) == 0
		&& regwrite1(addr, REGCTRL2, CTRL_104HZ) == 0;
	if(!ok){
		print("imu: 0x%.2ux configuration rejected (CTRL1/CTRL2); going on without imu\n", addr);
		return -1;
	}
	if(regread1(addr, REGCTRL1, &c) < 0 || c != CTRL_104HZ){
		print("imu: 0x%.2ux CTRL1_XL read %2.2ux (expected %2.2ux); going on without imu\n",
			addr, c, CTRL_104HZ);
		return -1;
	}

	/* test read: the 12 output bytes must come back whole */
	imuaddr = addr;
	{
		char buf[96];

		if(imustr(buf, sizeof buf) < 0){
			print("imu: 0x%.2ux answers WHO_AM_I but the reading failed; going on without imu\n", addr);
			return -1;
		}
		buf[strlen(buf)-1] = 0;		/* strip the \n from the text */
		print("imu: LSM6DS3TR-C 0x%.2ux (WHO_AM_I=%2.2ux), 104 Hz, +-2 g/+-250 dps: %s\n",
			addr, who, buf);
	}
	imuok = 1;
	return 0;
}
