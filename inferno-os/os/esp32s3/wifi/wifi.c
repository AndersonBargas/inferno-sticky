/*
 * Shim do WiFi (parte 3): o teste de boot e o relatorio.
 *
 * `make image INITMOD=/dis/sh.dis WIFI=1` compila e linka:
 *
 *   - a vtable (wifi/osi.c + osi_stubs.S + osi_vtable.c)
 *   - os objetos do pull minimo do IDF (net80211+pp+core+wapi+phy)
 *   - os 28 simbolos externos (syms.c + syms_stubs.S + rom.ld)
 *
 * e chama `wifishiminit()` no boot.  O que ele faz, nesta ordem:
 *
 *   1. confere o layout do struct contra o binario (480 B, magic em
 *      +0x1dc, _wifi_zalloc em +0x174);
 *   2. testa a RECUSA: registra uma copia com versao 7 e espera 0x102
 *      (ESP_ERR_INVALID_ARG).  E' o blob que valida, e no caminho ele
 *      chama net80211_printf -- ou seja, o teste prova de uma vez o
 *      trampolim call0->windowed, a resolucao do simbolo e o printf;
 *   3. registra a vtable de verdade e espera 0;
 *   4. chama `wifi_get_init_state()` (uma funcao pura do blob, 4
 *      instrucoes) e espera 0 -- e' a primeira chamada em codigo do blob
 *      que faz algo alem de validar;
 *   5. WIFI=2: chama `esp_wifi_init_internal()` com um config minimo
 *      (nvs desligado, buffers pequenos).  Isso exercita ~20 slots de
 *      verdade e deve falhar de forma limpa na criacao da task (que e'
 *      Fase B) -- o log diz onde parou.
 *
 * A tabela `wifi_roots` existe so' para forcar o linker a puxar o pull
 * minimo inteiro (init/start/scan/connect/set_config): com
 * `--gc-sections`, sem uma referencia nada seria puxado e o link nao
 * provaria nada sobre os 28 simbolos.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "ureg.h"
#include "osi.h"
#include "roam.h"

/* API do blob (ABI windowed: chamar so' por wifi_callw) */
extern int	esp_wifi_init_internal(void*);
extern int	esp_wifi_register_wpa_cb_internal(void*);
extern ulong	wpacb_funcs[], wpacb_calls[];
static char *wpacbname[] = {
	"wpa_sta_init",
	"wpa_sta_deinit",
	"wpa_sta_connect",
	"wpa_sta_connected_cb",
	"wpa_sta_disconnected_cb",
	"wpa_sta_rx_eapol",
	"wpa_sta_in_4way_handshake",
	"wpa_ap_init",
	"wpa_ap_deinit",
	"wpa_ap_join",
	"wpa_ap_remove",
	"wpa_ap_get_wpa_ie",
	"wpa_ap_rx_eapol",
	"wpa_ap_get_peer_spp_msg",
	"wpa_config_parse_string",
	"wpa_parse_wpa_ie",
	"wpa_config_bss",
	"wpa_michael_mic_failure",
	"wpa3_build_sae_msg",
	"wpa3_parse_sae_msg",
	"wpa3_hostap_handle_auth",
	"wpa_sta_rx_mgmt",
	"wpa_config_done",
	"owe_build_dhie",
	"owe_process_assoc_resp",
	"wpa_sta_clear_curr_pmksa",
	"wpa_config_reload",
	"eapol_txcb",
};

/* which placeholder supplicant callbacks the blob called */
static void
wpacb_report(void)
{
	int i;

	print("wifi: wpa_funcs calls:");
	for(i = 0; i < nelem(wpacbname); i++)
		if(wpacb_calls[i])
			print(" %s=%lud", wpacbname[i], wpacb_calls[i]);
	print("\n");
}
extern int	esp_wifi_deinit_internal(void*);
extern int	esp_wifi_start(void);
extern int	esp_wifi_scan_start(void*, int);
extern int	esp_wifi_scan_get_ap_num(ushort*);
extern int	esp_wifi_scan_get_ap_records(ushort*, void*);
extern int	esp_wifi_set_mode(int);
extern int	esp_wifi_get_mode(int*);
extern void	esp_wifi_connect_internal(void);
extern int	esp_wifi_set_config(void);
extern int	wifi_get_init_state(void);
extern int	wifi_osi_funcs_register(wifi_osi_funcs_t*);

extern ulong	wifi_callw(void *fn, ulong *args);
extern int	wifi_shim_register(wifi_osi_funcs_t*);
extern int	wifi_osi_implcount(void);
extern int	wifi_phy;		/* osi.c: 0/1/2 (WIFIPHY) */
extern int	wifi_phy_ready(void);
extern void	wifi_fake_phy(void);
extern void	wifi_timer_poll(void);
extern void	wifi_osi_init(void);
extern void	wifi_start_tasks(void);
extern void	wifi_blocktest(void);
extern int	wifi_block_count, wifi_block_wakes;
extern int	wifi_getwb(void);
extern int	wifi_getws(void);
extern int	wifi_wsave_prepare(void);
extern int	wifi_noblock;
extern void	wifi_task_dump(void);
extern void	wifi_test_wake(void);
extern int	wifi_timer_ticks;
extern void	wifi_osi_log(char *fmt, ...);
extern void	wifi_probe_dump(char *tag);	/* wifiprof.c: sonda P0 */

/*
 * Roots do link: se o linker nao vir ninguem referenciando estes
 * simbolos, ele nao puxa os objetos e o shim "linka" sem provar nada.
 * `used` impede o --gc-sections de descartar a tabela.
 */
static void *wifi_roots[] __attribute__((used)) = {
	(void*)esp_wifi_init_internal,
	(void*)esp_wifi_start,
	(void*)esp_wifi_scan_start,
	(void*)esp_wifi_connect_internal,
	(void*)esp_wifi_set_config,
	(void*)esp_wifi_deinit_internal,
};

/* ------------------------------------------------------------------ */
/*
 * wifi_init_config_t do IDF 5.5 (esp_wifi.h).  O blob le dois campos
 * deste struct (osi_funcs em +0 e feature_caps em +120); o resto e' o
 * que o IDF usa em wifi_init() para dimensionar buffers.  Montamos como
 * um vetor de palavras com nomes para nao depender de cabecalho do IDF
 * (que nao compila no kernel: -nostdinc).
 */
enum {
	CFG_OSI		= 0,
	CFG_CRYPTO	= 1,		/* 11 ponteiros (44 B) */
	CFG_STATICRX	= 12,
	CFG_DYNRX	= 13,
	CFG_TXBUF	= 14,
	CFG_STATICTX	= 15,
	CFG_DYNTX	= 16,
	CFG_RXMGMTT	= 17,
	CFG_RXMGMTN	= 18,
	CFG_CACHETX	= 19,
	CFG_CSI		= 20,
	CFG_AMPDURX	= 21,
	CFG_AMPDUTX	= 22,
	CFG_AMSDUTX	= 23,
	CFG_NVS		= 24,
	CFG_NANO	= 25,
	CFG_RXBAWIN	= 26,
	CFG_TASKCORE	= 27,
	CFG_BEACONMAX	= 28,
	CFG_MGMTSBUF	= 29,
	CFG_FEATCAPS	= 30,		/* u64: ocupa 30 e 31 */
	CFG_STADISCPM	= 32,
	CFG_ESPNOWMAX	= 33,
	CFG_TXHETB	= 34,
	CFG_DUMPHESIGB	= 35,
	CFG_TASKSTACK	= 36,
	CFG_MAGIC	= 37,
	CFG_WORDS	= 38,

	/*
	 * O valor e' 0x1F2F3F4F no esp_wifi.h do IDF 5.5.6 (o §70.8 tinha
	 * anotado 0x2F3F4F5F, que e' o que fazia o init parar em 0x102).
	 */
	WIFI_INIT_CONFIG_MAGIC = 0x1F2F3F4F,
};

