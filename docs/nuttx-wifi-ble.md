# NuttX's ESP32-S3 Wi-Fi/BLE bring-up — reference for the inferno-sticky port

**Purpose.** NuttX runs the *same* closed Espressif blobs we do (`libnet80211.a`,
`libpp.a`, `libphy.a`, `libcoexist.a`, `libbtdm_app.a`) on the *same* silicon and
without FreeRTOS underneath them. This document extracts what NuttX (and, where
NuttX only wraps it, the ESP-IDF code NuttX compiles) actually executes, on the
assumption that the difference between their bring-up and ours is where our
`hal_init` stall at `0x60033d14` comes from.

Everything below was read from source; nothing was built, flashed or measured on
hardware. Section 8 is the part that matters for the stall; Section 9 is the
prioritised action list.

| | |
|---|---|
| NuttX tree | `apache/nuttx` @ `f658ec196ed59aa8dc91ebeb5d21f9f60ced43c2` (2026-09-14), shallow clone in `/Users/anderson/repos/nuttx-ref/nuttx` |
| Blobs / IDF sources | `espressif/esp-hal-3rdparty` @ `cf95a27f2aa263d77c7a8d7f56007abfc899fc47`, pinned in `arch/xtensa/src/esp32s3/Make.defs:233-244`; cloned at build time, not vendored in NuttX |
| Cross-check | `esp-idf` v5.5.6 in our repo (read-only), for register definitions and the unmodified IDF code |
| Source of file/line citations | NuttX paths are relative to `/Users/anderson/repos/nuttx-ref/nuttx`; `esp-hal-3rdparty` files are cited by their path inside that repo (they are compiled by NuttX) |

---

## 0. TL;DR — the five findings that matter for us

1. **NuttX is not a different implementation from IDF at the hardware level.**
   Its per-chip adapter (`arch/xtensa/src/esp32s3/esp32s3_wifi_adapter.c`,
   `esp32s3_ble_adapter.c`) is a port of IDF's own
   `components/esp_wifi/esp32s3/esp_adapter.c`, and it compiles IDF's
   `wifi_init.c`, `esp_phy/src/phy_init.c`, `phy_common.c` and
   `esp32s3/phy_init_data.c` verbatim. So "how NuttX does it" *is* "how IDF does
   it", including every register poke. That makes IDF/NuttX a valid oracle.

2. **Before anything touches the PHY or the MAC, IDF/NuttX run a modem
   power-up sequence that includes a *broad* modem reset pulse**:
   `RTC_CNTL_DIG_PWC` clear `WIFI_FORCE_PD` → 10 µs → `WIFI_CLK_EN |= 0x78078F`
   → **`WIFI_RST_EN |= 0x2A1F` then `&= ~0x2A1F`** (reset of Wi-Fi BB, FE, MAC,
   BT BB, BT MAC and their register blocks) → `RTC_CNTL_DIG_ISO` clear
   `WIFI_FORCE_ISO`. This happens in `esp_wifi_power_domain_on()` at the very
   top of `esp_wifi_init()`, i.e. **before `esp_wifi_init_internal()`**.
   Our port pulses only `WIFIMAC_RST` (bit 2) and calls it "MAC reset"; IDF's
   pulse is eight bits wide and happens earlier in the order
   (`esp-hal-3rdparty/components/esp_phy/src/phy_init.c:424-449`,
   `components/esp_wifi/src/wifi_init.c:446`).

3. **The `_phy_enable` OSI slot is not `register_chipv7_phy`.** Both IDF and
   NuttX implement it as
   `esp_phy_enable(PHY_MODEM_WIFI)` **followed by `phy_wifi_enable_set(1)`**
   (`esp32s3_wifi_adapter.c:1953-1957`, IDF
   `components/esp_wifi/esp32s3/esp_adapter.c:623-627`).
   `esp_phy_enable()` additionally does `esp_phy_common_clock_enable()` +
   `phy_module_enable()`, an assert that the modem clock bits are on,
   `esp_phy_load_cal_and_init()` (FULL cal when cal storage is off — same call
   we make), `phy_track_pll_init()` (an `esp_timer` periodic PLL tracker),
   `phy_ant_update()` and `phy_module_disable()`
   (`esp-hal-3rdparty/components/esp_phy/src/phy_init.c:317-382`).
   `phy_wifi_enable_set()` is exported by `libphy.a`, and we never call it.

4. **`0x60033d14` is not documented anywhere in IDF 5.5.6** (no header defines
   it; `0x60033xxx` does not appear in `soc/esp32s3/register/soc/`). Reading the
   blob shows *only* `libpp.a:hal_mac.o` references it, together with a
   contiguous `0x60033000..0x60033d14` window, `0x600343xx` and the
   `0x60035000` WDEV block (including `0x6003507c`, the RNG data register).
   **`hal_mac.o` contains no write at all to `SYSCON` (`0x60026xxx`) or
   `RTC_CNTL` (`0x60008xxx`)**, so nothing inside the blob's MAC HAL can
   un-gate the block it is polling — its readiness must have been established
   earlier by the power-up/reset/clock sequence in finding (2).

5. **NuttX avoids every NVS/partition requirement for the radio.** It sets
   `wifi_cfg.nvs_enable = 0` (`arch/xtensa/src/common/espressif/esp_wifi_api.c:151`),
   its `sdkconfig.h` has `#undef CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE`
   (so `phy_init.c` always does `register_chipv7_phy(..., PHY_RF_CAL_FULL)` and
   never reads/writes NVS), and PHY init data is embedded
   (`CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN`). No `phy` partition, no `nvs`
   partition, no `esp_wifi_set_storage(NVS)`.

---

## 1. What NuttX actually links for Wi-Fi and BLE

### 1.1 Blobs and IDF sources

`arch/xtensa/src/common/espressif/Wireless.cmake` (CMake) and `Wireless.mk`
(Make) are the authoritative file lists. For ESP32-S3:

| Object | Where it comes from | Role |
|---|---|---|
| `libcore.a`, `libnet80211.a`, `libpp.a`, `libespnow.a` | `components/esp_wifi/lib/esp32s3/` (blob) | 802.11 MAC, ppTask/HAL, ESP-NOW |
| `libphy.a` | `components/esp_phy/lib/esp32s3/` (blob) | PHY/RF, `register_chipv7_phy`, `phy_wifi_enable_set` |
| `libcoexist.a` | `components/esp_coex/lib/esp32s3/` (blob) | software coex arbiter |
| `libbtbb.a` + `libbtdm_app.a` | `esp_phy/lib/esp32s3/` + `bt/controller/lib_esp32c3_family/esp32s3/` | BLE baseband + BTDM controller |
| `libwapi.a` | only `if(CONFIG_WPA_WAPI_PSK)` | WAPI, optional |
| `components/esp_wifi/src/wifi_init.c` | IDF **source** | the `esp_wifi_init()` we must copy |
| `components/esp_phy/src/phy_init.c`, `phy_common.c`, `esp32s3/phy_init_data.c` | IDF **source** | `esp_phy_enable/disable`, cal & init data |
| `components/wpa_supplicant/**`, `components/mbedtls/**` | IDF **source** | only if WPA/WPA2/WPA3 is enabled — this is the expensive half of the build |

