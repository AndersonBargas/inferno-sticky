/*
 * Register windows dumped by the WiFi "oracle" diff (docs/wifi-oracle.md).
 * The same table is compiled into the Inferno shim (wifi.c, wifi_regdump)
 * and into the ESP-IDF app in tools/wifi-oracle, so the two logs line up
 * address by address.  Output format, one line per 4 words:
 *
 *	REG <tag> <addr> <w0> <w1> <w2> <w3>
 */
static const unsigned long regwin[][2] = {
	{ 0x60008000, 0x60008140 },	/* RTC_CNTL: power domains, ISO, clocks */
	{ 0x60026000, 0x60026100 },	/* SYSCON (APB_CTRL): WIFI_CLK_EN, RST_EN, BB_CFG */
	{ 0x600C0000, 0x600C00E0 },	/* SYSTEM: peripheral clocks, sysclk, CPU freq */
	{ 0x6001C800, 0x6001C890 },	/* referenced by the blob's hal_mac.o */
	{ 0x60029800, 0x60029820 },	/* referenced by the blob's hal_mac.o */
	{ 0x60033000, 0x60033020 },	/* MAC */
	{ 0x60033C00, 0x60033D20 },	/* MAC: 0xd14 is the hal_init handshake */
	{ 0x60035000, 0x60035040 },	/* WDEV */
};
