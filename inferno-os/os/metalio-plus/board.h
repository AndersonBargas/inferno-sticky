/*
 * Metalio E-Ink4 Plus.  Pins and addresses are those of the maker's
 * firmware for hardware 1.4 (github.com/CloudZao/metalio-e-ink4-plus,
 * main/boards/metalio-e-ink4-plus/config.h).
 */
#define	BOARD_I2C_SDA		0
#define	BOARD_I2C_SCL		1

/* the panel, E0470A14: 1216x684 in the order it is scanned */
#define	BOARD_PANEL_W		1216
#define	BOARD_PANEL_H		684
#define	BOARD_EPD_D0		8	/* to D7 on 15: the LCD's own pads */
#define	BOARD_EPD_XCL		16	/* source clock */
#define	BOARD_EPD_XLE		17	/* source latch */
#define	BOARD_EPD_XOE		18	/* source output enable */
#define	BOARD_EPD_XSTL		4	/* source start; 19 on hardware 1.2 */
#define	BOARD_EPD_MODE		19	/* gate mode; 36 on hardware 1.2 */
#define	BOARD_EPD_SPV		35	/* gate start */
#define	BOARD_EPD_CKV		40	/* gate clock */
#define	BOARD_EPD_BORDER	37
#define	BOARD_EPD_VCOM		1200	/* -mV */

/* TPS65185, the panel's supplies; its control pins are on the expander */
#define	BOARD_TPS_ADDR		0x68

/* FT6336U touch controller; its reset is on the expander */
#define	BOARD_TOUCH_ADDR	0x38
#define	BOARD_TOUCH_INT		5

/* the battery's gauge, one or the other, and its charger */
#define	BOARD_BQ27220_ADDR	0x55
#define	BOARD_CX2271_ADDR	0x18
#define	BOARD_CHARGER_ADDR	0x6B	/* CX25601N */

/* NT26 4G modem; its reset and supply are on the expander */
#ifndef BOARD_MODEM_UART
#define	BOARD_MODEM_UART	2
#endif
#define	BOARD_MODEM_TX		58
#define	BOARD_MODEM_RX		59
#define	BOARD_MODEM_MRDY	60	/* low: we are awake */
#define	BOARD_MODEM_SRDY	3	/* low: it is */

/* front light, LED drivers that take a PWM */
#define	BOARD_LIGHT_COOL	6
#define	BOARD_LIGHT_WARM	7

/* TCA9555 expander */
#define	BOARD_XINT		2	/* low: an input changed */
/* port 0 */
#define	XVCOM			(1<<0)	/* TPS65185 VCOM_CTRL */
#define	XPWRUP			(1<<1)	/* TPS65185 PWRUP */
#define	XWAKEUP			(1<<2)	/* TPS65185 WAKEUP */
#define	XMOTOR			(1<<3)
#define	XAMP			(1<<4)	/* speaker amplifier */
#define	XSCREEN			(1<<5)	/* supply of the screen and camera */
#define	XPWRGOOD		(1<<7)	/* in: TPS65185 PWR_GOOD */
/* port 1; the keys are inputs, low when down */
#define	XVOLUP			(1<<0)
#define	XVOLDOWN		(1<<1)
#define	XTOUCHRST		(1<<2)	/* reset of touch, 4G and camera, low */
#define	XOFFPULSE		(1<<3)	/* pulses here turn the board off */
#define	XRAIL			(1<<4)	/* supply of 4G, Bluetooth and speaker */
#define	XPOWER			(1<<7)

/* the screen: PORTRAIT is 684x1216, as the case and its keys ask */
#define	BOARD_PORTRAIT		1
#define	BOARD_SCALE		2	/* panel pixels to a screen pixel */
