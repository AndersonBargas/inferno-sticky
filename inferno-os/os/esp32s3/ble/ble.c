/*
 * ble/ble.c -- the ESP32-S3 Bluetooth LE controller, bare metal, as #b.
 *
 * The S3 runs Espressif's C3-family BLE controller: libbtdm_app.a (the
 * link layer and HCI, most of it patches over the controller in ROM) and
 * libbtbb.a (the baseband).  Like the WiFi blob, it imports no FreeRTOS:
 * every OS service goes through one table, `struct osi_funcs_t` of IDF's
 * components/bt/controller/esp32c3/bt.c, handed over by
 * btdm_osi_funcs_register().  ble/gen.py generates our copy of that table
 * (btosi_vtable.c) and one windowed->call0 trampoline per slot
 * (btosi_stubs.S); this file implements the slots that are BLE-specific
 * and reuses the WiFi shim (wifi/osi.c) for the rest: semaphores,
 * mutexes, queues, tasks and the window-saving block (wifi/osi_block.c)
 * are the same primitives with the same contract.
 *
 * What the controller gives back is plain HCI over IDF's "VHCI": we hand
 * it a command or ACL packet with API_vhci_host_send_packet() and it
 * calls notify_host_recv() with each event or ACL packet.  There is no
 * host stack in the kernel.  The device is the HCI byte pipe, and the
 * Bluetooth host (GAP, L2CAP, ATT/GATT) is Limbo, in user space:
 *
 *	#b/hci		read: one H4 packet per read (type byte first:
 *			0x04 event, 0x02 ACL); write: one H4 packet per
 *			write (0x01 command, 0x02 ACL).  One opener.
 *	#b/hcictl	write "on" to bring the controller up (it is off at
 *			boot); read: state, version, address, counters.
 *
 * Bring-up order, from esp_bt_controller_init()/enable() of IDF v5.5.6:
 *	BT power domain (+ the shared WiFi/BT one when WiFi is not up),
 *	btdm_controller_rom_data_init, btdm_osi_funcs_register,
 *	BT module reset, low-power clock = main XTAL / 40 (no modem sleep),
 *	btdm_controller_init(cfg), PHY on, pll track off,
 *	btdm_controller_enable(BLE), coex_pti_v2, VHCI callbacks.
 * Every blob call runs in the `bthost` kproc, which owns a window save
 * area, so a slot that blocks inside the blob can sleep there.
 *
 * Known limits (docs/ble.md): no software coexistence with WiFi (IDF's
 * libcoexist is not linked; both radios share the RF by the hardware
 * arbiter only), no modem sleep, no way to turn the controller off
 * without a reboot.
 */

#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"
#include "ureg.h"
#include "btosi.h"

/* ---- the WiFi shim we share (wifi/osi.c, wifi/osi_block.c) ---------- */
extern ulong	wifi_callw(void *fn, ulong *args);
extern void	wifi_osi_log(char *fmt, ...);
extern int	wifi_wsave_prepare(void);
extern int	wifi_phy;
extern int	wifi_phy_isup(void);
extern void	osi_phy_enable(void);
extern int	osi_read_mac(uchar *mac, uint type);
extern int	osi_semphr_take(void *sem, uint ticks);
extern int	osi_semphr_give(void *sem);
extern int	osi_queue_send(void *q, void *item, uint ticks);
extern int	osi_queue_recv(void *q, void *item, uint ticks);
extern void*	osi_malloc(ulong n);
extern void	osi_free(void *p);
extern int	nopreempt;
extern uvlong	clockus64(void);