static uint wifi_init_config[CFG_WORDS];

static void
wifi_config_init(void)
{
	memset(wifi_init_config, 0, sizeof wifi_init_config);
	wifi_init_config[CFG_OSI] = (uint)&g_wifi_osi_funcs;
	/*
	 * wpa_crypto_funcs_t (11 palavras em +4..+47): size em +4 e version
	 * em +8.  `wifi_menuconfig_init()` do blob RECUSA o config se
	 * size != 44 ou version != 1 (0x102) -- era o unico motivo do
	 * 0x102 do WIFI=2 da Fase A (ver docs/port-plan.md §70.8/§86).
	 * Os ponteiros de crypto ficam nulos por enquanto: sem connect/WPA
	 * eles nao sao chamados (a Fase C liga o wpa_supplicant).
	 */
	wifi_init_config[CFG_CRYPTO] = 44;	/* sizeof(wpa_crypto_funcs_t) */
	wifi_init_config[CFG_CRYPTO + 1] = 1;	/* versao da struct de crypto */
	wifi_init_config[CFG_STATICRX] = 6;	/* ~10 KB de buffers no total */
	wifi_init_config[CFG_DYNRX] = 8;
	wifi_init_config[CFG_STATICTX] = 0;
	wifi_init_config[CFG_DYNTX] = 8;
	wifi_init_config[CFG_TXBUF] = 1;	/* dynamic TX */
	wifi_init_config[CFG_RXMGMTT] = 1;
	wifi_init_config[CFG_RXMGMTN] = 6;
	wifi_init_config[CFG_NVS] = 0;		/* sem NVS por enquanto */
	wifi_init_config[CFG_NANO] = 1;
	wifi_init_config[CFG_RXBAWIN] = 6;
	wifi_init_config[CFG_BEACONMAX] = 752;
	wifi_init_config[CFG_MGMTSBUF] = 6;
	wifi_init_config[CFG_TASKSTACK] = 6144;
	wifi_init_config[CFG_TASKCORE] = 0;
	wifi_init_config[CFG_MAGIC] = WIFI_INIT_CONFIG_MAGIC;
}

/* ------------------------------------------------------------------ */
/*
 * Fase P0: power-up do modem ANTES do `esp_wifi_init_internal`.
 *
 * O IDF faz isso dentro do `esp_wifi_init()`, antes da chamada ao blob
 * (`esp_wifi_power_domain_on()`, alias de `esp_wifi_bt_power_domain_on()`
 * em components/esp_phy/src/phy_init.c:476-505, alias na :1279).  NuttX
 * compila esse mesmo arquivo, entao a sequencia e' a de referencia
 * (docs/nuttx-wifi-ble.md §2.3).  Nosso bring-up chamava so' o
 * `_phy_enable` (que roda no meio do init), entao o dominio de energia do
 * WiFi nunca era trazido de PD/ISO para o estado de "ligado" antes do
 * blob comecar a escrever nos registradores do MAC -- o `hal_init`
 * (libpp) gira no handshake 0x60033d14, que e' justamente um registrador
 * do bloco do MAC.
 *
 * Valores e ordem, exatamente como o IDF 5.5.6 (esp32s3):
 *
 *   RTC_CNTL_DIG_PWC &= ~WIFI_FORCE_PD      (0x60008090, bit 17)
 *   esp_rom_delay_us(10)                    -> microdelay(10) aqui
 *   WIFI_CLK_EN      |= 0x78078F            (0x60026014, wifi+bt common)
 *   WIFI_RST_EN      |= 0x2A1F              (0x60026018, BB|FE|MAC|BTBB|
 *                                            BTMAC|RW_BTMAC|RW_BTMAC_REG|
 *                                            BTBB_REG: MODEM_RESET_FIELD_WHEN_PU)
 *   WIFI_RST_EN      &= ~0x2A1F
 *   RTC_CNTL_DIG_ISO &= ~WIFI_FORCE_ISO     (0x60008094, bit 28)
 *
 * Nao ha' espera entre o set e o clear do reset no IDF/NuttX (o unico
 * `delay` da sequencia e' o de 10 us depois do DIG_PWC).  O
 * `microdelay(1)` deste port vale ~3,75 us a 80 MHz (clock.c), entao
 * `microdelay(10)` e' >= 10 us, como o `esp_rom_delay_us(10)`.
 *
 * O clock comum (0x78078F) fica ligado -- e' o mesmo que o `_phy_enable`
 * ja' liga; o `esp_wifi_power_domain_on` do IDF o desliga no fim porque
 * e' refcounted, mas aqui nao ha' refcount: desligar derrubaria o clock
 * que o resto do bring-up usa.
 */
enum {
	RTC_DIG_PWC	= 0x60008090,
	RTC_DIG_ISO	= 0x60008094,
	SYSCON_CLK_EN	= 0x60026014,
	SYSCON_RST_EN	= 0x60026018,

	WIFI_FORCE_PD	= 1 << 17,
	WIFI_FORCE_ISO	= 1 << 28,
	BT_COMMON_CLK	= 0x78078F,
	MODEM_RESET	= 0x2A1F,
	/* SYSTEM_WIFI_CLK_EN (syscon_reg.h): what esp_perip_clk_init()
	 * (esp_system/port/soc/esp32s3/clk.c) sets at every IDF boot,
	 * NuttX's start code does the same.  We never did: the oracle
	 * diff (docs/wifi-oracle.md) shows bits 6, 11, 12, 16 and 17 set
	 * on the IDF and clear on us, at pre-start. */
	WIFI_CLK_ALL	= 0x00FB9FCF,

	MAC_HS		= 0x60033d14,	/* hal_init handshake */
};

#define REG32(a)	(*(volatile ulong*)(a))

#if WIFI >= 2
/*
 * The same handshake hal_init (libpp hal_mac.o) spins on: set bit 1 of
 * 0x60033d14 and wait for the MAC to answer with bit 0.  Here it is
 * bounded (about 20 ms) and bit 1 is put back as it was, so the probe
 * can be run under several clock setups in one boot and tell which one
 * makes the MAC answer, without hanging.
 */
int
wifi_mac_handshake(char *tag)
{
	ulong v0, v;
	int i;

	v0 = REG32(MAC_HS);
	REG32(MAC_HS) = v0 | 2;
	for(i = 0; i < 2000; i++){
		v = REG32(MAC_HS);
		if(v & 1)
			break;
		microdelay(10);
	}
	REG32(MAC_HS) = v0;
	print("wifi: handshake %s: d14 %p -> %p after %d polls: %s clk=%p\n",
		tag, (void*)v0, (void*)v, i, (v & 1) ? "OK" : "no answer",
		(void*)REG32(SYSCON_CLK_EN));
	return (v & 1) != 0;
}

static void
wifi_power_domain_on(void)
{
	REG32(RTC_DIG_PWC) &= ~WIFI_FORCE_PD;
	microdelay(10);				/* IDF: esp_rom_delay_us(10) */
	wifi_mac_handshake("before-clk");
	REG32(SYSCON_CLK_EN) |= WIFI_CLK_ALL;	/* esp_perip_clk_init */
	REG32(SYSCON_CLK_EN) |= BT_COMMON_CLK;
	REG32(SYSCON_RST_EN) |= MODEM_RESET;
	REG32(SYSCON_RST_EN) &= ~MODEM_RESET;
	REG32(RTC_DIG_ISO) &= ~WIFI_FORCE_ISO;
	/* le' de volta: e' a unica prova de que o registrador aceitou a
	 * escrita (o mesmo teste que o hal_init faz com o 0x60033d14) */
	print("wifi: power_domain_on pwc=%p iso=%p rst=%p clk=%p\n",
		(void*)REG32(RTC_DIG_PWC), (void*)REG32(RTC_DIG_ISO),
		(void*)REG32(SYSCON_RST_EN), (void*)REG32(SYSCON_CLK_EN));
	wifi_mac_handshake("after-power-on");
}
#endif