Two consequences for us:

* The Wi-Fi **API** (`esp_wifi_init`, `esp_wifi_set_mode`, `esp_wifi_start`,
  `esp_wifi_connect`) is in `libnet80211.a`, but `esp_wifi_init()` is *not*: the
  public `esp_wifi_init()` is IDF C code that does the board-level plumbing
  (power domain, coex, PHY-modem bookkeeping, supplicant) around a call to the
  blob's `esp_wifi_init_internal()`. **Our port re-implemented that plumbing by
  hand, and that is exactly where the deltas in §8 are.**
* PHY calibration and PHY init data are plain C in `phy_init.c` +
  `phy_init_data.c`; nothing there needs NVS.

### 1.2 Linker placement (a real constraint, not a detail)

`boards/xtensa/esp32s3/common/scripts/esp32s3_sections.ld`:

* Wi-Fi code that must run with the flash cache off goes to **IRAM**, matched by
  object name: `*libpp.a:wifi_iram.*`, `wifi_rx_iram.*`, `wifi_extra_iram.*`,
  `wifi_slp_iram.*`, `wifi_or_slp_iram.*`, `wifi_slp_rx_iram.*` (lines 175-180),
  plus leftover input sections `.wifi0iram`, `.wifirxiram`, `.wifislpiram`,
  `.phyiram` etc. (lines 344-349, 631-636). `libcoexist.a`'s `.coexiram` too
  (line 174).
* `libphy.a`'s `.rodata` is placed explicitly (line 485).
* **`libpp.a` and `libnet80211.a` `.bss`/`COMMON` are pulled out of the normal
  BSS** (lines 427-428) and, when `CONFIG_XTENSA_EXTMEM_BSS` is on, dropped in
  PSRAM (lines 803-806). Their static footprint is large enough that NuttX
  treats it specially.
* `*libcoexist.a:(.coexiram ...)` and `libpp.a`'s IRAM objects mean the radio
  code is *partitioned by section name*; an Inferno port must replicate the
  section-to-memory mapping or the blobs will take a cache-miss fault in the
  MAC ISR.

### 1.3 Kconfig knobs that change the code path

`arch/xtensa/src/common/espressif/Kconfig:` `ESPRESSIF_WIRELESS` (umbrella),
`ESPRESSIF_WIFI`, `ESPRESSIF_BLE`, `ESP_COEX_SW_COEXIST_ENABLE` (default y when
both are on), `ESPRESSIF_WIFI_BT_COEXIST` (default y when both are on). The
Wi-Fi menu then carries the buffer counts, AMPDU, IRAM options, SoftAP, WPA
options and the supplicant options.

The pinned `nuttx/esp32s3/include/sdkconfig.h` shows which IDF-side `CONFIG_*`
NuttX compiles the blobs against. The ones that matter here:

```
CONFIG_ESP_PHY_ENABLED 1
CONFIG_ESP_PHY_CALIBRATION_MODE 0
#undef CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE   <-- no cal data in NVS
CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN 1              <-- embedded init data
CONFIG_ESP_PHY_ENABLE_USB 1
CONFIG_ESP_WIFI_IRAM_OPT 1 / CONFIG_ESP_WIFI_RX_IRAM_OPT 1
CONFIG_ESP_COEX_SW_COEXIST_ENABLE 1
CONFIG_SOC_PM_SUPPORT_MAC_BB_PD 1                    <-- cap only; CONFIG_MAC_BB_PD is NOT set
```

`CONFIG_FREERTOS_USE_TICKLESS_IDLE`, `CONFIG_PM_ENABLE` and `CONFIG_MAC_BB_PD`
are **not** defined, which is why the `#if CONFIG_MAC_BB_PD` blocks in
`esp32s3_ble_adapter.c` are dead code in a NuttX build.

---

## 2. The Wi-Fi bring-up sequence, step by step

### 2.1 Entry points and order

Board level, `boards/xtensa/esp32s3/esp32s3-devkit/src/esp32s3_bringup.c:527-555`:

```
esp_wifi_bt_coexist_init()      /* only if ESPRESSIF_WIFI_BT_COEXIST */
esp32s3_ble_initialize()        /* only if ESPRESSIF_BLE */
board_wlan_init()               /* only if ESPRESSIF_WIFI */
```

`board_wlan_init()` → `esp_wlan_sta_initialize()` →
`esp_wlan_initialize(IW_MODE_INFRA)`
(`arch/xtensa/src/common/espressif/esp_wlan_netdev.c:1147-1190`), which:

1. `esp_wifi_initialize()` → `esp_wifi_api_adapter_init()` (only once),
2. reads the MAC from eFuse, fills the netdev, registers TX/RX callbacks,
3. registers `/dev/wlan0`.

The radio is **not started here**: `esp_wifi_start()` runs later, from the
netdev's `ifup` (`esp_wlan_netdev.c:237` → `esp_wifi_api_start()`).

`esp_wifi_api_adapter_init()` (`esp_wifi_api.c:122-215`) does, in order:

```c
esp_hr_timer_init();        /* esp_timer kthread + ISR must exist before RF */
esp_wifi_lock(true);        /* nxmutex, serialises the whole API */
esp_evt_work_init();        /* esp_event backend queue */
esp_wifi_evt_work_init();   /* Wi-Fi event work queue (LPWORK) */
wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
wifi_cfg.nvs_enable = 0;    /* no NVS at all */
... buffer counts from Kconfig ...
esp_wifi_init(&wifi_cfg);   /* IDF source, see 2.2 */
esp_wifi_set_mode(WIFI_MODE_NULL);
```

and `esp_wifi_api_start()` (`esp_wifi_api.c:226-320`) does:

```c
esp_wifi_set_mode(mode);            /* STA / AP / APSTA */
esp_wifi_set_config(...)            /* AP only */
esp_wifi_start();                   /* blob, this is where our port stalls */
```

### 2.2 `esp_wifi_init()` — the part we hand-rolled

`esp-hal-3rdparty/components/esp_wifi/src/wifi_init.c:357-526` (NuttX compiles
this file; the only NuttX deltas are `#ifndef __NuttX__` around the log-level
constructor, `esp_netif.h`, and a hard error on double init):

```c
esp_wifi_internal_update_modem_sleep_default_params();   /* if SLP_IRAM_OPT */
esp_wifi_set_sleep_min_active_time(...);                  /* blob calls */
esp_wifi_set_keep_alive_time(...);
esp_wifi_set_sleep_wait_broadcast_data_time(...);
coex_init();                                             /* :442, SW coex */
esp_wifi_set_log_level();
esp_wifi_power_domain_on();                              /* :446  <-- see 2.3 */
result = esp_wifi_init_internal(config);                 /* :455  blob */
if (result == ESP_OK) {
    esp_mac_bb_pd_mem_init();                            /* only if MAC_BB_PD */
    esp_wifi_mac_pd_mem_init();                          /* only if MAC_BB_PD */
    esp_phy_modem_init();                                /* :462 */
    esp_supplicant_init();                               /* :491  if WPA */
    ...
    s_wifi_inited = true;
}
```

`esp_wifi_init_internal()` is blob code, and it is where the blob calls back into
us: it allocates its queues/tasks through the OSI vtable, creates the ppTask,
and calls `_phy_enable` (which is how the PHY gets initialised *in the middle of
init*, not before it).