/* ---- the controller (ABI windowed: call only through wifi_callw) ---- */
extern int	btdm_osi_funcs_register(void*);
extern int	btdm_controller_init(void*);
extern int	btdm_controller_enable(int);
extern void	btdm_controller_rom_data_init(void);
extern char*	btdm_controller_get_compile_version(void);
extern int	btdm_lpclk_select_src(uint);
extern int	btdm_lpclk_set_div(uint);
extern void	sdk_config_extend_set_pll_track(int);
extern void	coex_pti_v2(void);
extern int	API_vhci_host_check_send_available(void);
extern void	API_vhci_host_send_packet(uchar*, ushort);
extern int	API_vhci_host_register_callback(void*);
extern void	ble_base_funcs_reset(void);
extern void	ble_42_adv_funcs_reset(void);
extern void	ble_ext_adv_funcs_reset(void);
extern void	ble_dtm_funcs_reset(void);
extern void	ble_scan_funcs_reset(void);
extern void	ble_ext_scan_funcs_reset(void);
extern void	ble_enc_funcs_reset(void);
extern void	ble_init_funcs_reset(void);
extern void	ble_con_funcs_reset(void);
extern void	ble_min_conn_interval_enable(ushort);

/* ble/btcfg.c (ble/gencfg.py): BT_CONTROLLER_INIT_CONFIG_DEFAULT() */
extern const uchar	btcfg[];
extern const int	btcfgsize;

/* ble/vhcicb.S: windowed entry points for the two VHCI callbacks */
extern void	bt_vhci_avail_w(void);
extern void	bt_vhci_recv_w(void);

enum {
	ESP_BT_MODE_BLE	= 1,
	OSI_BLOCKING	= 0xffffffff,
	MS2TICK		= 10,		/* HZ=100 */
	MHZ_XTAL	= 40,

	/* registers (soc/esp32s3/register/soc/{syscon,rtc_cntl}_reg.h) */
	SYSCON_BASE	= 0x60026000,
	WIFI_CLK_EN	= 0x14,
	WIFI_RST_EN	= 0x18,
	CLK_BT_COMMON	= 0x78078F,	/* SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M */
	MODEM_RESET	= 0x2A1F,	/* MODEM_RESET_FIELD_WHEN_PU */
	BT_RESET	= 0x3E08,	/* BTBB|RW_BTMAC|RW_BTLP|*_REG_RST */
	RTC_BASE	= 0x60008000,
	RTC_DIG_PWC	= 0x90,
	RTC_DIG_ISO	= 0x94,
	WIFI_FORCE_PD	= 1<<17,
	WIFI_FORCE_ISO	= 1<<28,
	BT_FORCE_PD	= 1<<11,
	BT_FORCE_ISO	= 1<<22,

	/* interrupts: the free level-1 CPU lines (intr.c: Level1Mask; the
	 * WiFi blob takes 0 and 4, the clock 1, the UART 13) */
	NBTINTR		= 4,
	INTRMAGIC	= 0x42544952,	/* 'BTIR' */

	/* received packets, length-prefixed in a ring */
	RXRING		= 8*1024,
	TXMAX		= 1024+4,	/* the largest ACL packet we send */
	NTXQ		= 8,
	IMAGIC		= 0x42544d49,	/* 'BTMI': internal allocation header */
	INTRES		= 2*1024,	/* SRAM kept free; mem.h holds the stacks back for us */
};

#define SYSCON(r)	(*(volatile ulong*)(SYSCON_BASE + (r)))
#define RTCCNTL(r)	(*(volatile ulong*)(RTC_BASE + (r)))

enum {
	Soff,
	Sstarting,
	Son,
	Sfailed,
};
static char *btstatename[] = { "off", "starting", "on", "failed" };

static int	btstate;
static char	bterr[64];
static char	btversion[64];
static uchar	btaddr[6];
static QLock	btctl;

static ulong	nrx, ntx, nrxdrop, ntxbusy, nisr, nimalloc, npmalloc;
static ulong	imbytes, pmbytes;

/* ---- small helpers -------------------------------------------------- */
static ulong
callw0(void *fn)
{
	ulong a[6];

	memset(a, 0, sizeof a);
	return wifi_callw(fn, a);
}

static ulong
callw1(void *fn, ulong x)
{
	ulong a[6];

	memset(a, 0, sizeof a);
	a[0] = x;
	return wifi_callw(fn, a);
}

static ulong
callw2(void *fn, ulong x, ulong y)
{
	ulong a[6];

	memset(a, 0, sizeof a);
	a[0] = x;
	a[1] = y;
	return wifi_callw(fn, a);
}