/* ------------------------------------------------------------------ */
/*
 * Sonda de registradores da fase P0 (§91), uma linha por grupo.
 *
 *   pwc  0x60008090  RTC_CNTL_DIG_PWC: bit 17 WIFI_FORCE_PD (tem que
 *                    ficar 0), bit 18 WIFI_FORCE_PU (1),
 *                    bit 30 WIFI_PD_EN (0)
 *   iso  0x60008094  RTC_CNTL_DIG_ISO: bit 28 WIFI_FORCE_ISO (0)
 *   rst  0x60026018  SYSCON_WIFI_RST_EN: os bits 0x2A1F depois do pulso
 *                    tem que estar 0
 *   clk  0x60026014  SYSCON_WIFI_CLK_EN: 0x78078F presente
 *   c00  0x60033c00  "MAC enable/disable" (bits 4..7) -- o WIFIKICK mexe
 *   d04  0x60033d04  dentro da janela do handshake
 *   rnd  0x6003507c  WDEV_RND: se muda entre duas leituras, o WDEV (e o
 *                    barramento do MAC) responde; se fica 0, a janela
 *                    do MAC nao esta' respondendo
 *   d14  0x60033d14  o handshake em que o hal_init gira (bit 1 = pedido,
 *                    bit 0 = pronto)
 *
 * `intrputs` e nao `print`: a sonda roda no boot e no ISR do despejo de
 * 5 s (WIFIPROF), onde o `print` pode pegar o fmtlock.
 */
void
wifi_probe_dump(char *tag)
{
	char b[128];

	snprint(b, sizeof b, "wifi: probe %s pwc=%p iso=%p rst=%p c00=%p\n",
		tag, (void*)REG32(RTC_DIG_PWC), (void*)REG32(RTC_DIG_ISO),
		(void*)REG32(SYSCON_RST_EN), (void*)REG32(0x60033c00));
	intrputs(b);
	snprint(b, sizeof b, "wifi: probe %s d04=%p rnd=%p d14=%p clk=%p\n",
		tag, (void*)REG32(0x60033d04), (void*)REG32(0x6003507c),
		(void*)REG32(0x60033d14), (void*)REG32(SYSCON_CLK_EN));
	intrputs(b);
}

/*
 * The oracle dump (docs/wifi-oracle.md): the same register windows that
 * tools/wifi-oracle prints from a working ESP-IDF stack, so the two logs
 * can be diffed address by address.  intrputs: no lock, safe in the ISR.
 */
#include "regdump.h"

void
wifi_regdump(char *tag)
{
	char b[128];
	ulong a;
	int i;

	for(i = 0; i < nelem(regwin); i++)
		for(a = regwin[i][0]; a < regwin[i][1]; a += 16){
			snprint(b, sizeof b, "REG %s %.8lux %.8lux %.8lux %.8lux %.8lux\n", tag, a,
				REG32(a), REG32(a+4), REG32(a+8), REG32(a+12));
			intrputs(b);
		}
	for(i = 0; i < nelem(regaddr); i += 4){
		snprint(b, sizeof b, "REGX %s %.8lux=%.8lux %.8lux=%.8lux %.8lux=%.8lux %.8lux=%.8lux\n", tag,
			regaddr[i], REG32(regaddr[i]),
			regaddr[i+1 < nelem(regaddr) ? i+1 : i], REG32(regaddr[i+1 < nelem(regaddr) ? i+1 : i]),
			regaddr[i+2 < nelem(regaddr) ? i+2 : i], REG32(regaddr[i+2 < nelem(regaddr) ? i+2 : i]),
			regaddr[i+3 < nelem(regaddr) ? i+3 : i], REG32(regaddr[i+3 < nelem(regaddr) ? i+3 : i]));
		intrputs(b);
	}
}

/* ------------------------------------------------------------------ */
static void
checklayout(void)
{
	/* typedefs em osi.h ja quebram o build se mudar; aqui so' o log */
	if(sizeof(wifi_osi_funcs_t) != 480 ||
	   offsetof(wifi_osi_funcs_t, _magic) != 0x1dc ||
	   offsetof(wifi_osi_funcs_t, _wifi_zalloc) != 0x174){
		wifi_osi_log("WRONG LAYOUT: sizeof=%lud magic@%d zalloc@%d",
			(ulong)sizeof(wifi_osi_funcs_t),
			(int)offsetof(wifi_osi_funcs_t, _magic),
			(int)offsetof(wifi_osi_funcs_t, _wifi_zalloc));
		return;
	}
	wifi_osi_log("vtable: %d slots, %lud B, version %d, magic %08ux @+0x1dc "
		"(_wifi_zalloc @+0x174), %d slots implemented",
		WIFI_OSI_NSLOTS, (ulong)sizeof(wifi_osi_funcs_t),
		WIFI_OSI_VERSION, (uint)WIFI_OSI_MAGIC, wifi_osi_implcount());
}

/*
 * Fase B (WIFI=3): esp_wifi_set_mode + esp_wifi_start + esp_wifi_scan_start
 * e a leitura dos APs.  Com `wifi_impersonate` (osi.c) o processo que
 * chama se apresenta como a task do WiFi e o blob processa os ioctls no
 * proprio chamador (`current_task_is_wifi_task` -> caminho sincrono), sem
 * fila da ppTask.  Cada passo imprime o codigo de retorno para o log
 * dizer onde parou; o scan em si depende da PHY (WIFIPHY) e dos timers.
 */
enum {
	WIFI_MODE_NULL	= 0,
	WIFI_MODE_STA	= 1,
	NAP		= 16,
};

static uchar	aprec[NAP*APRECSZ];
static int	napr;		/* records in aprec from the last scan */
static char	curssid[33];	/* the network of the last connect */
static QLock	wifictl;	/* scan/join/leave from /net/ether0 (etherwifi.c) */

/*
 * The network to join comes through the ctl file (wifi_ctl below):
 * `essid', `key' and `wpa3' set it, `join' joins it.  The kernel keeps
 * it in memory only and never reads a file for it: where the
 * credentials are kept is the business of user space (lib/wifinet,
 * /data/wifinets), and a machine that imports /net can join a network
 * with the same messages.
 */
static char	wessid[33];	/* the network `join' joins */
static char	wkey[64];	/* its passphrase; empty: an open network */
static int	wwpa3;		/* ask for SAE (WPA3) */

typedef struct Stacfg Stacfg;
struct Stacfg {			/* wifi_sta_config_t, IDF 5.5 */
	uchar	ssid[32];
	uchar	password[64];
	int	scan_method;
	uchar	bssid_set;
	uchar	bssid[6];
	uchar	channel;
	ushort	listen_interval;
	int	sort_method;
	struct {
		schar	rssi;
		int	authmode;
		uchar	rssi_5g_adjustment;
	} threshold;
	struct {
		uchar	capable;
		uchar	required;
	} pmf;
	ulong	flags1;
	int	sae_pwe_h2e;
	int	sae_pk_mode;
	uchar	failure_retry_cnt;
	ulong	flags2;
	uchar	sae_h2e_identifier[32];
};
extern int	wifi_ev_connected, wifi_ev_disconnected, wifi_ev_reason, wifi_ev_scandone;
extern int	wifi_ev_beaconlost;
extern uchar	wifi_ev_bssid[6];	/* the AP we are (or were) on */
extern int	wifi_ev_chan;
extern ulong	phywakes;		/* osi.c: PHY wakes from modem sleep */
extern ulong	phytracks;		/* osi.c: PLL tracking runs */