### 2.3 The modem power-up sequence (`esp_wifi_power_domain_on`)

`esp_wifi_power_domain_on` is an alias of `esp_wifi_bt_power_domain_on`
(`phy_init.c:1218`), defined at `phy_init.c:424-449`. On ESP32-S3
(`SOC_PM_SUPPORT_MODEM_PD=1`, `SOC_PM_MODEM_PD_BY_SW=1`) it is exactly:

```c
_lock_acquire(&s_wifi_bt_pd_controller.lock);
if (s_wifi_bt_pd_controller.count++ == 0) {
    CLEAR_PERI_REG_MASK(RTC_CNTL_DIG_PWC_REG, RTC_CNTL_WIFI_FORCE_PD);  /* 0x60008090 &= ~BIT(17) */
    esp_rom_delay_us(10);
    wifi_bt_common_module_enable();                    /* 0x60026014 |= 0x78078F */
    SET_PERI_REG_MASK(SYSCON_WIFI_RST_EN_REG, MODEM_RESET_FIELD_WHEN_PU);   /* 0x60026018 |= 0x2A1F */
    CLEAR_PERI_REG_MASK(SYSCON_WIFI_RST_EN_REG, MODEM_RESET_FIELD_WHEN_PU); /* 0x60026018 &= ~0x2A1F */
    CLEAR_PERI_REG_MASK(RTC_CNTL_DIG_ISO_REG, RTC_CNTL_WIFI_FORCE_ISO);     /* 0x60008094 &= ~BIT(28) */
    wifi_bt_common_module_disable();                   /* 0x60026014 &= ~0x78078F (refcounted) */
}
_lock_release(&s_wifi_bt_pd_controller.lock);
```

Register facts, from `esp-idf/components/soc/esp32s3/register/soc/` (identical
for the pinned tree; NuttX's own copies are in
`arch/xtensa/src/esp32s3/hardware/esp32s3_syscon.h` and `esp32s3_apb_ctrl.h`):

| Register | Address | Bits used here |
|---|---|---|
| `SYSCON_WIFI_CLK_EN` (`SYSTEM_WIFI_CLK_EN`) | `0x60026014` | default `0xfffce030`; `SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M = 0x78078F` = bits 0,1,2,3,7,8,9,10,19,20,21,22,23; `SYSTEM_WIFI_CLK_PHY_EN = BIT(22)` (⊂ 0x78078F); `WIFI_EN` and `BT_EN` masks are **0** on S3 |
| `SYSCON_WIFI_RST_EN` (`SYSTEM_CORE_RST_EN`) | `0x60026018` | `WIFIBB_RST=BIT(0)`, `FE_RST=BIT(1)`, `WIFIMAC_RST=BIT(2)`, `BTBB_RST=BIT(3)`, `BTMAC_RST=BIT(4)`, `RW_BTMAC_RST=BIT(9)`, `RW_BTMAC_REG_RST=BIT(11)`, `BTBB_REG_RST=BIT(13)`; `MODEM_RESET_FIELD_WHEN_PU = 0x2A1F` |
| `RTC_CNTL_DIG_PWC` | `0x60008090` | `WIFI_FORCE_PD=BIT(17)` dflt 0, `WIFI_FORCE_PU=BIT(18)` dflt 1, `WIFI_PD_EN=BIT(30)` dflt 0, `BT_FORCE_PD=BIT(11)` dflt 0, `BT_FORCE_PU=BIT(12)` dflt 1 |
| `RTC_CNTL_DIG_ISO` | `0x60008094` | `WIFI_FORCE_ISO=BIT(28)` dflt 0, `BT_FORCE_ISO=BIT(22)` dflt 0 |

Note what this implies for *our* port: because `SYSTEM_WIFI_CLK_WIFI_EN_M == 0`
on the S3, IDF's `wifi_module_enable()` / `periph_ll_wifi_module_enable_clk_clear_rst()`
is a **no-op** on the register file (it ORs a zero mask). The only clock bits
that matter are `0x78078F`, which is exactly the constant our port already
writes. **Clocks are not our problem.** The interesting asymmetry is the reset:
`periph_module_reset(PERIPH_WIFI_MODULE)` only pulses `WIFIMAC_RST` (see
`components/hal/esp32s3/include/hal/clk_gate_ll.h`, `periph_ll_get_rst_en_mask`
→ `case PERIPH_WIFI_MODULE: return SYSTEM_WIFIMAC_RST;`), whereas
`esp_wifi_power_domain_on()` pulses `0x2A1F`, i.e. BB + FE + MAC + BT.

### 2.4 `_phy_enable`: what the blob's PHY callback must do

`arch/xtensa/src/esp32s3/esp32s3_wifi_adapter.c:1953-1957`:

```c
static void esp_phy_enable_wrapper(void)
{
  esp_phy_enable(PHY_MODEM_WIFI);
  phy_wifi_enable_set(1);
}
```

`esp_phy_enable()` (`phy_init.c:317-382`) on S3, first enable:

```
esp_phy_common_clock_enable();      /* wifi_bt_common_module_enable() + phy_module_enable() */
phy_module_enable();                /* CLK_EN |= SYSTEM_WIFI_CLK_PHY_EN (0x400000); refcounted */
assert(phy_module_has_clock_bits(PHY_INIT_MODEM_CLOCK_REQUIRED_BITS));
esp_phy_load_cal_and_init();        /* :866 -> register_chipv7_phy(init_data, cal, PHY_RF_CAL_FULL) */
phy_track_pll_init();               /* :363  creates an esp_timer periodic tracker */
phy_ant_update();                   /* if needed */
phy_module_disable();               /* refcount down */
phy_set_modem_flag(PHY_MODEM_WIFI);
phy_track_pll();                    /* immediate PLL track */
```

`phy_wifi_enable_set()` is declared in
`components/esp_phy/include/esp_phy_init.h:292`, is not a ROM export, and its
name resolves inside `libphy.a`; every chip family's adapter calls it — it is not
optional glue.

`esp_phy_load_cal_and_init()` with cal-data storage disabled reduces to:

```c
init_data = esp_phy_get_init_data();       /* embedded, CRC-checked */
phy_bbpll_en_usb(true);                    /* CONFIG_ESP_PHY_ENABLE_USB */
register_chipv7_phy(init_data, cal_data, PHY_RF_CAL_FULL);
```

which is the same call our port makes — the difference is everything *around*
it.

### 2.5 The full order that reaches `esp_wifi_start()`

```
boot
 └─ board_wlan_init
     └─ esp_wifi_api_adapter_init
         ├─ esp_hr_timer_init                 (esp_timer task/ISR)
         ├─ esp_evt_work_init / esp_wifi_evt_work_init
         ├─ esp_wifi_init  [IDF wifi_init.c]
         │    ├─ coex_init
         │    ├─ esp_wifi_power_domain_on     ← DIG_PWC, CLK_EN, RST_EN 0x2A1F, DIG_ISO
         │    ├─ esp_wifi_init_internal       [blob: queues, ppTask]
         │    │     └─ ... _phy_enable → esp_phy_enable + phy_wifi_enable_set(1)
         │    ├─ esp_phy_modem_init
         │    └─ esp_supplicant_init
         └─ esp_wifi_set_mode(WIFI_MODE_NULL)
...
ifup
 └─ esp_wlan_..._ifup
     └─ esp_wifi_api_start
         ├─ esp_wifi_set_mode(STA)
         └─ esp_wifi_start                    [blob -> ic_mac_init/chm_init/hal_init]
```

