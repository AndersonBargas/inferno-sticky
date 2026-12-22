/*
 * ESP32-S31 (RV32, two cores, 512 KB of SRAM).  From ESP-IDF's
 * soc/esp32s31 and esp_system/ld/esp32s31.  Code and data see the same
 * addresses, unlike the ESP32-S3.
 *
 *   0x2F000000  SRAM; the second stage bootloader sits from 0x2F07AFC0
 *   0x40000000  flash through the cache, 64 KB pages (64 MB window)
 *   0x50000000  PSRAM, same way (psram.c)
 *   0x20000000  peripherals
 */
#include "../riscv/mem-common.h"

#define	SRAMBASE	0x2F000000
#define	SRAMTOP		0x2F07A000	/* page below the bootloader and ROM data */
#define	FLASHBASE	0x40000000
#define	FLASHPG		0x10000
#define	PSRAMBASE	0x50000000
#define	KTZERO		FLASHBASE

/* our windows in the flash map, well after the kernel image */
#define	ROOTFSADDR	0x42000000	/* the rootfs partition, up to 16 MB */
#define	ROOTFSMAXLEN	0x01000000
#define	PARTADDR	0x43000000	/* the partition table */

#define	MTVECMODE	3		/* CLIC */
