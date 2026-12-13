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

/*
 * Fase B (WIFI=3): esp_wifi_set_mode + esp_wifi_start + esp_wifi_scan_start
 * e a leitura dos APs.  Com `wifi_impersonate` (osi.c) o processo que
 * chama se apresenta como a task do WiFi e o blob processa os ioctls no
 * proprio chamador (`current_task_is_wifi_task` -> caminho sincrono), sem
 * fila da ppTask.  Cada passo imprime o codigo de retorno para o log
 * dizer onde parou; o scan em si depende da PHY (WIFIPHY) e dos timers.
 *
 * `wifi_ap_record_t` (IDF 5.5): bssid[6] em +0, ssid[33] em +6, primary
 * em +39, second em +40, rssi (int8) em +44, authmode em +48.  O struct
 * tem ~92 B; usamos 128 por registro para nao depender de padding.
 */
enum {
	WIFI_MODE_NULL	= 0,
	WIFI_MODE_STA	= 1,
	APRECSZ		= 128,
	NAP		= 16,
	AP_SSID		= 6,
	AP_RSSI		= 44,
	AP_AUTH		= 48,
};

static uchar	aprec[NAP*APRECSZ];

static int
wifi_never(void *a)
{
	USED(a);
	return 0;
}

static void
wifiscan_test(void)
{
	ulong a[6];
	ushort num;
	int r, i, tries;
	uchar *rec;
	Rendez rz;

	wifi_wsave_prepare();
	print("wifi: --- Fase C: scan (ppTask real + timer kproc) ---\n");
	memset(a, 0, sizeof a);		/* config = nil, block = 0 */
	r = (int)wifi_callw((void*)esp_wifi_scan_start, a);
	print("wifi: esp_wifi_scan_start(nil, 0) -> 0x%ux (%s)\n", (uint)r,
		r == 0 ? "ok" : "FALHOU");
	USED(r);

	/*
	 * O scan e' assincrono: quem avanca os canais sao os ets_timer do
	 * blob (agora num kproc proprio, `wifi_timer_kproc`) e quem recebe
	 * os beacons e' a ISR do MAC.  Aqui so' dormimos e perguntamos o
	 * numero de APs -- o `tsleep` cede a CPU para o kproc do timer e
	 * para a ppTask.
	 */
	num = 0;
	for(tries = 0; tries < 60; tries++){
		num = 0;
		memset(a, 0, sizeof a);
		a[0] = (ulong)&num;
		r = (int)wifi_callw((void*)esp_wifi_scan_get_ap_num, a);
		if(tries == 0 || num != 0 || (tries % 10) == 0)
			print("wifi: scan_get_ap_num -> 0x%ux, %d APs (%d.%01ds)\n",
				(uint)r, (int)num, tries/10, (tries%10)*10);
		if(num != 0)
			break;
		tsleep(&rz, wifi_never, nil, 100);
	}
	if(num == 0){
		print("wifi: 0 APs (ppTask/timers rodando; ver o roteiro de "
			"silencio no MERGE)\n");
		return;
	}
	if(num > NAP)
		num = NAP;
	memset(aprec, 0, sizeof aprec);
	memset(a, 0, sizeof a);
	a[0] = (ulong)&num;
	a[1] = (ulong)aprec;
	r = (int)wifi_callw((void*)esp_wifi_scan_get_ap_records, a);
	print("wifi: scan_get_ap_records -> 0x%ux, %d APs\n", (uint)r, (int)num);
	for(i = 0; i < num; i++){
		rec = aprec + i*APRECSZ;
		print("wifi:   %d: ssid \"%.32s\" rssi %d canal %d auth %d\n",
			i, (char*)rec+AP_SSID, (int)(signed char)rec[AP_RSSI],
			(int)rec[39], (int)rec[AP_AUTH]);
	}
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

	print("wifi: --- Fase B: set_mode/start ---\n");
	if(wifi_phy == 0){
		print("wifi: WIFIPHY=0 (sem PHY): start/scan pulados "
			"(esperado no QEMU)\n");
		return;
	}
	if(wifi_phy == 2)
		wifi_fake_phy();

	memset(a, 0, sizeof a);
	a[0] = WIFI_MODE_STA;
	r = (int)wifi_callw((void*)esp_wifi_set_mode, a);
	print("wifi: esp_wifi_set_mode(STA) -> 0x%ux (%s)\n", (uint)r,
		r == 0 ? "ok" : "FALHOU");

	memset(a, 0, sizeof a);
	r = (int)wifi_callw((void*)esp_wifi_start, a);
	print("wifi: esp_wifi_start -> 0x%ux (%s)\n", (uint)r,
		r == 0 ? "ok" : "FALHOU");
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
	print("wifi: slots chamados = %d:", n);
	for(i = 0; i < WIFI_OSI_NSLOTS; i++)
		if(wifi_osi_calls[i] != 0)
			print(" %d(%lud)", i, (ulong)wifi_osi_calls[i]);
	print("\n");
	print("wifi: ultimo slot = %d (%s)\n", wifi_osi_lastslot,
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
		wifi_osi_log("roots vazias?");
	print("\nwifi: shim do WiFi -- vtable + link do blob\n");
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
	wifi_osi_log("chamando esp_wifi_init_internal (config %d palavras)",
		CFG_WORDS);
	memset(a, 0, sizeof a);
	a[0] = (ulong)wifi_init_config;
	r = (int)wifi_callw((void*)esp_wifi_init_internal, a);
	wifi_osi_log("esp_wifi_init_internal -> 0x%ux", (uint)r);
#if WIFI >= 3
	/* set_mode/start at boot; the silence stops after _event_post
	 * (docs/port-plan.md §88/§89). */
	if(r == 0)
		wifibringup();
#endif
#else
	/* WIFI=1 is the Phase A shim only: no init call, so the link stays
	 * at the minimum blob pull and the hardware image does not change. */
	if(wifi_init_config[CFG_MAGIC] != WIFI_INIT_CONFIG_MAGIC)
		wifi_osi_log("config: magic errado");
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
	wifi_start_tasks();
	print("wifi: --- Fase C: ppTask/timer kprocs iniciados ---\n");
	wifi_blocktest();
	if(wifi_phy == 0){
		/* da' tempo da ppTask chegar no _queue_recv e bloquear */
		static Rendez rz;

		tsleep(&rz, wifi_never, nil, 300);
		print("wifi: WIFIPHY=0: scan nao roda no QEMU (sem radio); "
			"ppTask bloqueada=%d\n", wifi_block_count);
		if(wifi_block_count > 0){
			wifi_test_wake();
			tsleep(&rz, wifi_never, nil, 200);
			print("wifi: wake da ppTask: %d acordadas, %d bloqueios\n",
				wifi_block_wakes, wifi_block_count);
		}
		wifi_task_dump();
	}else
		wifiscan_test();
	n = 0;
	{
		int i;

		for(i = 0; i < WIFI_OSI_NSLOTS; i++)
			if(wifi_osi_calls[i] != 0)
				n++;
	}
	print("wifi: Fase C: %d slots, %d bloqueios (%d acordadas), "
		"%d voltas do timer, ultimo slot %d (%s)\n",
		n, wifi_block_count, wifi_block_wakes, wifi_timer_ticks,
		wifi_osi_lastslot,
		wifi_osi_lastslot >= 0 ? wifi_osi_name[wifi_osi_lastslot] : "-");
#endif
}