Our port performs the same calls except that it (a) has no
`esp_wifi_power_domain_on()` equivalent, and (b) implements `_phy_enable` as a
bare `register_chipv7_phy`. Both sit *before* `hal_init` in program order.

---

## 3. The OSI shim: semantics, slot by slot

File: `arch/xtensa/src/esp32s3/esp32s3_wifi_adapter.c` (3617 lines). The vtable
is `g_wifi_osi_funcs` (order: `_version`, then functions …, `_magic` last), and
it is a straight copy of IDF's `components/esp_wifi/esp32s3/esp_adapter.c`
table, so slot order and semantics are the ones our blob expects
(`ESP_WIFI_OS_ADAPTER_VERSION`, magic `0xdeadbeaf`).

### 3.1 Primitives

| Slot | NuttX implementation | Blocking? | Notes |
|---|---|---|---|
| `_semphr_create/delete/take/give` (663-780) | `kmm_malloc` + `nxsem_init`; take = `nxsem_wait` if `OSI_FUNCS_TIME_BLOCKING`, else `nxsem_tickwait` / `nxsem_trywait` | **yes**, real blocking | `nxsem_*` are the kernel semaphores, IRQ-safe for `give` |
| `_wifi_thread_semphr_get` (770-800) | per-thread semaphore via `task_tls_alloc`/`task_tls_get_value` | — | one sem per calling thread, lazily created |
| `_mutex_create/lock/unlock` (844-1000) | **POSIX** `pthread_mutex_t`; recursive variant via `pthread_mutexattr_settype` | yes | the blob uses these for its own locks, not ours |
| `_spin_lock_create/delete`, `_wifi_int_disable/restore` (545-640) | `spin_lock_init`, `spin_lock_irqsave`/`spin_unlock_irqrestore` | n/a | the return value is the saved PS |
| `_queue_create/delete/send/recv/msg_waiting` (1016-1310) | **POSIX message queue** (`file_mq_open` on `/tmp/%p`, `file_mq_send`, `file_mq_timedsend`, `file_mq_receive`, `file_mq_timedreceive`, `file_mq_getattr`) wrapped in `struct mq_adpt` | **yes** for `ticks==BLOCKING` | `_queue_send_from_isr` = `file_mq_send(..., ticks=0)` and writes `*(int*)hptw = 0`; priority 1 for "to front" |
| `_task_create*` (1415-1490) | `kthread_create(name, prio, stack, entry, param)`; ESP prio is **remapped**: `prio += SCHED_PRIORITY_MAX - ESP_MAX_PRIORITIES` | yes | `pinned_to_core` uses `nxsched_set_affinity` only `#ifdef CONFIG_SMP` |
| `_task_delete` (1499) | `kthread_delete(pid)` | — | handle is the pid |
| `_task_delay` (1521) | `nxsched_usleep(TICK2USEC(tick))` | yes | |
| `_task_yield_from_isr` (627) | **empty** | — | FreeRTOS-only concept |
| `_event_post` (1842) | `esp_event_post()` — NuttX's IDF-compatible event loop, handled on a NuttX work queue | no | the blob posts; the netdev handler runs later in the work queue |
| `_event_group_*` (1324-1400) | **`DEBUGPANIC()` — unsupported** | — | the Wi-Fi path never uses them; if it did, NuttX would assert |
| `_set_isr` (508) | `xt_set_interrupt_handler(n, f, arg)` — direct level-1 Xtensa handler by int number | — | no IRQ-descriptor indirection |
| `_set_intr` (1759-1815) | `esp_rom_route_intr_matrix()` + `esp_get_handle`/`esp_set_handle`, then `esp_intr_set_in_iram(handle, false)`; reuses the handle on repeated calls | — | see gotcha G6 |
| `_ints_on/_ints_off` (321-322) | `esp_cpu_intr_enable()` / `esp_cpu_intr_disable()` (ROM), by CPU interrupt number | — | not `up_enable_irq`; the blob enables the Xtensa line itself |
| `_timer_setfn/arm/arm_us/disarm/done` (2017-2160) | **`ets_timer` is built on IDF `esp_timer`**: `esp_timer_create` (`ESP_TIMER_TASK` dispatch) in `setfn`; `esp_timer_start_once/periodic` in `arm`; `esp_timer_stop` in `disarm`; `esp_timer_delete` in `done` | callbacks run in the **esp_timer task**, not in an ISR | this is the piece our `chm_init` timers need |
| `_nvs_*` (2300-2560) | all `DEBUGPANIC()`; `nvs_enable = 0` in the config | — | no flash storage |
| `_phy_enable/disable` (1953-1985) | `esp_phy_enable(PHY_MODEM_WIFI)` + `phy_wifi_enable_set(1)` / reverse | yes | §2.4 |
| `_wifi_reset_mac` (2181) | `periph_module_reset(PERIPH_WIFI_MODULE)` → pulse `WIFIMAC_RST` | — | bit 2 only |
| `_wifi_clock_enable/disable` (2200-2220) | `wifi_module_enable()` / `wifi_module_disable()` | — | **no-op on S3** (mask 0) |
| `_wifi_rtc_enable_iso/disable_iso` (2232-2250) | empty | — | IDF's version is `#if CONFIG_MAC_BB_PD` → `esp_mac_bb_power_down()/up()`; that config is off in NuttX (and in IDF 5.5 it is `ESP_PHY_MAC_BB_PD`, which depends on `FREERTOS_USE_TICKLESS_IDLE`), so both are effectively no-ops — see G11 |
| `_coex_*` (3038-3300) | thin wrappers over `libcoexist.a` (`coex_enable()`, `coex_wifi_request()`, scheduler bits …), all `#ifdef CONFIG_ESPRESSIF_WIFI_BT_COEXIST` | mixed | `_coex_init` → `coex_init()` |
| `_dport_access_stall_other_cpu_*` | no-op, `DEBUGPANIC()` under SMP | — | |
| `_env_is_chip` | `true` | — | |

### 3.2 What this tells us about our shim

* NuttX's blocking primitives are the *same class* of thing our kernel already
  has (semaphores, message queues, mutexes). Nothing in the Wi-Fi path needs
  FreeRTOS event groups, `xTaskNotify`, or task priority inheritance tricks.
* The two "OS-ish" pieces that are easy to underestimate are
  (a) the **`esp_timer` task** that backs `ets_timer` — the `chm_init` timers
  will never fire without it — and (b) the **event work queue** behind
  `_event_post`.
* Interrupt setup is deliberately minimal: `_set_isr` installs the handler
  directly on the Xtensa level-1 vector (`xt_set_interrupt_handler`), and
  `_set_intr` only routes the source and registers a handle. There is no
  per-interrupt "IRQ to Linux-style irq" translation.

---

## 4. BLE

### 4.1 What is linked

`Wireless.cmake` for S3:

```
libbtbb.a                      components/esp_phy/lib/esp32s3/
libbtdm_app.a                  components/bt/controller/lib_esp32c3_family/esp32s3/
```

plus `libcoexist.a` and `libphy.a` (shared with Wi-Fi). Note the path: the S3's
BLE controller is the **ESP32-C3 family build**, not a S3-specific one — the
same binary IDF uses for C3/S3.

NuttX does **not** link Bluedroid or NimBLE into the kernel by default: it brings
up the *controller* and exposes HCI through VHCI to a host stack registered as a
NuttX `bt_driver_s` (`arch/xtensa/src/esp32s3/esp32s3_ble.c`). In other words,
the controller alone is self-contained — which is good news for an Inferno port
that has no Bluetooth host stack: HCI over VHCI is a byte pipe.

### 4.2 The `btdm_osi_funcs_t` vtable

`arch/xtensa/src/esp32s3/esp32s3_ble_adapter.c:124-215` (struct),
`:498-563` (instance), `:102-103` (identity):

```c
#define OSI_VERSION      0x0001000a     /* v1.10 */
#define OSI_MAGIC_VALUE  0xfadebead
```

The struct is 62 words: `_magic`, `_version`, then **60 function pointers**, in
this order (this is the ABI our shim must match exactly):

```
_interrupt_alloc, _interrupt_free, _interrupt_handler_set_rsv,
_global_intr_disable, _global_intr_restore, _task_yield, _task_yield_from_isr,
_semphr_create, _semphr_delete, _semphr_take_from_isr, _semphr_give_from_isr,
_semphr_take, _semphr_give, _mutex_create, _mutex_delete, _mutex_lock,
_mutex_unlock, _queue_create, _queue_delete, _queue_send, _queue_send_from_isr,
_queue_recv, _queue_recv_from_isr, _task_create, _task_delete, _is_in_isr,
_cause_sw_intr_to_core, _malloc, _malloc_internal, _free, _read_efuse_mac,
_srand, _rand, _btdm_lpcycles_2_hus, _btdm_hus_2_lpcycles,
_btdm_sleep_check_duration, _btdm_sleep_enter_phase1, _btdm_sleep_enter_phase2,
_btdm_sleep_exit_phase1, _btdm_sleep_exit_phase2, _btdm_sleep_exit_phase3,
_coex_wifi_sleep_set, _coex_core_ble_conn_dyn_prio_get,
_coex_schm_register_btdm_callback, _coex_schm_status_bit_set,
_coex_schm_status_bit_clear, _coex_schm_interval_get, _coex_schm_curr_period_get,
_coex_schm_curr_phase_get, _interrupt_enable, _interrupt_disable,
_esp_hw_power_down, _esp_hw_power_up, _ets_backup_dma_copy, _ets_delay_us,
_btdm_rom_table_ready, _coex_bt_wakeup_request, _coex_bt_wakeup_request_end,
_get_time_us, _assert
```

Note the differences from the Wi-Fi vtable: **no NVS, no timers, no PHY, no
event post**; instead interrupt allocation/enable/disable, low-power-clock
conversion, sleep phases, and two "hardware power down/up" hooks. NuttX leaves
`_interrupt_handler_set_rsv`, `_cause_sw_intr_to_core`, `_btdm_sleep_exit_phase1`,
`_btdm_sleep_exit_phase2`, `_coex_core_ble_conn_dyn_prio_get` as **NULL**
(`:503-543`) — null slots are evidently tolerated on the BLE-only path.

### 4.3 Register-level bring-up

`esp32s3_bt_controller_init()` (`:3075-3205`), in order:

```c
cfg->controller_task_stack_size/prio/run_cpu = CONFIG_ESPRESSIF_BLE_TASK_*;
cfg->magic = ESP_BT_CTRL_CONFIG_MAGIC_VAL;
#if CONFIG_MAC_BB_PD          /* dead code in NuttX */
esp_mac_bb_pd_mem_init();
#endif
esp_phy_modem_init();
esp_bt_power_domain_on();                    /* :665, see below */
btdm_controller_mem_init();                  /* btdm_controller_rom_data_init() */
g_osi_funcs_p = kmm_malloc(...); memcpy(&g_osi_funcs);
btdm_osi_funcs_register(g_osi_funcs_p);      /* blob checks magic/version */
btdm_controller_get_compile_version();
btdm_low_power_mode_init(cfg);
coex_init();                                 /* if ESPRESSIF_WIFI_BT_COEXIST */
periph_module_enable(PERIPH_BT_MODULE);      /* BT_BASEBAND_EN, BT_LC_EN clocks */
periph_module_reset(PERIPH_BT_MODULE);       /* pulse BTBB/BTBB_REG/RW_BTMAC/BTLP resets */
btdm_controller_init(cfg);
```

`esp_bt_power_domain_on()` (`:665-673`) is the BT analogue of §2.3:

```c
modifyreg32(RTC_CNTL_DIG_PWC_REG, RTC_CNTL_BT_FORCE_PD,  0);   /* 0x60008090 &= ~BIT(11) */
modifyreg32(RTC_CNTL_DIG_ISO_REG, RTC_CNTL_BT_FORCE_ISO, 0);   /* 0x60008094 &= ~BIT(22) */
esp_wifi_bt_power_domain_on();                                  /* shared modem reset 0x2A1F */
```

`esp32s3_bt_controller_enable(ESP_BT_MODE_BLE)` (`:3264-3340`):

```c
esp_phy_enable(PHY_MODEM_BT);            /* comment: order is phy_enable -> bt_bb_v2_init_cmplx -> coex_pti_v2 */
coex_enable();
sdk_config_extend_set_pll_track(false);  /* PLL track is disabled for BLE on C3/S3 */
btdm_controller_enable(mode);
```

BT clock bits are **not** in `0x78078F`: `SYSTEM_BT_BASEBAND_EN = BIT(11)` and
`SYSTEM_BT_LC_EN = BIT(16)|BIT(17)`. Our dump of `WIFI_CLK_EN` (`0xfffce7bf`)
shows bits 11, 16 and 17 **clear**, i.e. BT is still unclocked — expected, but
worth recording: enabling BLE needs `periph_module_enable(PERIPH_BT_MODULE)`
(which is `periph_ll_enable_clk_clear_rst`, setting those three bits and
clearing the BT reset bits) *and* the BT branch of `esp_wifi_bt_power_domain_on`.

Interrupts: the controller allocates its own via `_interrupt_alloc` →
`esp_setup_irq(source, 2, ESP_IRQ_TRIGGER_LEVEL, ...)`
(`:719-760`), i.e. level-triggered, NuttX IRQ priority 2. NuttX marks
`_interrupt_free` as `DEBUGPANIC()` (never freed).

### 4.4 Linker / memory

Unlike ESP32 (which needs `_bt_controller_bss_start/_data_start` linker symbols,
`boards/xtensa/esp32/common/scripts/esp32_sections.ld:317`), the S3 adapter only
*declares* those symbols (`:485-490`) and never uses them: on S3 the controller's
BSS comes from the blob's own sections and `btdm_controller_rom_data_init()`.
So no extra linker symbols are needed for BLE on S3 — but the `libbtdm_app.a`
`.bss` is ~100 KB+ and must land in DRAM.