/*
 * Modem sleep lost every beacon in round 25 (STA_BEACON_TIMEOUT about
 * 8 s after the association, then reason 200).  If a beacon timeout
 * shows up while it is on, with a good signal, for the second time, it
 * stays off for the rest of the boot.  Walking out of the range of an
 * access point loses its beacons too, and says nothing about power save.
 */
static int	wifi_ps;		/* 1 = modem sleep set (energy profile) */
static int	wifi_psbad;
static int	wifi_psbl0;
static int	wifi_pslost;	/* beacon timeouts held against power save */
static Roam	roam;		/* the signal of this association (roam.c) */

static int
wifipswant(void)
{
	if(wifi_ps && wifi_ev_beaconlost != wifi_psbl0 && !wifi_psbad){
		wifi_psbl0 = wifi_ev_beaconlost;
		if(roam.avg > RoamLow && ++wifi_pslost >= 2){
			wifi_psbad = 1;
			print("wifi: beacons lost with modem sleep on: power save off until reboot\n");
		}
	}
	return profwifips() && !wifi_psbad;
}
extern void	wpa_report(void);
extern void	etherwifi_up(void);	/* etherwifi.c */

extern int	esp_wifi_disconnect_internal(void);
extern int	esp_wifi_stop(void);
int	wifi_inited;		/* esp_wifi_init_internal returned 0 */
static void	wifipsset(int);
extern int	etherwifi_islink(void);	/* etherwifi.c */

static int	wifi_joining;	/* wificonnect is waiting */
static int	wifi_sleeping;	/* no new join, and the one under way gives up */
static int	wifi_want;	/* joined, and nobody asked to leave: wifikeep holds it */
static int	wifi_tries;	/* wifikeep's attempts since the link was last steady */
static int	wifi_roamoff;	/* `roam off' */
static ulong	wifi_nroam, wifi_nrejoin;
static int	wifi_stopped;	/* esp_wifi_stop done */
static int	wifi_sleepstop;	/* `sleep stop': the radio off, not only idle */

static int
wifi_never(void *a);

/*
 * wifikeep sleeps on wifi_keepr.  The link that is lost (osi.c), the wake
 * from light sleep and a join end its wait.
 */
Rendez	wifi_keepr;
int	wifi_kicked;

static void
keepkick(void)
{
	wifi_kicked = 1;
	wakeup(&wifi_keepr);
}

/*
 * Join wessid: the strongest of its access points, or only the one with
 * this bssid on this channel.  maxfail: how many STA_DISCONNECTED end the
 * wait (the caller that has just left a network sees that one too).
 */
static int
wificonnect(uchar *bssid, int chan, int maxfail)
{
	static union { Stacfg sta; uchar pad[256]; } cfg;
	ulong a[6];
	Rendez rz;
	int r, t, c0, d0;

	c0 = wifi_ev_connected;
	d0 = wifi_ev_disconnected;
	if(wessid[0] == 0)
		error("wifi: no network: write essid (and key) first");
	wifi_joining = 1;
	memset(&cfg, 0, sizeof cfg);
	strncpy((char*)cfg.sta.ssid, wessid, 32);
	strncpy((char*)cfg.sta.password, wkey, 64);
	cfg.sta.threshold.authmode = 3;		/* WIFI_AUTH_WPA2_PSK */
	if(wkey[0] == 0)
		cfg.sta.threshold.authmode = 0;	/* an empty passphrase: an open network */
	/*
	 * `wpa3 on' asks for SAE: the blob only picks it
	 * on a WPA2/WPA3 transition AP when the threshold rules WPA2 out
	 * (round 40b: with the SAE hooks in, it still joined with PSK).
	 */
	if(wwpa3){
#if defined(WIFISAE) && WIFISAE
		cfg.sta.threshold.authmode = 6;	/* WIFI_AUTH_WPA3_PSK */
#else
		print("wifi: connect: wpa3 asked, but this image has no WIFISAE\n");
#endif
	}
	cfg.sta.pmf.capable = 1;		/* IDF 5 always sets it (the field is deprecated) */
	cfg.sta.failure_retry_cnt = 1;
	/*
	 * Scan every channel and join the strongest BSS of the SSID.  The
	 * default (WIFI_FAST_SCAN) takes the first match: round 40 joined
	 * "Celas Victoria" on channel 3 at -74 dBm with the same network on
	 * channel 6 at -45, and pings from the LAN took 60-450 ms.
	 */
	cfg.sta.scan_method = 1;		/* WIFI_ALL_CHANNEL_SCAN */
	cfg.sta.sort_method = 0;		/* WIFI_CONNECT_AP_BY_SIGNAL */
	if(bssid != nil){
		/* a scan has just seen it: one channel, a fraction of a second */
		cfg.sta.scan_method = 0;	/* WIFI_FAST_SCAN */
		cfg.sta.bssid_set = 1;
		memmove(cfg.sta.bssid, bssid, 6);
		cfg.sta.channel = chan;
	}
	print("wifi: --- connect to \"%s\" ---\n", (char*)cfg.sta.ssid);
	memset(a, 0, sizeof a);
	a[0] = 0;			/* WIFI_IF_STA */
	a[1] = (ulong)&cfg;
	r = (int)wifi_callw((void*)esp_wifi_set_config, a);
	print("wifi: esp_wifi_set_config -> 0x%ux\n", (uint)r);
	/*
	 * Power save off, as the oracle runs.  The default (MIN_MODEM)
	 * turns the RF off between DTIM beacons and wakes on the blob's PM
	 * timers; round 25 associated and then lost every beacon (event
	 * 21, STA_BEACON_TIMEOUT, then reason 200) about 8 s later.
	 */
	{
		extern int esp_wifi_set_ps(int);

		memset(a, 0, sizeof a);
		a[0] = 0;		/* WIFI_PS_NONE */
		r = (int)wifi_callw((void*)esp_wifi_set_ps, a);
		print("wifi: esp_wifi_set_ps(NONE) -> 0x%ux\n", (uint)r);
	}
	memset(a, 0, sizeof a);
	r = (int)wifi_callw((void*)esp_wifi_connect_internal, a);
	print("wifi: esp_wifi_connect_internal -> 0x%ux\n", (uint)r);
	/*
	 * Wait (up to 20 s) for the association, then hand the link to the
	 * #l card: from here the blob delivers data frames to etherwifi.c.
	 */
	strncpy(curssid, (char*)cfg.sta.ssid, 32);
	memset(&rz, 0, sizeof rz);
	for(t = 0; t < 200 && wifi_ev_connected == c0 && !wifi_sleeping; t++){
		if(wifi_ev_disconnected - d0 >= maxfail)
			break;
		if(waserror()){
			wifi_joining = 0;
			nexterror();
		}
		tsleep(&rz, wifi_never, nil, 100);
		poperror();
	}
	wifi_joining = 0;
	print("wifi: connect %d.%ds: connected %d disconnected %d (reason %d)\n",
		t/10, t%10, wifi_ev_connected, wifi_ev_disconnected, wifi_ev_reason);
	wpa_report();
	wpacb_report();
	if(wifi_ev_connected != c0){
		extern int esp_wifi_set_ps(int);
		extern int esp_wifi_get_ps(int*);
		extern int esp_wifi_sta_get_rssi(int*);
		int ps, rssi;

		/*
		 * Now that the link is up, the power save the energy profile
		 * asks for: none in performance (frames arrive at once, ping
		 * ~12 ms), modem sleep in balanced and saver (the AP holds
		 * frames until the next DTIM beacon; the radio sleeps in
		 * between, which is most of the battery).  The association
		 * itself always runs with power save off (see above).
		 */
		ps = rssi = -1;
		memset(a, 0, sizeof a);
		a[0] = (ulong)&ps;
		wifi_callw((void*)esp_wifi_get_ps, a);
		memset(a, 0, sizeof a);
		a[0] = wifipswant() ? 1 : 0;	/* WIFI_PS_MIN_MODEM : WIFI_PS_NONE */
		r = (int)wifi_callw((void*)esp_wifi_set_ps, a);
		wifi_ps = a[0];
		wifi_psbl0 = wifi_ev_beaconlost;
		memset(a, 0, sizeof a);
		a[0] = (ulong)&rssi;
		wifi_callw((void*)esp_wifi_sta_get_rssi, a);
		print("wifi: up: ps was %d, set_ps(%s) -> 0x%ux; rssi %d\n", ps,
			wifi_ps ? "MIN_MODEM" : "NONE", (uint)r, rssi);
		etherwifi_up();
	}
	memset(&cfg, 0, sizeof cfg);
	return wifi_ev_connected != c0;
}