static void
bwakeup(Rendez *r)
{
	int s;

	/* no preemption from a wakeup inside a blob call (see wwakeup in
	 * wifi/osi.c): the switch would happen under windowed frames */
	s = splhi();
	nopreempt++;
	wakeup(r);
	nopreempt--;
	splx(s);
}

static uint
ms2ticks(uint ms)
{
	if(ms == OSI_BLOCKING)
		return ~0U;
	if(ms == 0)
		return 0;
	return (ms + MS2TICK - 1) / MS2TICK;
}

/* ---- the slots that are not WiFi's (see ble/gen.py IMPL) ------------ */
void
bt_noop(void)
{
}

int
bt_zero(void)
{
	return 0;
}

int
bt_one(void)
{
	return 1;
}

void*
bt_stub_null(void)
{
	int s = bt_osi_lastslot;

	if(s >= 0 && s < BT_OSI_NSLOTS)
		wifi_osi_log("ble: slot %d %s: stub (returns 0)", s, bt_osi_name[s]);
	return nil;
}

/* global_intr_disable/restore take and return nothing: nest them */
static int	gnest;
static ulong	gsave;

void
bt_global_intr_disable(void)
{
	ulong s;

	s = splhi();
	if(gnest++ == 0)
		gsave = s;
}

void
bt_global_intr_restore(void)
{
	if(gnest <= 0){
		gnest = 0;
		return;
	}
	if(--gnest == 0)
		splx(gsave);
}

int
bt_semphr_take(void *sem, uint ms)
{
	return osi_semphr_take(sem, ms2ticks(ms));
}

int
bt_semphr_take_from_isr(void *sem, void *hptw)
{
	if(hptw != nil)
		*(int*)hptw = 0;
	return osi_semphr_take(sem, 0);
}

int
bt_semphr_give_from_isr(void *sem, void *hptw)
{
	if(hptw != nil)
		*(int*)hptw = 0;
	return osi_semphr_give(sem);
}

int
bt_queue_send(void *q, void *item, uint ms)
{
	return osi_queue_send(q, item, ms2ticks(ms));
}

int
bt_queue_recv(void *q, void *item, uint ms)
{
	return osi_queue_recv(q, item, ms2ticks(ms));
}

int
bt_queue_recv_from_isr(void *q, void *item, void *hptw)
{
	if(hptw != nil)
		*(int*)hptw = 0;
	return osi_queue_recv(q, item, 0);
}

/*
 * _malloc_internal: IDF gives the controller internal, DMA-capable RAM
 * (BLE_CONTROLLER_MALLOC_CAPS); the baseband reaches its exchange memory
 * by DMA, and PSRAM is not on that bus.  Take it from SRAM (xalloc bank
 * 0; KSTACKDRAMRES in mem.h keeps the kernel stacks from using it up)
 * and fall back to PSRAM with a count, so a shortfall shows up in
 * #b/hcictl instead of as a silent fault.  It is not harmless: on the
 * board, with the exchange memory in PSRAM, every advertising report
 * arrived with a zero address and no data.
 */
void*
bt_malloc_internal(ulong n)
{
	ulong *p;

	if(n == 0)
		n = 1;
	p = xallocbank0(n + 8, INTRES);
	if(p != nil){
		nimalloc++;
		imbytes += n;
		p[0] = IMAGIC;
		p[1] = n;
		return p + 2;
	}
	npmalloc++;
	pmbytes += n;
	wifi_osi_log("ble: malloc_internal(%lud): no SRAM left, PSRAM", n);
	return osi_malloc(n);
}

void
bt_free(void *v)
{
	ulong *p;

	if(v == nil)
		return;
	p = (ulong*)v - 2;
	if((ulong)v >= 0x3FC88000 && (ulong)v < 0x3FD00000 && p[0] == IMAGIC){
		p[0] = 0;
		imbytes -= p[1];
		xfree(p);
		return;
	}
	osi_free(v);
}

int
bt_read_efuse_mac(uchar *mac)
{
	return osi_read_mac(mac, 2);	/* ESP_MAC_BT: base + 2 */
}