### 4.5 Effort estimate for the Inferno port

* **Shim**: 60 slots, but ~35 of them are the same primitives we already have
  (sem, mutex, queue, task). Net-new work: interrupt alloc/enable/disable,
  `_read_efuse_mac`, `_get_time_us`, `_srand/_rand`, `_ets_delay_us`,
  `_assert`, lpcycles conversions, and stubs for the sleep phases (they are
  only entered if light sleep is enabled).
* **Bring-up**: one more register sequence (BT PD/ISO, BT clocks, BT reset) plus
  `esp_phy_enable(PHY_MODEM_BT)` and `btdm_controller_init/enable`.
* **Blob size**: `libbtbb.a` (23 KB) + `libbtdm_app.a` (1.5 MB), BSS/DRAM
  heavier than Wi-Fi's control plane.
* **Host stack**: none required for "controller runs"; if we want GAP/GATT, we
  need either NimBLE (portable, ~200 KB, needs an OS abstraction layer of its
  own) or a minimal HCI host. That is the dominant cost, not the controller.
* **Risk**: the same class of risk as Wi-Fi — the controller asserts if the
  PHY/coex state is wrong; but BLE has *fewer* preconditions (no NVS, no
  supplicant, no netdev).

Rough sizing: **shim + bring-up ≈ the same order of work as the Wi-Fi shim we
already did** (the vtable is half the size and has no NVS/timer/event layer), and
**a usable BLE stack is a separate project**.

---

## 5. Flash, partitions, NVS, PHY data

NuttX needs, for a working Wi-Fi:

| Item | NuttX | Why |
|---|---|---|
| `nvs` partition | **not needed** | `nvs_enable = 0`; all `_nvs_*` slots are `DEBUGPANIC()` |
| `phy` partition | **not needed** | `CONFIG_ESP_PHY_MULTIPLE_INIT_DATA_BIN` embeds init data; cal-data storage is `#undef`'d, so `register_chipv7_phy(..., PHY_RF_CAL_FULL)` runs every boot |
| calibration data in NVS | **not needed** | same |
| partition table | needed for the app image only (`ESP32S3_PARTITION_TABLE`, `esp32s3_partition.c`) | bootloader/app layout |
| SPI flash driver | needed (`esp_wireless_init()` guard in the BLE path, `CONFIG_ESPRESSIF_SPIFLASH`) | the radio's IRAM code needs the cache enabled again after flash ops |

For our port this means: **the NVS question is a red herring for the stall.**
We can pass `nvs_enable = 0` and never implement the NVS slots, exactly like
NuttX. The only flash-related constraint that remains is the cache-off window
(see G6).

---

## 6. Gotchas and workarounds found in the NuttX source

**G1 — the HR timer must exist before the radio.** `esp_wifi_api.c:126-151`
explains it: the first RF enable reaches `phy_track_pll_init()`, which calls
`esp_timer_create()`/`esp_timer_start_periodic()` inside `ESP_ERROR_CHECK()`.
Those only work after `esp_timer_init()` has created the timer task and installed
its ISR. NuttX therefore calls `esp_hr_timer_init()` first and makes the call
idempotent. *For us*: our `ets_timer`/`esp_timer` equivalent must be alive and
its task must be able to run before `_phy_enable` is called.

**G2 — `esp_wifi_init()` must be called exactly once.** NuttX's pinned
`wifi_init.c` was patched to return `ESP_ERR_INVALID_STATE` on a second call
(`esp-hal-3rdparty/.../wifi_init.c:357-361`), and the adapter guards it with
`g_common_wifi.driver_init` (`esp_wlan_netdev.c:1112-1135`). A second init
re-registers interrupts and leaks.

**G3 — `esp_wifi_start()` is called on `ifup`, not at boot.**
`esp_wlan_netdev.c:237`. Booting to a shell does not start the radio; `ifup wlan0`
does. (Our port starts it during bring-up — legal, but it means the radio starts
with the scheduler in whatever state we happen to be in; see G9.)

**G4 — `_wifi_clock_enable` is a no-op on S3.** `SYSTEM_WIFI_CLK_WIFI_EN_M == 0`
(`soc/esp32s3/register/soc/syscon_reg.h:169-178`). All the clocking happens via
`0x78078F` (common) and `periph_module_enable(PERIPH_BT_MODULE)` for BT. Do not
read meaning into the `_wifi_clock_enable` slot.

**G5 — `_wifi_reset_mac` is narrower than the modem reset.**
`periph_module_reset(PERIPH_WIFI_MODULE)` pulses `WIFIMAC_RST` only
(`clk_gate_ll.h`, `periph_ll_get_rst_en_mask`), while the power-up path pulses
`MODEM_RESET_FIELD_WHEN_PU = 0x2A1F` (BB|FE|MAC|BTBB|BTMAC|RW_BTMAC|RW_BTMAC_REG|BTBB_REG).

**G6 — Wi-Fi interrupts must be marked non-IRAM.** `set_intr_wrapper`
(`esp32s3_wifi_adapter.c:1755-1815`) registers the vector and then calls
`esp_intr_set_in_iram(handle, false)`, because the driver's
`esp_intr_noniram_disable()` masks those lines while SPI flash holds the cache
off. It also *reuses* the previously registered handle because the blob calls
`_set_intr` on every `esp_wifi_start()` and nothing clears it in between. For an
Inferno port with the cache off during flash writes, the same rule applies or the
MAC ISR will execute from a cache-missed address.

**G7 — event groups are unimplemented and unused.** `esp_event_group_create()`
is `DEBUGPANIC()` (`:1324-1400`). The Wi-Fi path never calls it. Our shim can
skip them.

**G8 — `ets_timer` is `esp_timer`-backed; `setfn` allocates.** `_timer_setfn`
(`:2090-2130`) calls `esp_timer_create()` every time a new `ets_timer` is
created, so `setfn` **can fail and can allocate**. `chm_init`'s two `setfn`
calls in our trace are therefore not just "arm two timers": each creates an
`esp_timer` in the esp_timer task's context at `arm` time. If our timer layer
defers the callback into a context that cannot run (boot context, no scheduler),
`chm_init`'s channel-change timer never fires.

**G9 — the whole API is serialised by a mutex.** `esp_wifi_lock()` is
`nxmutex_lock(&g_wifiexcl_lock)` (`esp_wifi_utils.c:768-790`) and is taken in
init, set_mode, start, scan, connect. Two tasks calling `esp_wifi_*`
concurrently is the normal NuttX case (init from bring-up, start from `ifup`).

**G10 — the supplicant is heavy and separate.** `esp_supplicant_init()` is
called from `esp_wifi_init()` only when WPA is enabled, and drags in
`wpa_supplicant` + `mbedtls` sources listed in `Wireless.cmake` (hundreds of
files). Open networks do not need it; WPA2-PSK does.

**G11 — `CONFIG_MAC_BB_PD` is off in NuttX.** All `esp_mac_bb_pd_*`,
`esp_register_mac_bb_pd_callback` and the power-down hooks in the BLE adapter are
`#if CONFIG_MAC_BB_PD` and therefore *not* part of a NuttX build. If our port ever
enables MAC/BB power-down, the register-level story changes completely
(`esp_mac_bb_power_up()` calls `esp_wifi_bt_power_domain_on()`).