/*
 * Energy profile change (profile.c, wifipshook): modem sleep on or off
 * right away.  Before the radio starts there is nothing to do; the next
 * join reads profwifips() itself.
 */
static void
wifipsset(int on)
{
	extern int esp_wifi_set_ps(int);
	ulong a[6];
	int r;

	if(!wifi_inited || up == nil)
		return;
	on = on && wifipswant();
	if(on == wifi_ps)
		return;
	qlock(&wifictl);
	memset(a, 0, sizeof a);
	a[0] = on ? 1 : 0;	/* WIFI_PS_MIN_MODEM : WIFI_PS_NONE */
	r = (int)wifi_callw((void*)esp_wifi_set_ps, a);
	if(r == 0){
		wifi_ps = on;
		wifi_psbl0 = wifi_ev_beaconlost;
	}
	qunlock(&wifictl);
	print("wifi: set_ps(%s) -> 0x%ux (energy profile)\n", on ? "MIN_MODEM" : "NONE", (uint)r);
}

static int
wifi_never(void *a)
{
	USED(a);
	return 0;
}

/*
 * Light sleep, or the power about to go (sleep.c, devsquiet).  The access
 * point is told (disconnect) instead of being left to find out, and the
 * blob is idle when the clocks stop.  After the wake wifikeep joins the
 * same network again: it takes seconds, and the addresses of the IP stack
 * are kept.
 *
 * IDF asks for esp_wifi_stop() before a light sleep, which also turns the
 * radio off.  Stop and start again were never run on this port, so that
 * is `sleep stop' in the ctl file of the card until a device proves it.
 */
static int
wifi_isdown(void *a)
{
	USED(a);
	return !etherwifi_islink();
}

static void
wifioff(void)
{
	static Rendez rz;
	ulong a[6];
	int r, on;

	if(!wifi_inited)
		return;
	on = etherwifi_islink() || wifi_joining;
	if(on)
		wifi_want = 1;
	wifi_sleeping = 1;
	qlock(&wifictl);		/* a join sees wifi_sleeping and ends */
	if(waserror()){
		qunlock(&wifictl);
		nexterror();
	}
	if(on || etherwifi_islink()){
		memset(a, 0, sizeof a);
		wifi_callw((void*)esp_wifi_disconnect_internal, a);
		tsleep(&rz, wifi_isdown, nil, 100);
		for(r = 0; r < 5 && etherwifi_islink(); r++)
			tsleep(&rz, wifi_isdown, nil, 100);
	}
	if(wifi_sleepstop && wifi_phy == 1){
		memset(a, 0, sizeof a);
		r = (int)wifi_callw((void*)esp_wifi_stop, a);
		wifi_stopped = r == 0;
		print("wifi: esp_wifi_stop -> 0x%ux\n", (uint)r);
	}
	poperror();
	qunlock(&wifictl);
}

static void
wifion(void)
{
	ulong a[6];
	int r;

	wifi_sleeping = 0;
	if(wifi_stopped){
		memset(a, 0, sizeof a);
		r = (int)wifi_callw((void*)esp_wifi_start, a);
		print("wifi: esp_wifi_start -> 0x%ux\n", (uint)r);
		wifi_stopped = 0;
	}
	wifi_tries = 0;
	keepkick();
}

/*
 * One scan of every channel (the blob's ets_timers step the channels, the
 * MAC ISR takes the beacons; we sleep and count).  Fills aprec/napr and
 * returns the number of records; verbose prints them (the boot scan).
 */
static int
scanrun(int verbose)
{
	ulong a[6];
	ushort num;
	int r, i, tries, last, done0;
	uchar *rec;
	Rendez rz;

	/* a Rendez on the stack must start zeroed: round 8 slept on this
	 * one with stack garbage in its lock (key 4) -> lockloop panic */
	memset(&rz, 0, sizeof rz);
	napr = 0;
	done0 = wifi_ev_scandone;
	memset(a, 0, sizeof a);		/* config = nil, block = 0 */
	r = (int)wifi_callw((void*)esp_wifi_scan_start, a);
	if(verbose || r != 0)
		print("wifi: esp_wifi_scan_start(nil, 0) -> 0x%ux (%s)\n", (uint)r,
			r == 0 ? "ok" : "FAILED");
	if(r != 0)
		return 0;

	/*
	 * O scan e' assincrono: quem avanca os canais sao os ets_timer do
	 * blob (agora num kproc proprio, `wifi_timer_kproc`) e quem recebe
	 * os beacons e' a ISR do MAC.  Aqui so' dormimos e perguntamos o
	 * numero de APs -- o `tsleep` cede a CPU para o kproc do timer e
	 * para a ppTask.
	 */
	/* let the whole scan run (13 channels): round 20 read the list at
	 * the first AP and got 1 of the oracle's 5 */
	num = 0;
	last = -1;
	for(tries = 0; tries < 40; tries++){
		num = 0;
		memset(a, 0, sizeof a);
		a[0] = (ulong)&num;
		r = (int)wifi_callw((void*)esp_wifi_scan_get_ap_num, a);
		if(verbose && (tries == 0 || num != last || (tries % 10) == 0))
			print("wifi: scan_get_ap_num -> 0x%ux, %d APs (%d.%01ds)\n",
				(uint)r, (int)num, tries/10, (tries%10)*10);
		last = num;
		if(wifi_ev_scandone != done0)	/* SCAN_DONE: every channel seen */
			break;
		tsleep(&rz, wifi_never, nil, 100);
	}
	if(verbose)
		wpacb_report();
	if(num == 0)
		return 0;
	if(num > NAP)
		num = NAP;
	memset(aprec, 0, sizeof aprec);
	memset(a, 0, sizeof a);
	a[0] = (ulong)&num;
	a[1] = (ulong)aprec;
	r = (int)wifi_callw((void*)esp_wifi_scan_get_ap_records, a);
	if(r != 0)
		return 0;
	napr = num;
	if(!verbose)
		return num;
	print("wifi: scan_get_ap_records -> 0x%ux, %d APs\n", (uint)r, (int)num);
	for(i = 0; i < num; i++){
		rec = aprec + i*APRECSZ;
		print("wifi:   %d: ssid \"%.32s\" rssi %d channel %d auth %d\n",
			i, (char*)rec+AP_SSID, (int)(signed char)rec[AP_RSSI],
			(int)rec[39], (int)rec[AP_AUTH]);
	}
	return num;
}

static void
wifiscan_test(void)
{
	wifi_wsave_prepare();
	print("wifi: --- Phase C: scan (ppTask real + timer kproc) ---\n");
	/* round 2 froze here with no fault and no output: keep the PC
	 * profile on through the scan, so the 5 s / 10 s dumps say where
	 * the CPU is and whether the MAC interrupt is storming */
	wifi_prof_start();
	/* round 16 froze here with no fault: the watchdog of health.c, armed
	 * by now, turns that into a reset, and radioskip into one boot
	 * without the radio */
	/* the scan only: joining is user space's call (wmstart's autojoin
	 * writes essid/key/join to /net/ether0/clone) */
	if(scanrun(1) <= 0)
		print("wifi: 0 APs (ppTask/timers running; see the silence "
			"checklist in MERGE)\n");
}