/*
 * Low-power clock: main XTAL divided to 1 MHz, as IDF does with modem
 * sleep off (btdm_low_power_mode_init): one lp cycle is 1 us, in the
 * Q19 fixed point the controller uses (RTC_CLK_CAL_FRACT).
 */
enum { LPFRAC = 19 };
static ulong	lpcycle_us = 1UL << LPFRAC;

uint
bt_lpcycles_2_hus(uint cycles, uint *error_corr)
{
	uvlong corr, res;

	corr = error_corr == nil ? 0 : *error_corr;
	res = (uvlong)lpcycle_us * cycles * 2;
	corr += res;
	res = corr >> LPFRAC;
	corr -= res << LPFRAC;
	if(error_corr != nil)
		*error_corr = (uint)corr;
	return (uint)res;
}

uint
bt_hus_2_lpcycles(uint hus)
{
	uvlong cycles;

	cycles = ((uvlong)hus << LPFRAC) / lpcycle_us;
	cycles >>= 1;
	return (uint)cycles;
}

void
bt_delay_us(uint us)
{
	microdelay(us);
}

vlong
bt_get_time_us(void)
{
	return (vlong)clockus64();
}

void
bt_assert(void)
{
	wifi_osi_log("ble: controller assert (slot %d)", bt_osi_lastslot);
	snprint(bterr, sizeof bterr, "controller assert");
	btstate = Sfailed;
}

/*
 * The controller calls this once its ROM tables are in place: switch on
 * the feature sets our configuration has (btdm_funcs_table_ready_wrapper
 * in bt.c, with BLE_50, ADV, DTM, SCAN, SMP and MASTER on, CCA off).
 */
void
bt_rom_table_ready(void)
{
	callw1((void*)ble_min_conn_interval_enable, 3);	/* 3.75 ms */
	callw0((void*)ble_base_funcs_reset);
	callw0((void*)ble_42_adv_funcs_reset);
	callw0((void*)ble_ext_adv_funcs_reset);
	callw0((void*)ble_dtm_funcs_reset);
	callw0((void*)ble_scan_funcs_reset);
	callw0((void*)ble_ext_scan_funcs_reset);
	callw0((void*)ble_enc_funcs_reset);
	callw0((void*)ble_init_funcs_reset);
	callw0((void*)ble_con_funcs_reset);
}

/* ---- interrupts ----------------------------------------------------- */
typedef struct Btintr Btintr;
struct Btintr {
	ulong	magic;
	int	line;
	int	source;
	void	*f;		/* the controller's handler: windowed */
	void	*arg;
	int	on;
	ulong	count;
};

static Btintr	btintr[NBTINTR];
static int	btlines[] = { 5, 8, 9, 10, 2, 3 };
static int	btlineused[nelem(btlines)];

static void
bt_isr(Ureg *ur, void *a)
{
	Btintr *h = a;

	USED(ur);
	nisr++;
	h->count++;
	callw1(h->f, (ulong)h->arg);
}

int
bt_interrupt_alloc(int cpu, int source, void *handler, void *arg, void **ret)
{
	Btintr *h;
	int i, j;

	USED(cpu);
	for(i = 0; i < NBTINTR; i++)
		if(btintr[i].magic == 0)
			break;
	for(j = 0; j < nelem(btlines); j++)
		if(!btlineused[j])
			break;
	if(i == NBTINTR || j == nelem(btlines)){
		wifi_osi_log("ble: interrupt_alloc(source %d): no free line", source);
		return -1;	/* ESP_FAIL */
	}
	h = &btintr[i];
	h->magic = INTRMAGIC;
	h->line = btlines[j];
	h->source = source;
	h->f = handler;
	h->arg = arg;
	btlineused[j] = 1;
	if(intrroute(source, h->line) < 0){
		wifi_osi_log("ble: route source %d -> line %d failed", source, h->line);
		return -1;
	}
	/* esp_intr_alloc() leaves the interrupt enabled */
	intrenable(h->line, bt_isr, h, 0);
	h->on = 1;
	if(ret != nil)
		*ret = h;
	wifi_osi_log("ble: source %d on CPU line %d (level 1)", source, h->line);
	return 0;
}

