/*
 * Espressif ESP32-S3-DevKitC-1: the bare module, no display, no sensors.
 *
 * The minimal board: console on UART0 (GPIO43/44, the board's USB-UART
 * bridge) and on the native USB Serial/JTAG, PSRAM if the module has
 * octal PSRAM (N8R8/N16R8; without it the kernel boots on DRAM alone),
 * the file systems and, later, the network.  It is the cheap node for
 * distributed Inferno, and it proves that ../esp32s3 does not depend on
 * the reTerminal Sticky.
 *
 * Only #defines: safe from C and from the assembler.
 */

#define	BOARDNAME		"esp32s3-devkitc"

/* I2C engine (i2c.c): the DevKitC wires nothing; free pins for an
 * external sensor bus.  Bus 1 is unused. */
#define	BOARD_I2C0_SCL		9
#define	BOARD_I2C0_SDA		8
#define	BOARD_I2C1_SCL		BOARD_I2C0_SCL
#define	BOARD_I2C1_SDA		BOARD_I2C0_SDA

/* the RGB LED (WS2812) on GPIO48 (GPIO38 on v1.1 boards); not driven yet */
#define	BOARD_LED		48