/*
 * The ctl side of /net/ether0 (etherwifi.c), in Plan 9's style: the
 * messages go to /net/ether0/clone and ifstats lists the state and the
 * last scan (wifi_status).  Quotes as in tokenize(2).
 *   scan			a new scan (about 3 s)
 *   essid name		the network to join
 *   key passphrase	its passphrase (key with no argument: open network)
 *   wpa3 on|off		ask for SAE
 *   join [essid [key [wpa3]]]	set the above and (re)connect
 *   leave			disconnect
 *   roam on|off		move to a stronger AP of the network by itself (on)
 */
static void
wifisetnet(int nf, char **f)
{
	if(nf >= 1){
		if(strlen(f[0]) < 1 || strlen(f[0]) > 32)
			error("wifi: an essid is 1 to 32 bytes");
		strecpy(wessid, wessid+sizeof wessid, f[0]);
		wkey[0] = 0;
		wwpa3 = 0;
	}
	if(nf >= 2){
		if(strlen(f[1]) > 63)
			error("wifi: a key is at most 63 bytes");
		strecpy(wkey, wkey+sizeof wkey, f[1]);
	}
	if(nf >= 3)
		wwpa3 = strcmp(f[2], "wpa3") == 0 || strcmp(f[2], "on") == 0;
}

long
wifi_ctl(char *cmd)
{
	ulong a[6];
	char *f[5];
	int r, nf;

	if(!wifi_inited)
		error("wifi: radio not started");
	nf = tokenize(cmd, f, nelem(f));
	if(nf < 1)
		error("wifi: empty ctl message");
	qlock(&wifictl);
	if(waserror()){
		qunlock(&wifictl);
		nexterror();
	}
	if(strcmp(f[0], "scan") == 0){
		if(scanrun(0) <= 0)
			error("wifi: scan found nothing");
	}else if(strcmp(f[0], "essid") == 0 && nf == 2){
		wifisetnet(1, f+1);
	}else if(strcmp(f[0], "key") == 0 && nf <= 2){
		if(nf == 1)
			wkey[0] = 0;
		else{
			if(strlen(f[1]) > 63)
				error("wifi: a key is at most 63 bytes");
			strecpy(wkey, wkey+sizeof wkey, f[1]);
		}
	}else if(strcmp(f[0], "wpa3") == 0 && nf == 2){
		wwpa3 = strcmp(f[1], "on") == 0;
	}else if(strcmp(f[0], "join") == 0 && nf <= 4){
		wifisetnet(nf-1, f+1);
		wifi_want = 0;
		memset(a, 0, sizeof a);
		wifi_callw((void*)esp_wifi_disconnect_internal, a);
		if(!wificonnect(nil, 0, 4)){
			/* a sleep cut it short: the wake finishes it */
			if(wifi_sleeping)
				wifi_want = 1;
			error("wifi: join failed (see the console)");
		}
		wifi_want = 1;
		wifi_tries = 0;
		keepkick();
	}else if(strcmp(f[0], "leave") == 0 && nf == 1){
		wifi_want = 0;
		memset(a, 0, sizeof a);
		r = (int)wifi_callw((void*)esp_wifi_disconnect_internal, a);
		if(r != 0)
			error("wifi: disconnect failed");
		curssid[0] = 0;
	}else if(strcmp(f[0], "roam") == 0 && nf == 2){
		wifi_roamoff = strcmp(f[1], "off") == 0;
	}else if(strcmp(f[0], "sleep") == 0 && nf == 2){
		wifi_sleepstop = strcmp(f[1], "stop") == 0;
	}else
		error("wifi: ctl is scan, essid, key, wpa3, join, leave, roam on|off or sleep leave|stop");
	poperror();
	qunlock(&wifictl);
	return 0;
}

/*
 * wifikeep: the process that holds the network once user space joined it.
 *
 * The link is lost: join again at once, from here, with the addresses of
 * the IP stack and the connections as they are.  In a mesh this is an
 * everyday event, the access points send a station away to have it join a
 * better one.  User space only looks every two minutes, and asks for a
 * new address.  After the last of the delays below the network is taken
 * for gone, and user space looks for another one.
 *
 * The signal is weak: look for a stronger access point of the same
 * network and move to it (roam.c decides when and where).
 */
static int keepdelay[] = { 1, 2, 5, 10, 30 };	/* s, after each attempt */

static int	keepseen;	/* wifi_ev_connected of the association below */
static int	keeppolls;	/* readings of this association */

enum {
	Keepidle	= 60*1000,	/* nothing to hold */
	Steady		= 6,		/* readings: the link holds */
};

/* leave the AP we are on, and see its STA_DISCONNECTED */
static void
wifidrop(void)
{
	static Rendez rz;
	ulong a[6];
	int i;

	memset(a, 0, sizeof a);
	wifi_callw((void*)esp_wifi_disconnect_internal, a);
	for(i = 0; i < 6 && etherwifi_islink(); i++)
		tsleep(&rz, wifi_isdown, nil, 100);
}

/* the AP of our network in a new scan, not the last one, from min dBm up */
static uchar*
keepfind(int min)
{
	int i;

	if(scanrun(0) <= 0 || wifi_sleeping)
		return nil;
	i = roampick(aprec, napr, wessid, wkey[0] == 0, wwpa3, wifi_ev_bssid, min);
	return i < 0 ? nil : aprec + i*APRECSZ;
}

static int
keepjoin(uchar *rec)
{
	uchar bssid[6];

	if(rec == nil)
		return wificonnect(nil, 0, 1);
	memmove(bssid, rec+AP_BSSID, 6);
	return wificonnect(bssid, rec[AP_CHAN], 1);
}

/* no link; returns the ms to wait */
static int
keepdown(void)
{
	uchar *rec;
	int t;

	if(wifi_tries >= nelem(keepdelay))
		return Keepidle;
	t = wifi_tries++;
	print("wifi: link lost (reason %d): joining \"%s\" again, attempt %d\n",
		wifi_ev_reason, wessid, t+1);
	/*
	 * The AP that took us and sent us away within seconds does not want
	 * us: try another one first, however weak.
	 */
	rec = nil;
	if(t > 0 && keepseen == wifi_ev_connected && keeppolls < Steady)
		rec = keepfind(-127);
	if(wifi_sleeping)
		return Keepidle;
	if(keepjoin(rec)){
		wifi_nrejoin++;
		return RoamPoll*1000;
	}
	if(!wifi_sleeping)
		wifidrop();	/* a join still under way */
	if(wifi_tries >= nelem(keepdelay))
		print("wifi: \"%s\" is gone\n", wessid);
	return keepdelay[t]*1000;
}

/* associated */
static int
keepup(void)
{
	extern int esp_wifi_sta_get_rssi(int*);
	ulong a[6];
	uchar *rec;
	int rssi, r;

	if(keepseen != wifi_ev_connected){
		keepseen = wifi_ev_connected;
		keeppolls = 0;
		roamjoined(&roam);
	}
	if(++keeppolls >= Steady)
		wifi_tries = 0;
	rssi = 0;
	memset(a, 0, sizeof a);
	a[0] = (ulong)&rssi;
	wifi_callw((void*)esp_wifi_sta_get_rssi, a);
	if(!roampoll(&roam, rssi) || wifi_roamoff)
		return RoamPoll*1000;
	rec = keepfind(roam.avg + RoamGain);
	if(wifi_sleeping || !etherwifi_islink())
		return 0;
	if(rec == nil){
		roamresult(&roam, 0);
		return RoamPoll*1000;
	}
	print("wifi: roam: %d dBm here, %d dBm on channel %d\n",
		roam.avg, (int)(signed char)rec[AP_RSSI], (int)rec[AP_CHAN]);
	wifidrop();
	r = keepjoin(rec);
	roamresult(&roam, r);
	if(r)
		wifi_nroam++;
	return r ? RoamPoll*1000 : 0;	/* 0: keepdown, any AP */
}

