/*
 * Shim do WiFi (parte 2): os 28 simbolos externos que o blob precisa e
 * que nao sao da ROM.
 *
 * O que o blob importa fora da vtable (docs/wifi-recon.md §2.3):
 *
 *   - dados: WIFI_EVENT, regulatory_data, regdomain_table, g_mt,
 *     g_espnow_user_oui
 *   - libc/newlib: puts, sprintf
 *   - log do blob: net80211_printf, pp_printf, phy_printf
 *   - PHY: phy_enter_critical, phy_exit_critical
 *   - wpa_supplicant: hexstr2bin
 *   - mesh/espnow: 14 simbolos -> stub (wifi_stubs.S)
 *
 * Todos os que sao *funcao* sao chamados com a ABI windowed; quem faz a
 * ponte e' wifi/syms_stubs.S.  As implementacoes aqui sao call0 e nao
 * podem bloquear (o blob pode chama-las de dentro de uma janela
 * rotacionada) -- so' formatam e escrevem no console.
 *
 * Os simbolos de libc de verdade (memcpy, memset, str*, soft-float) NAO
 * estao aqui: ver wifi/extract.py (a referencia do blob e' renomeada
 * para `rom_<nome>`, que wifi/rom.ld aponta para a ROM).
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"
#include "osi.h"

/* --- dados ---------------------------------------------------------- */
/*
 * ESP_EVENT_DEFINE_BASE(WIFI_EVENT) do IDF e' `esp_event_base_t const
 * WIFI_EVENT = "WIFI_EVENT"`, ou seja um ponteiro de 4 B em .data.
 */
char *WIFI_EVENT = "WIFI_EVENT";

/* globais que o libespnow define (4 B cada; o blob so' os referencia) */
uint	g_mt;
uint	g_espnow_user_oui;

/* --- log do blob ---------------------------------------------------- */
void
wifi_printf_net80211(char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	osi_log_writev(0, "net80211", fmt, ap);
	va_end(ap);
}

void
wifi_printf_pp(char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	osi_log_writev(0, "pp", fmt, ap);
	va_end(ap);
}

void
wifi_printf_phy(char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	osi_log_writev(0, "phy", fmt, ap);
	va_end(ap);
}

/* --- libc ----------------------------------------------------------- */
int
wifi_puts(char *s)
{
	if(s == nil)
		return -1;
	print("[wifi] %s\n", s);
	return 1;
}

int
wifi_sprintf(char *buf, char *fmt, ...)
{
	va_list ap;
	char *e;

	if(buf == nil || fmt == nil)
		return -1;
	va_start(ap, fmt);
	e = vseprint(buf, buf + 1024, fmt, ap);
	va_end(ap);
	return e - buf;
}

/* --- PHY ------------------------------------------------------------ */
/*
 * phy_enter/exit_critical do IDF: splhi/splx em volta das escritas de
 * registrador da PHY.  Do lado do blob elas sao chamadas de dentro da
 * janela dele; splhi so' mexe em PS.INTLEVEL, sem tocar na janela.
 */
vlong
wifi_enter_critical(void)
{
	return splhi();
}

void
wifi_exit_critical(vlong ps)
{
	splx(ps);
}

/* --- wpa_supplicant ------------------------------------------------- */
/*
 * hexstr2bin (wpa_supplicant/src/utils/common.c): converte `len` bytes
 * em hexa.  Devolve 0 ou -1.  O blob so' chama isto no caminho WPA.
 */
int
wifi_hexstr2bin(char *hex, uchar *buf, ulong len)
{
	ulong i;
	uchar v;
	char c;
	int hi;

	if(hex == nil || buf == nil)
		return -1;
	for(i = 0; i < len; i++){
		hi = -1;
		c = hex[2 * i];
		if(c >= '0' && c <= '9') hi = c - '0';
		else if(c >= 'a' && c <= 'f') hi = c - 'a' + 10;
		else if(c >= 'A' && c <= 'F') hi = c - 'A' + 10;
		c = hex[2 * i + 1];
		if(c >= '0' && c <= '9') v = c - '0';
		else if(c >= 'a' && c <= 'f') v = c - 'a' + 10;
		else if(c >= 'A' && c <= 'F') v = c - 'A' + 10;
		else return -1;
		if(hi < 0)
			return -1;
		buf[i] = (hi << 4) | v;
	}
	return 0;
}

/* --- stubs (mesh/espnow) -------------------------------------------- */
int
wifi_stub0(void)
{
	return 0;
}

void
wifi_noop(void)
{
}
