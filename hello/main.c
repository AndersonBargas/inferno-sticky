/*
 * Bare-metal ESP32-S3 "hello" over UART0.
 *
 * No ESP-IDF, no FreeRTOS, no libc: just enough to prove that a kernel of
 * our own can be linked at 0x42000000, packaged as an ESP-IDF app image and
 * booted by QEMU (and by the real chip).
 */

#include <stdint.h>

/*
 * The ESP-IDF second stage bootloader expects the first segment of the app
 * image to begin with an esp_app_desc_t (256 bytes, magic 0xABCD5432).
 * Without it the partition is reported as "not bootable".
 */
typedef struct {
	uint32_t magic_word;
	uint32_t secure_version;
	uint32_t reserv1[2];
	char version[32];
	char project_name[32];
	char time[16];
	char date[16];
	char idf_ver[32];
	uint8_t app_elf_sha256[32];
	uint32_t reserv2[20];
} esp_app_desc_t;

__attribute__((section(".app_desc"), used))
static const esp_app_desc_t app_desc = {
	.magic_word = 0xABCD5432,
	.version = "inferno-esp32s3",
	.project_name = "inferno",
	.time = "00:00:00",
	.date = "Nov 05 2026",
	.idf_ver = "v5.5.6",
};

#define UART0_BASE	0x60000000u
#define UART_FIFO	(*(volatile uint32_t *)(UART0_BASE + 0x00))
#define UART_STATUS	(*(volatile uint32_t *)(UART0_BASE + 0x1c))

static void
putc_(char c)
{
	/* wait while the 128 byte TX FIFO is (nearly) full */
	while (((UART_STATUS >> 16) & 0x3ff) >= 0x7e)
		;
	UART_FIFO = (uint8_t)c;
}

static void
puts_(const char *s)
{
	while (*s)
		putc_(*s++);
}

void
main(void)
{
	puts_("\n");
	puts_("inferno-esp32s3: hello from bare metal\n");
	puts_("inferno-esp32s3: uart0 ok, stopping\n");

	for (;;)
		;
}