static int
keepturn(void)
{
	int ms;

	qlock(&wifictl);
	if(waserror()){
		qunlock(&wifictl);
		nexterror();
	}
	if(!wifi_want || wifi_sleeping)
		ms = Keepidle;
	else if(etherwifi_islink())
		ms = keepup();
	else
		ms = keepdown();
	poperror();
	qunlock(&wifictl);
	return ms;
}

static int
keepready(void *a)
{
	USED(a);
	return wifi_kicked;
}

static void
wifikeep(void *a)
{
	int ms;

	USED(a);
	while(waserror())
		print("wifi: wifikeep: %s\n", up->env->errstr);
	for(;;){
		wifi_kicked = 0;
		ms = keepturn();
		if(ms > 0)
			tsleep(&wifi_keepr, keepready, nil, ms);
	}
}

/* `ssid rssi channel auth bssid' per AP, after the link state */
char*
wifi_status(char *p, char *e, int up)
{
	extern int esp_wifi_sta_get_rssi(int*);
	ulong a[6];
	uchar *rec;
	int i, rssi;

	rssi = 0;
	if(up){
		memset(a, 0, sizeof a);
		a[0] = (ulong)&rssi;
		wifi_callw((void*)esp_wifi_sta_get_rssi, a);
	}
	p = seprint(p, e, "ssid %s\n", up ? curssid : "");
	p = seprint(p, e, "rssi %d\n", rssi);
	p = seprint(p, e, "reason %d\n", wifi_ev_reason);
	if(up)
		p = seprint(p, e, "bssid %.2ux:%.2ux:%.2ux:%.2ux:%.2ux:%.2ux channel %d\n",
			wifi_ev_bssid[0], wifi_ev_bssid[1], wifi_ev_bssid[2],
			wifi_ev_bssid[3], wifi_ev_bssid[4], wifi_ev_bssid[5], wifi_ev_chan);
	p = seprint(p, e, "roam %s moves %lud rejoins %lud\n",
		wifi_roamoff ? "off" : "on", wifi_nroam, wifi_nrejoin);
	p = seprint(p, e, "ps %s phywakes %lud phytracks %lud beaconlost %d\n",
		wifi_ps ? "modem" : "none", phywakes, phytracks, wifi_ev_beaconlost);
	for(i = 0; i < napr; i++){
		rec = aprec + i*APRECSZ;
		p = seprint(p, e, "ap %d %d %d %.2ux:%.2ux:%.2ux:%.2ux:%.2ux:%.2ux %.32s\n",
			(int)(signed char)rec[AP_RSSI], (int)rec[39], (int)rec[AP_AUTH],
			rec[0], rec[1], rec[2], rec[3], rec[4], rec[5], (char*)rec+AP_SSID);
	}
	return p;
}

/*
 * Fase B/C, parte sincrona: set_mode + start.  Roda no boot (sem
 * scheduler), como na Fase B.  O start e' o primeiro ponto que depende da
 * PHY (register_chipv7_phy), e e' ele que arma as ISRs do MAC/BB.
 */
static void
wifibringup(void)
{
	ulong a[6];
	int r;
#if WIFIINT
	int ps;			/* PS de antes do spllo() do WIFIINT */
#endif

	print("wifi: --- Phase B: set_mode/start ---\n");
	if(wifi_phy == 0){
		print("wifi: WIFIPHY=0 (no PHY): start/scan skipped "
			"(expected in QEMU)\n");
		return;
	}
	if(wifi_phy == 2)
		wifi_fake_phy();

	wifi_probe_dump("pre-setmode");
	memset(a, 0, sizeof a);
	a[0] = WIFI_MODE_STA;
	r = (int)wifi_callw((void*)esp_wifi_set_mode, a);
	print("wifi: esp_wifi_set_mode(STA) -> 0x%ux (%s)\n", (uint)r,
		r == 0 ? "ok" : "FAILED");

	/* ultimo ponto com o console vivo antes do start: e' esta' a
	 * fotografia dos registradores do MAC/PHY que o log vai mostrar se
	 * o `hal_init` travar (o start nao volta para contar o resto) */
	wifi_probe_dump("pre-start");
	wifi_regdump("pre-start");
#if WIFIINT
	/*
	 * WIFIINT=1 (experimento, §91.5): o bring-up roda no boot com
	 * INTLEVEL=15, entao o tick de 100 Hz -- e o despejo de 5 s do
	 * WIFIPROF -- nao pode rodar enquanto o start gira.  Aqui as
	 * interrupcoes sao abertas so' em volta do start; se ele voltar, o
	 * PS original e' reposto.  Neste ponto do boot a unica linha
	 * ligada no INTENABLE e' a do clock (intrinit zera, clockinit
	 * liga uma): o blob so' arma MAC/BB por _set_intr/_ints_on, e o
	 * traco mostra que ele nao chega la' antes do hal_init.
	 */
	ps = spllo();
	print("wifi: WIFIINT: interrupts enabled at start (int=%d)\n",
		islo());
	memset(a, 0, sizeof a);
	r = (int)wifi_callw((void*)esp_wifi_start, a);
	splx(ps);
#else
	memset(a, 0, sizeof a);
	r = (int)wifi_callw((void*)esp_wifi_start, a);
#endif
	print("wifi: esp_wifi_start -> 0x%ux (%s)\n", (uint)r,
		r == 0 ? "ok" : "FAILED");
	wifi_probe_dump("post-start");
	wifi_regdump("post-start");
}



/* quais slots a vtable chamou de fato (contador por slot) */
static void
wifi_slots_report(void)
{
	int i, n;

	n = 0;
	for(i = 0; i < WIFI_OSI_NSLOTS; i++)
		if(wifi_osi_calls[i] != 0)
			n++;
	print("wifi: slots called = %d:", n);
	for(i = 0; i < WIFI_OSI_NSLOTS; i++)
		if(wifi_osi_calls[i] != 0)
			print(" %d(%lud)", i, (ulong)wifi_osi_calls[i]);
	print("\n");
	print("wifi: last slot = %d (%s)\n", wifi_osi_lastslot,
		wifi_osi_lastslot >= 0 ? wifi_osi_name[wifi_osi_lastslot] : "-");
}

