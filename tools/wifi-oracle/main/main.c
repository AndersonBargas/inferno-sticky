/*
 * WiFi "oracle" for the inferno-sticky port (docs/wifi-oracle.md).
 *
 * A plain ESP-IDF station that brings the radio up the official way and
 * prints the same register windows the Inferno shim prints (regdump.h),
 * at the same points: after esp_wifi_init (the IDF power-up and the
 * blob's init have run), before and after esp_wifi_start (which is where
 * our port spins in hal_init on 0x60033d14), and after a scan.
 *
 * No credentials: it only scans.  Build with ESP-IDF 5.5.6:
 *	cd tools/wifi-oracle && idf.py set-target esp32s3 && idf.py build
 *	idf.py -p <port> flash monitor
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "regdump.h"

#define REG32(a)	(*(volatile unsigned long*)(a))
#define nelem(x)	(sizeof(x)/sizeof((x)[0]))

static void
regdump(const char *tag)
{
	unsigned long a;
	int i;

	for(i = 0; i < nelem(regwin); i++)
		for(a = regwin[i][0]; a < regwin[i][1]; a += 16)
			printf("REG %s %08lx %08lx %08lx %08lx %08lx\n", tag, a,
				REG32(a), REG32(a+4), REG32(a+8), REG32(a+12));
	fflush(stdout);
}

void
app_main(void)
{
	wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
	wifi_scan_config_t sc = { 0 };
	uint16_t n = 0;
	esp_err_t r;

	regdump("boot");
	r = nvs_flash_init();
	if(r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND){
		nvs_flash_erase();
		nvs_flash_init();
	}
	ESP_ERROR_CHECK(esp_netif_init());
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	esp_netif_create_default_wifi_sta();

	ESP_ERROR_CHECK(esp_wifi_init(&cfg));
	regdump("pos-init");
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
	regdump("pre-start");
	ESP_ERROR_CHECK(esp_wifi_start());
	regdump("pos-start");

	r = esp_wifi_scan_start(&sc, true);
	esp_wifi_scan_get_ap_num(&n);
	printf("ORACLE scan -> %d, %u APs\n", r, n);
	regdump("pos-scan");
	printf("ORACLE done\n");
	for(;;)
		vTaskDelay(pdMS_TO_TICKS(10000));
}
