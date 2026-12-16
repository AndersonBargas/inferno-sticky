idf_component_register(SRCS "main.c"
	INCLUDE_DIRS "../../../inferno-os/os/esp32s3/wifi"
	PRIV_REQUIRES esp_wifi nvs_flash esp_event esp_netif)