**G12 — BLE-only builds skip Wi-Fi entirely.** `ESPRESSIF_BLE` selects only
`ESPRESSIF_WIRELESS`; BLE brings up its own PHY enable path
(`esp_phy_enable(PHY_MODEM_BT)`), coex is optional
(`ESPRESSIF_WIFI_BT_COEXIST` defaults to y only when both are on), and the
controller is the C3-family binary.

---

## 7. Side-by-side with the inferno-sticky port

What our port does today (from `docs/port-plan.md` §88-89 and the task
description) versus what NuttX/IDF do:

| Step | inferno-sticky | NuttX / IDF | Verdict |
|---|---|---|---|
| OSI vtable | 120 slots, v8, magic `deadbeaf` | same table, copied from IDF S3 `esp_adapter.c` | ✅ same |
| Semaphores / queues / mutexes | real blocking (kernel semaphores, queues, mutexes) | NuttX sems, POSIX mqueues, pthread mutexes | ✅ equivalent |
| ppTask | kproc, blocks/ wakes correctly | `kthread_create` with prio remap | ✅ equivalent |
| `ets_timer` | timer kproc | IDF `esp_timer` task | ⚠️ check the callback really runs (G8) |
| `esp_wifi_init_internal` | → 0 | → 0 | ✅ |
| Clock enable | `WIFI_CLK_EN |= 0x78078F` (observed `0xfffce7bf`) | `wifi_bt_common_module_enable()` = same mask; `wifi_module_enable()` is a no-op | ✅ identical, **not the bug** |
| Reset | "MAC reset only" (bit 2 of `WIFI_RST_EN`) | `periph_module_reset(PERIPH_WIFI_MODULE)` = bit 2 **for API calls**, but power-up pulses `0x2A1F` (BB+FE+MAC+BT) | ❌ **different** |
| Modem power domain | not done | `DIG_PWC &= ~WIFI_FORCE_PD`, 10 µs, `DIG_ISO &= ~WIFI_FORCE_ISO` | ❌ **missing** |
| PHY init | `register_chipv7_phy(init_data, cal, FULL)` directly | `esp_phy_enable(PHY_MODEM_WIFI)` → common clock + phy module clock + cal + PLL track | ❌ **incomplete** |
| `phy_wifi_enable_set(1)` | not called | called in the `_phy_enable` slot by every chip family | ❌ **missing** |
| PLL tracking | not done | `phy_track_pll_init()` + `phy_track_pll()` (esp_timer) | ❌ missing (impact unknown, low cost to add) |
| NVS | emulated/attempted | not used at all (`nvs_enable = 0`) | ✅ / irrelevant |
| coex | `_coex_enable` stub returning 0 | real `libcoexist.a` (`coex_init`, `coex_enable`) | ⚠️ stubbing coex is *probably* fine for a single-radio start, but it is not what NuttX does |
| interrupt routing | our own | `_set_isr` = `xt_set_interrupt_handler`, `_set_intr` = ROM matrix route + non-IRAM flag | ✅ equivalent |
| boot context | init+start in a kproc | init at bring-up, **start at ifup**, both task context | ⚠️ they never start the radio before `nx_start`; we did (and also tried kproc) |

### 7.1 Where the remaining difference can possibly live

`hal_init` runs in `libpp.a`; `hal_mac.o` writes only to the `0x60033xxx`,
`0x600343xx` and `0x600350xx` windows. It writes **no** clock, reset or power
register (verified by scanning every `0x60000000-0x6009FFFF` literal in the
object). Therefore, whatever makes `0x60033d14` answer must have been done
*before* `hal_init`, by code outside `hal_mac.o`. The candidates, in decreasing
order of likelihood, are exactly the three deltas in §7: the broad modem reset
pulse, the power-domain/ISO sequence, and the full `esp_phy_enable()` +
`phy_wifi_enable_set(1)`.

The observed readback (`0x60033d14` never retains bit 1, always reads 0) is
consistent with a block whose bus/clock domain is not fully out of reset: a
register that latches `2` and then waits for hardware to set bit 0 will read
back as 0 forever if the flop is held in reset, even though the write "lands".

---

## 8. The `0x60033d14` register: what can be proven from the blobs

Evidence gathered locally from `esp-idf/components/esp_wifi/lib/esp32s3/libpp.a`
(read-only; the archive was copied to `/tmp` for the scan):

* The constant `0x60033d14` appears **twice in `libpp.a`, both in `hal_mac.o`**,
  never in `libphy.a`, `libnet80211.a`, `libcoexist.a` or `libbtdm_app.a`.
* `hal_mac.o` also references the following literals in the same block:
  `0x60033000`, `0x60033004`, `0x60033020/24`, `0x60033064`, `0x60033080-0x600330a0`,
  `0x600330d8`, `0x600330e8`, `0x60033100-0x6003316c`, `0x600332b0-0x600332b8`,
  `0x60033404-0x60033414`, `0x60033c00`, `0x60033c10-0x60033c94`,
  `0x60033ca0`, `0x60033d04`, **`0x60033d14`**, `0x60034318-0x60034334`,
  `0x60035000`, `0x6003500c-0x60035034`, `0x6003507c`, `0x60035128`,
  `0x6001c860`, `0x6001c87c`, `0x60029800`.
* `0x6003507c` is the **WDEV RNG data register** (`WDEV_RND_REG` in NuttX's
  `arch/xtensa/src/esp32s3/hardware/wdev_reg.h` and in IDF), which identifies
  `0x60035000` as the WDEV block. The `0x60033000`/`0x60033c00`/`0x60034300`
  windows are the MAC/DMA blocks used by `libpp`.
* `hal_mac.o` contains **no** `0x60026xxx` (SYSCON) and **no** `0x60008xxx`
  (RTC_CNTL) literals.

What this rules out: "the blob's HAL forgot to un-gate it". What it does not
tell us: which specific hardware FSM sets bit 0. No public IDF 5.5.6 header
defines that address, so the register is undocumented; the only usable oracle is
a working firmware (NuttX/IDF) or a chip with a debugger.

**Cheap discriminating experiments** (for the hardware round, not this session):

1. Dump, at the moment `hal_init` starts spinning (before and after 5 s):
   `0x60033d14`, `0x60033d04`, `0x60033c00`, `0x6003507c`,
   `0x60008090` (DIG_PWC), `0x60008094` (DIG_ISO), `0x60026014`, `0x60026018`.
   * If `0x6003507c` returns changing values, the WDEV block is clocked and the
     problem is specific to the MAC window (or to `0xd14`).
   * If `DIG_PWC` bit 30 (`WIFI_PD_EN`) or `DIG_ISO` bit 28 (`WIFI_FORCE_ISO`)
     is set, we have found the gate.
2. Write a known pattern to a scratch-looking MAC register (`0x60033c00` or
   `0x60033d04`) and read it back. A write that does not stick anywhere in the
   window means the window is not responding at all, not that the handshake is
   special.
3. Only after 1-2: apply the IDF power-up sequence (DIG_PWC/CLK_EN/RST_EN 0x2A1F/
   DIG_ISO) *before* `esp_wifi_init_internal`, and re-run.

---

## 9. Prioritised action list

