/*
 * Seeed reTerminal Sticky: what is fixed by the board, not by the SoC.
 *
 * The ESP32-S3 code in ../esp32s3 takes pins, bus wiring, I2C addresses
 * that depend on strap resistors and the panel geometry from here.  A new
 * board is a new directory next to this one with its own board.h.
 *
 * Sources: Seeed "Hardware Overview" and the solar_os manifest
 * (boards/manifests/seeed_reterminal_sticky.toml).  See docs/port-plan.md
 * for the bring-up of each line.
 *
 * Only #defines: mem.h-style, safe from C and from the assembler.
 */

#define	BOARDNAME		"reterminal-sticky"

/* I2C bus 0, "sensors": SHT40, PCF8563, BQ27220, LSM6DS3TR-C (i2c.c) */
#define	BOARD_I2C0_SCL		0
#define	BOARD_I2C0_SDA		1
/* I2C bus 1, "touch": GT911 only, own pull-ups and switched TP_3V3 */
#define	BOARD_I2C1_SCL		2
#define	BOARD_I2C1_SDA		3

/* GT911 touch controller (touch.c); SCL/SDA are bus 1 */
#define	BOARD_TOUCH_INT		21
#define	BOARD_TOUCH_RST		41
#define	BOARD_TOUCH_EN		42	/* TP_3V3 rail */

/* SSD1677 e-ink panel on SPI2 (epd.c); the SD slot shares the bus */
#define	BOARD_EPD_SCK		13
#define	BOARD_EPD_MOSI		14
#define	BOARD_EPD_CS		15
#define	BOARD_EPD_DC		16
#define	BOARD_EPD_RST		17
#define	BOARD_EPD_BUSY		18
#define	BOARD_EPD_EN		47	/* panel power */
#define	BOARD_SD_CS		8
#define	BOARD_SD_EN		10
#define	BOARD_SD_MISO		12	/* SCK and MOSI are BOARD_EPD_SCK/MOSI */

/* panel geometry: physical pixels and the logical framebuffer (2x) */
#define	BOARD_PANEL_W		800
#define	BOARD_PANEL_H		480
#define	BOARD_SCREEN_W		400
#define	BOARD_SCREEN_H		240

/* power latch 74AHC1G79 (power.c, docs/port-plan.md §72) */
#define	BOARD_PWR_HOLD		45	/* U3 pin 1 (D), net PWR_HOLD */
#define	BOARD_PWR_LOCK		46	/* U3 pin 2 (CP), net PWR_LOCK */
#define	BOARD_PWR_BUTTON	4	/* Power/AI, active low */
#define	BOARD_CHG_EN		39	/* EN_BAT_CHGn */

/* physical buttons (buttons.c), all active low */
#define	BOARD_BTN_POWER		4	/* K3 */
#define	BOARD_BTN_UP		5	/* K1 */
#define	BOARD_BTN_DOWN		6	/* K2 */

/* passive buzzer (buzzer.c) */
#define	BOARD_BUZZER		48

/* PDM microphone (../esp32s3/pdm.c): clock out, data in, power (active high) */
#define	BOARD_MIC_CLK		19
#define	BOARD_MIC_DATA		20
#define	BOARD_MIC_EN		38