static Btintr*
introf(void *v)
{
	Btintr *h = v;

	if(h < &btintr[0] || h >= &btintr[NBTINTR] || h->magic != INTRMAGIC)
		return nil;
	return h;
}

int
bt_interrupt_enable(void *v)
{
	Btintr *h = introf(v);

	if(h == nil)
		return 0x102;	/* ESP_ERR_INVALID_ARG */
	ints_on(1UL << h->line);
	h->on = 1;
	return 0;
}

int
bt_interrupt_disable(void *v)
{
	Btintr *h = introf(v);

	if(h == nil)
		return 0x102;
	ints_off(1UL << h->line);
	h->on = 0;
	return 0;
}

int
bt_interrupt_free(void *v)
{
	Btintr *h = introf(v);
	int j;

	if(h == nil)
		return 0x102;
	ints_off(1UL << h->line);
	intrdisable(h->line, bt_isr, h, 0);
	for(j = 0; j < nelem(btlines); j++)
		if(btlines[j] == h->line)
			btlineused[j] = 0;
	h->magic = 0;
	return 0;
}

/* ---- VHCI: packets from the controller ------------------------------- */
static uchar	*rxring;		/* RXRING bytes, PSRAM (bton) */
static int	rxrd, rxwr, rxused;
static Rendez	rxr;
static Rendez	txavail;
static int	hciopen;
static int	btslept;		/* the device slept: the host starts over */
static int	btsleeping, btreset;	/* waiting for the reply of the reset */
static Rendez	btresetr;

static int
rxready(void*)
{
	return rxused > 0 || btslept;
}

/* notify_host_recv(data, len), in the controller task: queue one packet */
int
bt_vhci_recv(uchar *data, ushort len)
{
	int s, i, need;

	if(len == 0)
		return 0;
	need = len + 2;
	if(btsleeping){
		/* 04 0e 04 n 03 0c status: Command Complete of HCI_Reset */
		if(len >= 7 && data[0] == 0x04 && data[1] == 0x0e
		&& data[4] == 0x03 && data[5] == 0x0c){
			btreset = 1;
			bwakeup(&btresetr);
		}
		return 0;
	}
	s = splhi();
	if(!hciopen || rxused + need > RXRING){
		nrxdrop++;
		splx(s);
		return 0;
	}
	rxring[rxwr] = len;
	rxwr = (rxwr + 1) % RXRING;
	rxring[rxwr] = len >> 8;
	rxwr = (rxwr + 1) % RXRING;
	for(i = 0; i < len; i++){
		rxring[rxwr] = data[i];
		rxwr = (rxwr + 1) % RXRING;
	}
	rxused += need;
	nrx++;
	splx(s);
	bwakeup(&rxr);
	return 0;
}

/* notify_host_send_available() */
void
bt_vhci_avail(void)
{
	bwakeup(&txavail);
}

static long
rxread(uchar *buf, long n)
{
	int s, len, i;

	while(!rxready(nil))
		sleep(&rxr, rxready, nil);
	if(btslept)
		error("hci: the device slept; open it again");
	s = splhi();
	len = rxring[rxrd] | rxring[(rxrd + 1) % RXRING] << 8;
	rxrd = (rxrd + 2) % RXRING;
	for(i = 0; i < len; i++){
		if(i < n)
			buf[i] = rxring[rxrd];
		rxrd = (rxrd + 1) % RXRING;
	}
	rxused -= len + 2;
	splx(s);
	return len < n ? len : n;
}

static void
rxflush(void)
{
	int s;

	s = splhi();
	rxrd = rxwr = rxused = 0;
	splx(s);
}

/* ---- the bthost kproc: bring-up, then every packet to the controller -- */
typedef struct Txpkt Txpkt;
struct Txpkt {
	int	len;
	uchar	data[TXMAX];
};

static Txpkt	*txq;		/* NTXQ packets, PSRAM (bton) */
static int	txrd, txwr, txn;
static Rendez	txr;		/* bthost waits for packets */
static Rendez	txdone;		/* writers wait for room */
static QLock	txlock;