Ordered by (probability of unblocking the stall) × (cost). All register work is
"before `esp_wifi_init_internal`", i.e. in our `esp_wifi_init` plumbing, not in
the vtable.

### P0 — reproduce IDF's power-up, in IDF's order

1. **Add `esp_wifi_power_domain_on()`** and call it once at the top of our
   `esp_wifi_init` (before the blob's `esp_wifi_init_internal`):
   ```
   *(u32*)0x60008090 &= ~(1u<<17);      /* RTC_CNTL_DIG_PWC: WIFI_FORCE_PD off */
   delay_us(10);
   *(u32*)0x60026014 |= 0x78078F;       /* WIFI_CLK_EN: wifi+bt common */
   *(u32*)0x60026018 |= 0x2A1F;         /* modem reset: BB|FE|MAC|BTBB|BTMAC|... */
   *(u32*)0x60026018 &= ~0x2A1F;
   *(u32*)0x60008094 &= ~(1u<<28);      /* RTC_CNTL_DIG_ISO: WIFI_FORCE_ISO off */
   ```
   Keep the common clock enabled afterwards (our later PHY step does it anyway;
   IDF's refcounting turns it off again here).
2. **Make `_phy_enable` the full sequence**: `esp_phy_enable(PHY_MODEM_WIFI)`
   semantics — common clock, `CLK_EN |= 0x400000`, `register_chipv7_phy(...,
   FULL)`, then **`phy_wifi_enable_set(1)`** — and `_phy_disable` the reverse
   (we already write `_phy_disable`? if not, add `phy_wifi_enable_set(0)`).
   If linking `libphy.a`'s `register_chipv7_phy` works today, linking
   `phy_wifi_enable_set` costs nothing.
3. **Instrument the eight registers of §8** in the existing watchdog dump and run
   one board round. This is the experiment that either confirms the reset/PD
   theory or redirects us.

### P1 — close the smaller gaps

4. **`phy_track_pll_init()`/`phy_track_pll()`** equivalents (an `esp_timer`
   periodic call). Low risk, matches IDF. If our timer layer cannot run a 1 s
   periodic callback from a kproc, this will show up here first.
5. **Replace `_coex_enable` stub** with a real `libcoexist.a` link if and only if
   P0 does not unblock: the stub returns 0 and never touches the MAC, but
   `coex_init()` + `coex_enable()` is what NuttX does and coex does program PTI
   tables that the MAC reads.
6. **Keep the `_wifi_reset_mac` + `_wifi_clock_enable` slots** as they are
   (bit 2 pulse / no-op) — that matches IDF on S3; do not "fix" them.

### P2 — hygiene that will bite later

7. Serialise the whole API with one recursive mutex (G9) and make sure
   `esp_wifi_start` can only run from task context with the esp_timer task alive
   (G1, G2, G3).
8. Do not configure NVS (`nvs_enable = 0`), do not implement `_nvs_*`, do not
   expect a `phy` partition (G/"§5").
9. Plan the IRAM/DRAM split of `libpp.a`/`libnet80211.a` sections if we ever
   enable the flash cache-off path (G6); currently our image keeps everything in
   DRAM, which sidesteps it.

### P3 — BLE (only after Wi-Fi associates)

10. Reuse the Wi-Fi shim primitives; add the 60-slot `btdm_osi_funcs_t`
    (magic `0xfadebead`, version `0x0001000a`), the BT power/clock/reset
    sequence, `esp_phy_enable(PHY_MODEM_BT)`, `btdm_controller_init/enable`.
11. Decide the host stack before writing code: HCI-over-VHCI is the only
    OS-independent seam (NuttX's own `bt_driver` model shows how thin it is);
    GAP/GATT means porting NimBLE's OS abstraction too.

### Recommended next step

**P0.1 + P0.2 in one build, with P0.3's register dump.** The reset/PD delta is
the only difference we have found that (a) is register-level, (b) happens before
`hal_init`, and (c) plausibly gates an entire `0x60033xxx` window. If the dump
after that change shows `0x60033d14` retaining its bit or `hal_init` returning,
we have the answer; if it shows `DIG_PWC`/`DIG_ISO` already correct and a dead
window, the next question becomes "who resets/unclocks the MAC between PHY init
and `hal_init`", and the answer will be in the blob's own startup path
(`wifi_hw_start` → `ic_mac_init`), which we can trace with the existing
`WIFITRACE` slot trace.

---

## 10. References

Upstream:

* NuttX: <https://github.com/apache/nuttx>, commit
  `f658ec196ed59aa8dc91ebeb5d21f9f60ced43c2`.
* Espressif HAL for 3rd-party platforms (blobs + IDF glue NuttX compiles):
  <https://github.com/espressif/esp-hal-3rdparty>, commit
  `cf95a27f2aa263d77c7a8d7f56007abfc899fc47`.
* ESP-IDF v5.5.6 (in the project repo, read-only reference for register
  definitions): `esp-idf/components/soc/esp32s3/register/soc/{syscon,rtc_cntl}_reg.h`,
  `components/hal/esp32s3/include/hal/clk_gate_ll.h`,
  `components/esp_wifi/esp32s3/esp_adapter.c`.

NuttX (paths relative to the clone at `/Users/anderson/repos/nuttx-ref/nuttx`):

| Path | What |
|---|---|
| `arch/xtensa/src/esp32s3/esp32s3_wifi_adapter.c` | Wi-Fi OSI vtable (120 slots) + every adapter function |
| `arch/xtensa/src/esp32s3/esp32s3_ble_adapter.c` | BLE OSI vtable, BT power/clock, controller init/enable |
| `arch/xtensa/src/esp32s3/esp32s3_ble.c` | VHCI ↔ NuttX `bt_driver` glue |
| `arch/xtensa/src/esp32s3/Make.defs` | pinned `ESP_HAL_3RDPARTY_VERSION` |
| `arch/xtensa/src/esp32s3/hal.mk` | IDF PHY sources compiled (`phy_init.c`, `phy_init_data.c`, `phy_common.c`) |
| `arch/xtensa/src/esp32s3/hardware/{esp32s3_syscon.h,esp32s3_apb_ctrl.h,wdev_reg.h}` | our copies of the S3 register definitions |
| `arch/xtensa/src/common/espressif/Wireless.cmake`, `Wireless.mk` | blob list, IDF source list (`wifi_init.c`, supplicant, mbedtls), linker script fragments |
| `arch/xtensa/src/common/espressif/esp_wifi_api.c` | `esp_wifi_init`/`set_mode`/`start` call order, `nvs_enable = 0`, HR-timer note |
| `arch/xtensa/src/common/espressif/esp_wlan_netdev.c` | netdev, `ifup` → `esp_wifi_start` |
| `arch/xtensa/src/common/espressif/esp_wifi_utils.c` | `esp_wifi_lock` (global mutex) |
| `arch/xtensa/src/common/espressif/Kconfig` | `ESPRESSIF_WIFI/BLE/WIFI_BT_COEXIST` |
| `boards/xtensa/esp32s3/esp32s3-devkit/src/esp32s3_bringup.c` | board order: coex → BLE → WLAN |
| `boards/xtensa/esp32s3/common/scripts/esp32s3_sections.ld` | blob section → IRAM/DRAM/PSRAM mapping |