void
wifishiminit(void)
{
	static wifi_osi_funcs_t bad;
	ulong a[6];
	int r, st;

	wifi_osi_init();
	wifi_config_init();
	/* referencia real (nao USED, que neste build e' vazio) para o
	 * --gc-sections nao descartar a tabela de roots */
	if(wifi_roots[0] == nil)
		wifi_osi_log("roots empty?");
	print("\nwifi: shim do WiFi -- vtable + link do blob\n");
	checklayout();

	/* 1) recusa: versao errada tem que dar 0x102, com log do blob */
	bad = g_wifi_osi_funcs;
	bad._version = 7;
	memset(a, 0, sizeof a);
	a[0] = (ulong)&bad;
	r = (int)wifi_callw((void*)wifi_osi_funcs_register, a);
	print("wifi: wrong version test -> 0x%ux (%s)\n", (uint)r,
		r == 0x102 ? "ok" : "UNEXPECTED");

	/* 2) magic errado: a versao ja' passou, entao o blob reclama do magic */
	bad = g_wifi_osi_funcs;
	bad._magic = 0;
	r = (int)wifi_callw((void*)wifi_osi_funcs_register, a);
	print("wifi: wrong magic test -> 0x%ux (%s)\n", (uint)r,
		r == 0x102 ? "ok" : "UNEXPECTED");

	/* 3) registro de verdade */
	r = wifi_shim_register(&g_wifi_osi_funcs);
	print("wifi: wifi_osi_funcs_register -> %d (%s)\n", r,
		r == 0 ? "ok" : "FAILED");

	/* 4) uma funcao pura do blob: o estado do init.  O valor inicial
	 * e' 1 (o .data do ieee80211_api.o tem 01000000 em
	 * .data.s_wifi_init_state): 0 seria "nunca inicializado" e nao e'
	 * o que o blob usa.  Importa que a chamada volte. */
	memset(a, 0, sizeof a);
	st = (int)wifi_callw((void*)wifi_get_init_state, a);
	print("wifi: wifi_get_init_state() -> %d (%s)\n", st,
		st == 1 ? "ok (the blob's initial state)" : "UNEXPECTED");

#ifdef WIFIKICK
	/* Experimento: o MAC esta' "desabilitado" (0x60033c00 bits 4..7,
	 * o mesmo registrador que hal_enable_mac/hal_disable_mac usam)?
	 * Limpa os bits antes do start e mostra o antes/depois. */
	{
		ulong c0, d10, d14;

		c0 = *(volatile ulong*)0x60033c00;
		d10 = *(volatile ulong*)0x60033d10;
		d14 = *(volatile ulong*)0x60033d14;
		wifi_osi_log("kick: c00=%p d10=%p d14=%p", (void*)c0,
			(void*)d10, (void*)d14);
		*(volatile ulong*)0x60033c00 = c0 & ~0xF0UL;
		wifi_osi_log("kick: c00 pos=%p",
			(void*)*(volatile ulong*)0x60033c00);
	}
#endif
	/* 5) WIFI>=2: the real init, as far as it gets */
#if WIFI >= 2
	/*
	 * P0 (§91): o power-up do modem tem que vir ANTES do init do blob,
	 * como no `esp_wifi_init()` do IDF/NuttX.  Depois dele a sonda le'
	 * os registradores de volta: se o DIG_PWC/DIG_ISO nao aceitarem a
	 * escrita, o problema e' anterior ao blob.
	 */
	{
		extern int wifi_osi_lastslot;
		faultslot = &wifi_osi_lastslot;
	}
	print("wifi: --- Phase P0: modem power-up ---\n");
	wifi_power_domain_on();
	wifi_probe_dump("post-powerup");
	wifi_regdump("post-powerup");

	wifi_osi_log("calling esp_wifi_init_internal (config %d words)",
		CFG_WORDS);
	/*
	 * Liga o perfil (WIFIPROF) ANTES do init: o despejo de 5 s do
	 * wifiprof.c e' a sonda "depois".  Ele so' sai se o tick rodar, e
	 * no contexto de boot as interrupcoes estao mascaradas
	 * (INTLEVEL=15) -- quem as abre em volta do start e' o WIFIINT
	 * (§91.5).  Sem WIFIINT, o console mostra so' as sondas "antes"
	 * (pos-powerup, pre-setmode, pre-start); com ele, o despejo de
	 * 5 s/10 s traz as mesmas leituras durante a parada.
	 */
	/*
	 * A fault in init/start resets the board and leaves the register
	 * record in RTC memory (round 27 printed "!2" here and the console
	 * died).  The next boot prints the record and skips the radio, so
	 * the shell still comes up.
	 */
	if(radioskip){
		wifi_osi_log("init skipped: the previous boot crashed starting it, or this is a safe boot");
		return;
	}
	radioinit = 1;
	wifi_prof_start();
	memset(a, 0, sizeof a);
	a[0] = (ulong)wifi_init_config;
	r = (int)wifi_callw((void*)esp_wifi_init_internal, a);
	wifi_osi_log("esp_wifi_init_internal -> 0x%ux", (uint)r);
	wifi_inited = r == 0;
	if(wifi_inited){
		wifipshook = wifipsset;
		sleephook("wifi", wifioff, wifion);
	}
	{
		extern int wpa_selftest(void);
		wpa_selftest();
	}
	wifi_probe_dump("post-init");
#if WIFI >= 3
	/* IDF's esp_supplicant_init registers the supplicant here; the RX
	 * path dereferences the table (wpacb.S) */
	if(r == 0){
		memset(a, 0, sizeof a);
		a[0] = (ulong)wpacb_funcs;
		r = (int)wifi_callw((void*)esp_wifi_register_wpa_cb_internal, a);
		wifi_osi_log("esp_wifi_register_wpa_cb_internal(stubs) -> 0x%ux", (uint)r);
		r = 0;
	}
	/* set_mode/start at boot; the silence stops after _event_post
	 * (docs/port-plan.md §88/§89). */
	if(r == 0)
		wifibringup();
	wifi_prof_stop();
	wifi_probe_dump("end");
#endif
	radioinit = 0;
#else
	/* WIFI=1 is the Phase A shim only: no init call, so the link stays
	 * at the minimum blob pull and the hardware image does not change. */
	if(wifi_init_config[CFG_MAGIC] != WIFI_INIT_CONFIG_MAGIC)
		wifi_osi_log("config: wrong magic");
#endif
	wifi_slots_report();
}




/*
 * Fase C: chamada do kdemoproc (main.c) quando o scheduler ja' existe.
 *
 *  1. cria os kprocs que o blob pediu no boot (a ppTask) e o kproc dos
 *     ets_timer (o papel da "esp_timer task" do IDF);
 *  2. roda o autoteste do chaveamento em janela (wifi/blocktest.c);
 *  3. se ha' radio (WIFIPHY!=0), dispara o scan e lista os APs.
 *
 * Por que aqui e nao no boot: criar kproc e dormir (`sleep`/`tsleep`)
 * exige processo e scheduler; no boot `up == nil`.
 */
void
wifi_afterboot(void)
{
#if WIFI >= 3
	static int done;
	int n;

	if(done)
		return;
	done = 1;
	/*
	 * Sonda "depois" com o sistema vivo (scheduler, tick e ppTask
	 * rodando): e' a leitura que prova se o MAC/WDEV continuam
	 * respondendo depois do bring-up.  No silencio que trava no
	 * `hal_init` (contexto de boot) esta linha nunca sai -- a ultima
	 * sonda do console e' a `pre-start`.
	 */
	wifi_probe_dump("post-boot");
	{
		extern void wifi_spill_bootcheck(void);
		wifi_spill_bootcheck();
	}
	wifi_start_tasks();
	print("wifi: --- Phase C: ppTask/timer kprocs started ---\n");
	wifi_blocktest();
	if(wifi_phy == 0){
		/* da' tempo da ppTask chegar no _queue_recv e bloquear */
		static Rendez rz;

		tsleep(&rz, wifi_never, nil, 300);
		print("wifi: WIFIPHY=0: scan does not run in QEMU (no radio); "
			"ppTask blocked=%d\n", wifi_block_count);
		if(wifi_block_count > 0){
			wifi_test_wake();
			tsleep(&rz, wifi_never, nil, 200);
			print("wifi: ppTask wake: %d woken, %d blocks\n",
				wifi_block_wakes, wifi_block_count);
		}
		wifi_task_dump();
	}else if(radioskip)
		print("wifi: scan skipped: the previous boot crashed starting it, or this is a safe boot\n");
	else{
		radioinit = 1;	/* a fault in the scan resets; the record
					 * is printed at the next boot */
		wifiscan_test();
		radioinit = 0;
		kproc("wifikeep", wifikeep, nil, 0);
	}
	n = 0;
	{
		int i;

		for(i = 0; i < WIFI_OSI_NSLOTS; i++)
			if(wifi_osi_calls[i] != 0)
				n++;
	}
	print("wifi: Phase C: %d slots, %d blocks (%d woken), "
		"%d timer turns, last slot %d (%s)\n",
		n, wifi_block_count, wifi_block_wakes, wifi_timer_ticks,
		wifi_osi_lastslot,
		wifi_osi_lastslot >= 0 ? wifi_osi_name[wifi_osi_lastslot] : "-");
#endif
}