static ulong vhcicb[2];		/* esp_vhci_host_callback_t */

static int
txpending(void*)
{
	return txn > 0;
}

static int
txroom(void*)
{
	return txn < NTXQ || btstate != Son;
}

static int
always(void*)
{
	return 0;
}

static void
fail(char *msg, int r)
{
	snprint(bterr, sizeof bterr, "%s (%d)", msg, r);
	wifi_osi_log("ble: %s", bterr);
	btstate = Sfailed;
}

static int
bringup(void)
{
	int r, wifiup;
	char *v;

	if(wifi_phy != 1){
		fail("no PHY in this image (needs WIFIPHY=1)", wifi_phy);
		return -1;
	}
	wifiup = wifi_phy_isup();
	wifi_osi_log("ble: bring-up (WiFi PHY %s) clk=%#lux rst=%#lux",
		wifiup ? "up" : "down", SYSCON(WIFI_CLK_EN), SYSCON(WIFI_RST_EN));

	/* 1. power: BT domain, and the shared one if WiFi has not done it.
	 * The 0x2A1F pulse also resets the WiFi MAC: never with WiFi up
	 * (IDF refcounts it the same way). */
	RTCCNTL(RTC_DIG_PWC) &= ~BT_FORCE_PD;
	RTCCNTL(RTC_DIG_ISO) &= ~BT_FORCE_ISO;
	if(!wifiup){
		RTCCNTL(RTC_DIG_PWC) &= ~WIFI_FORCE_PD;
		microdelay(10);
		SYSCON(WIFI_CLK_EN) |= CLK_BT_COMMON;
		SYSCON(WIFI_RST_EN) |= MODEM_RESET;
		SYSCON(WIFI_RST_EN) &= ~MODEM_RESET;
		RTCCNTL(RTC_DIG_ISO) &= ~WIFI_FORCE_ISO;
	}

	/* 2. the controller's ROM data, then our OS table */
	callw0((void*)btdm_controller_rom_data_init);
	r = (int)callw1((void*)btdm_osi_funcs_register, (ulong)&bt_osi_funcs);
	if(r != 0){
		fail("btdm_osi_funcs_register", r);
		return -1;
	}
	v = (char*)callw0((void*)btdm_controller_get_compile_version);
	if(v != nil)
		strncpy(btversion, v, sizeof btversion - 1);
	wifi_osi_log("ble: controller %s", btversion);

	/* 3. BT module out of reset (periph_module_enable + reset; the clock
	 * mask of PERIPH_BT_MODULE is 0 on the S3) */
	SYSCON(WIFI_RST_EN) |= BT_RESET;
	SYSCON(WIFI_RST_EN) &= ~BT_RESET;

	/* 4. low-power clock: main XTAL / 40, no modem sleep */
	if(!callw1((void*)btdm_lpclk_select_src, 0) ||
	   !callw1((void*)btdm_lpclk_set_div, MHZ_XTAL)){
		fail("btdm_lpclk_select_src/set_div", 0);
		return -1;
	}

	/* 5. the controller proper; it creates its task here */
	{
		static uchar cfg[96] __attribute__((aligned(4)));

		if(btcfgsize > sizeof cfg){
			fail("btcfg larger than its buffer", btcfgsize);
			return -1;
		}

		memmove(cfg, btcfg, btcfgsize);
		r = (int)callw1((void*)btdm_controller_init, (ulong)cfg);
	}
	if(r != 0){
		fail("btdm_controller_init", r);
		return -1;
	}

	/* 6. PHY (esp_phy_enable(PHY_MODEM_BT)): calibrated once, shared */
	if(!wifi_phy_isup())
		osi_phy_enable();
	if(!wifi_phy_isup()){
		fail("PHY did not come up", 0);
		return -1;
	}
	callw1((void*)sdk_config_extend_set_pll_track, 0);
	r = (int)callw1((void*)btdm_controller_enable, ESP_BT_MODE_BLE);
	if(r != 0){
		fail("btdm_controller_enable", r);
		return -1;
	}
	callw0((void*)coex_pti_v2);

	/* 7. VHCI: the controller now talks HCI to us */
	vhcicb[0] = (ulong)bt_vhci_avail_w;
	vhcicb[1] = (ulong)bt_vhci_recv_w;
	r = (int)callw1((void*)API_vhci_host_register_callback, (ulong)vhcicb);
	if(r != 0){
		fail("API_vhci_host_register_callback", r);
		return -1;
	}
	bt_read_efuse_mac(btaddr);
	wifi_osi_log("ble: up, %E (SRAM %lud B in %lud blocks, PSRAM %lud B in %lud) clk=%#lux",
		btaddr, imbytes, nimalloc, pmbytes, npmalloc, SYSCON(WIFI_CLK_EN));
	btstate = Son;
	return 0;
}

