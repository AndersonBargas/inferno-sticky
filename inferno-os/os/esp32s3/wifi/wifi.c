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

/* API do blob (ABI windowed: chamar so' por wifi_callw) */
extern int	esp_wifi_init_internal(void*);
extern int	esp_wifi_deinit_internal(void*);
extern void	esp_wifi_start(void);
extern void	esp_wifi_scan_start(void);
extern void	esp_wifi_connect_internal(void);
extern void	esp_wifi_set_config(void);
extern int	wifi_get_init_state(void);
extern int	wifi_osi_funcs_register(wifi_osi_funcs_t*);

extern ulong	wifi_callw(void *fn, ulong *args);
extern int	wifi_shim_register(wifi_osi_funcs_t*);
extern int	wifi_osi_implcount(void);
extern void	wifi_osi_init(void);
extern void	wifi_osi_log(char *fmt, ...);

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

	WIFI_INIT_CONFIG_MAGIC = 0x2F3F4F5F,
};

static uint wifi_init_config[CFG_WORDS];

static void
wifi_config_init(void)
{
	memset(wifi_init_config, 0, sizeof wifi_init_config);
	wifi_init_config[CFG_OSI] = (uint)&g_wifi_osi_funcs;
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
static void
checklayout(void)
{
	/* typedefs em osi.h ja quebram o build se mudar; aqui so' o log */
	if(sizeof(wifi_osi_funcs_t) != 480 ||
	   offsetof(wifi_osi_funcs_t, _magic) != 0x1dc ||
	   offsetof(wifi_osi_funcs_t, _wifi_zalloc) != 0x174){
		wifi_osi_log("LAYOUT ERRADO: sizeof=%lud magic@%d zalloc@%d",
			(ulong)sizeof(wifi_osi_funcs_t),
			(int)offsetof(wifi_osi_funcs_t, _magic),
			(int)offsetof(wifi_osi_funcs_t, _wifi_zalloc));
		return;
	}
	wifi_osi_log("vtable: %d slots, %lud B, versao %d, magic %08ux @+0x1dc "
		"(_wifi_zalloc @+0x174), %d slots implementados",
		WIFI_OSI_NSLOTS, (ulong)sizeof(wifi_osi_funcs_t),
		WIFI_OSI_VERSION, (uint)WIFI_OSI_MAGIC, wifi_osi_implcount());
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
		wifi_osi_log("roots vazias?");
	print("\nwifi: shim (Fase A) -- vtable + link do blob\n");
	checklayout();

	/* 1) recusa: versao errada tem que dar 0x102, com log do blob */
	bad = g_wifi_osi_funcs;
	bad._version = 7;
	memset(a, 0, sizeof a);
	a[0] = (ulong)&bad;
	r = (int)wifi_callw((void*)wifi_osi_funcs_register, a);
	print("wifi: teste versao errada -> 0x%ux (%s)\n", (uint)r,
		r == 0x102 ? "ok" : "INESPERADO");

	/* 2) magic errado: a versao ja' passou, entao o blob reclama do magic */
	bad = g_wifi_osi_funcs;
	bad._magic = 0;
	r = (int)wifi_callw((void*)wifi_osi_funcs_register, a);
	print("wifi: teste magic errado -> 0x%ux (%s)\n", (uint)r,
		r == 0x102 ? "ok" : "INESPERADO");

	/* 3) registro de verdade */
	r = wifi_shim_register(&g_wifi_osi_funcs);
	print("wifi: wifi_osi_funcs_register -> %d (%s)\n", r,
		r == 0 ? "ok" : "FALHOU");

	/* 4) uma funcao pura do blob: o estado do init.  O valor inicial
	 * e' 1 (o .data do ieee80211_api.o tem 01000000 em
	 * .data.s_wifi_init_state): 0 seria "nunca inicializado" e nao e'
	 * o que o blob usa.  Importa que a chamada volte. */
	memset(a, 0, sizeof a);
	st = (int)wifi_callw((void*)wifi_get_init_state, a);
	print("wifi: wifi_get_init_state() -> %d (%s)\n", st,
		st == 1 ? "ok (estado inicial do blob)" : "INESPERADO");

	/* 5) WIFI=2: o init de verdade, ate' onde ele chegar */
#if WIFI >= 2
	wifi_osi_log("chamando esp_wifi_init_internal (config %d palavras)",
		CFG_WORDS);
	memset(a, 0, sizeof a);
	a[0] = (ulong)wifi_init_config;
	r = (int)wifi_callw((void*)esp_wifi_init_internal, a);
	wifi_osi_log("esp_wifi_init_internal -> 0x%ux", (uint)r);
#else
	if(wifi_init_config[CFG_MAGIC] != WIFI_INIT_CONFIG_MAGIC)
		wifi_osi_log("config: magic errado");
#endif
	/* quais slots a vtable chamou de fato (contador por slot) */
	{
		int i, n;

		n = 0;
		for(i = 0; i < WIFI_OSI_NSLOTS; i++)
			if(wifi_osi_calls[i] != 0)
				n++;
		print("wifi: slots chamados = %d:", n);
		for(i = 0; i < WIFI_OSI_NSLOTS; i++)
			if(wifi_osi_calls[i] != 0)
				print(" %d(%lud)", i, (ulong)wifi_osi_calls[i]);
		print("\n");
	}
	print("wifi: ultimo slot = %d (%s)\n", wifi_osi_lastslot,
		wifi_osi_lastslot >= 0 ? wifi_osi_name[wifi_osi_lastslot] : "-");
}