static int
sendavail(void*)
{
	return callw0((void*)API_vhci_host_check_send_available) != 0;
}

static void
bthost(void*)
{
	Txpkt *t;

	setpri(PriHi);
	wifi_wsave_prepare();
	if(bringup() < 0){
		bwakeup(&txdone);
		for(;;)
			sleep(&txr, always, nil);
	}
	for(;;){
		sleep(&txr, txpending, nil);
		t = &txq[txrd];
		/* the controller takes one packet at a time; it calls
		 * notify_host_send_available when it can take the next */
		while(!sendavail(nil)){
			ntxbusy++;
			tsleep(&txavail, sendavail, nil, 10);
		}
		callw2((void*)API_vhci_host_send_packet, (ulong)t->data, t->len);
		ntx++;
		txrd = (txrd + 1) % NTXQ;
		txn--;
		bwakeup(&txdone);
	}
}

/*
 * Light sleep, or the power about to go.  The controller keeps its state
 * but not its clock, so advertising, scans and connections cannot go on:
 * HCI_Reset ends them all (IDF turns the controller off here; this port
 * cannot turn it on again).  A program with /dev/hci open gets an error
 * at its next read or write and opens it again, which starts with a
 * reset as every host does.
 */
static int
resetdone(void*)
{
	return btreset;
}

static void
bleoff(void)
{
	static uchar cmd[] = { 0x01, 0x03, 0x0c, 0x00 };
	int i;

	if(btstate != Son)
		return;
	btreset = 0;
	btsleeping = 1;
	if(hciopen){
		btslept = 1;
		bwakeup(&rxr);
	}
	for(i = 0; !canqlock(&txlock); i++){	/* a writer waits for room */
		if(i >= 50)
			return;
		tsleep(&up->sleep, return0, nil, 10);
	}
	if(txn < NTXQ){
		memmove(txq[txwr].data, cmd, sizeof cmd);
		txq[txwr].len = sizeof cmd;
		txwr = (txwr + 1) % NTXQ;
		txn++;
	}
	qunlock(&txlock);
	wakeup(&txr);
	tsleep(&btresetr, resetdone, nil, 500);
	if(!btreset)
		wifi_osi_log("ble: no answer to the reset before the sleep");
}

static void
bleon(void)
{
	btsleeping = 0;
}

static void
bton(void)
{
	qlock(&btctl);
	if(btstate == Soff){
		/* the rings live in PSRAM: DRAM has no 16 KB to spare */
		if(rxring == nil)
			rxring = malloc(RXRING);
		if(txq == nil)
			txq = malloc(NTXQ * sizeof(Txpkt));
		if(rxring == nil || txq == nil){
			qunlock(&btctl);
			error(Enomem);
		}
		btstate = Sstarting;
		sleephook("bluetooth", bleoff, bleon);
		kproc("bthost", bthost, nil, 0);
	}
	qunlock(&btctl);
}

static long
txwrite(uchar *buf, long n)
{
	if(n < 2 || n > TXMAX)
		error(Ebadarg);
	if(buf[0] != 0x01 && buf[0] != 0x02)
		error("hci: H4 type must be 0x01 (command) or 0x02 (ACL)");
	qlock(&txlock);
	if(waserror()){
		qunlock(&txlock);
		nexterror();
	}
	while(!txroom(nil))
		sleep(&txdone, txroom, nil);
	if(btstate != Son)
		error("hci: controller not on");
	if(btslept || btsleeping)
		error("hci: the device slept; open it again");
	memmove(txq[txwr].data, buf, n);
	txq[txwr].len = n;
	txwr = (txwr + 1) % NTXQ;
	txn++;
	poperror();
	qunlock(&txlock);
	wakeup(&txr);
	return n;
}

/* ---- #b ------------------------------------------------------------- */
enum {
	Qdir,
	Qhci,
	Qhcictl,
};

static Dirtab bttab[] = {
	".",		{ Qdir, 0, QTDIR },	0,	0555,
	"hci",		{ Qhci, 0 },		0,	0660,
	"hcictl",	{ Qhcictl, 0 },		0,	0660,
};

static Chan*
btattach(char *spec)
{
	return devattach('b', spec);
}

static Walkqid*
btwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, bttab, nelem(bttab), devgen);
}

static int
btstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, bttab, nelem(bttab), devgen);
}

static Chan*
btopen(Chan *c, int omode)
{
	if((ulong)c->qid.path == Qhci){
		qlock(&btctl);
		if(hciopen){
			qunlock(&btctl);
			error(Einuse);
		}
		hciopen = 1;
		btslept = 0;
		rxflush();
		qunlock(&btctl);
	}
	return devopen(c, omode, bttab, nelem(bttab), devgen);
}

static void
btclose(Chan *c)
{
	if((ulong)c->qid.path == Qhci && (c->flag & COPEN)){
		hciopen = 0;
		btslept = 0;
		rxflush();
	}
}

static long
btread(Chan *c, void *a, long n, vlong off)
{
	char *buf;
	int l;

	switch((ulong)c->qid.path){
	case Qdir:
		return devdirread(c, a, n, bttab, nelem(bttab), devgen);
	case Qhcictl:
		buf = smalloc(512);
		if(waserror()){
			free(buf);
			nexterror();
		}
		l = snprint(buf, 512, "state %s\n", btstatename[btstate]);
		if(btstate == Sfailed)
			l += snprint(buf + l, 512 - l, "error %s\n", bterr);
		if(btversion[0])
			l += snprint(buf + l, 512 - l, "version %s\n", btversion);
		if(btstate == Son)
			l += snprint(buf + l, 512 - l, "addr %E\n", btaddr);
		l += snprint(buf + l, 512 - l,
			"rx %lud tx %lud rxdrop %lud txbusy %lud isr %lud\n"
			"sram %lud/%lud pmem %lud/%lud\n",
			nrx, ntx, nrxdrop, ntxbusy, nisr,
			imbytes, nimalloc, pmbytes, npmalloc);
		USED(l);
		n = readstr(off, a, n, buf);
		poperror();
		free(buf);
		return n;
	case Qhci:
		if(btstate != Son)
			error("hci: controller not on (echo on >/dev/hcictl)");
		return rxread(a, n);
	}
	error(Ebadusefd);
	return 0;
}

static long
btwrite(Chan *c, void *a, long n, vlong off)
{
	char buf[32];

	USED(off);
	switch((ulong)c->qid.path){
	case Qhcictl:
		if(n >= sizeof buf)
			error(Ebadarg);
		memmove(buf, a, n);
		buf[n] = 0;
		while(n > 0 && (buf[n-1] == '\n' || buf[n-1] == ' '))
			buf[--n] = 0;
		if(strcmp(buf, "on") == 0)
			bton();
		else if(strcmp(buf, "off") == 0)
			error("hcictl: the controller cannot be turned off without a reboot");
		else
			error("hcictl: on");
		return n;
	case Qhci:
		return txwrite(a, n);
	}
	error(Ebadusefd);
	return 0;
}

Dev btdevtab = {
	'b',
	"bt",

	devreset,
	devinit,
	devshutdown,
	btattach,
	btwalk,
	btstat,
	btopen,
	devcreate,
	btclose,
	btread,
	devbread,
	btwrite,
	devbwrite,
	devremove,
	devwstat,
};
