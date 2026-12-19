# WiFi/BLE do ESP32-S3 dentro do kernel Inferno — reconhecimento

> **English summary — the body of this document is in Portuguese.** It is the
> feasibility study as written before any WiFi code existed; this summary is the
> reference for its verdict and numbers.
>
> **What it is.** A read-only reconnaissance of running the Espressif WiFi/BLE
> blobs as libraries inside the bare-metal Inferno kernel (ABI `call0`), with an
> RTOS shim and without a second OS or a dedicated core. It inventories the
> archives, maps their imports and entry points, and measures the cost of the
> minimum link.
>
> **What it decides.** Viable with caveats: the blobs import no FreeRTOS symbol
> at all — the contract is the 120-slot `wifi_osi_funcs_t` vtable (480 B, 96
> slots actually used), plus 28 non-ROM external symbols. The minimum link costs
> 287,685 B of `.text`, 47,938 B of `.rodata` and 13,652 B of DRAM, with 16–42 KB
> of RX/TX buffers. The radio needs two level-1 interrupt lines (MAC on CPU int
> 0, baseband on int 9), and the kernel must implement window overflow/underflow
> and genuinely blocking OS slots before `esp_wifi_init` can complete. This is
> cheaper than a companion-core design or a native driver.
>
> **What remains open.** The walking skeleton described in §10: the blocking
> slots, a real `ppTask`, PHY/clock/reset, NVS storage, the event loop, and
> wiring the MAC/BB interrupts. A later round implemented the vtable, the blob
> link and the init experiment; the radio still does not associate (it stalls at
> the MAC handshake). BLE is untouched.

**Escopo:** medir a viabilidade de rodar os blobs de WiFi/BLE da Espressif
*como bibliotecas* dentro do kernel bare-metal do Inferno (ABI `call0`), com
um shim de RTOS, **sem segundo sistema operacional e sem dedicar um core**.
Nada foi compilado, gravado ou alterado: só leitura dos `.a` do IDF e dos
fontes do Inferno, com o toolchain oficial.

| Item | Valor |
|---|---|
| IDF | `esp-idf/version.txt` = **v5.5.6** |
| Submódulos dos blobs | `esp_wifi/lib` @ `61bbece`, `esp_phy/lib` @ `5695f4f`, `esp_coex/lib` @ `02c5707`, `bt/controller` @ `880a203a` |
| Toolchain | `.espressif/tools/xtensa-esp-elf/esp-14.2.0_20260121/…/bin/xtensa-esp-elf-{ar,nm,objdump,readelf}` (14.2.0) |
| Alvo | ESP32-S3 (LX7), 64 registradores de endereço, `XCHAL_WINDOWED=1`, sem MMU |
| Kernel | `inferno-os/os/esp32s3/` — `-mabi=call0`, DRAM `0x3FC88000..0x3FCEF000`, PSRAM 8 MB |
| Scripts | `scripts/recon/{lib,01-inventory,02-imports,03-entrypoints,04-memory}.sh`, `linkgraph.py`, `vtable.py`, `entry.py`, `slots.py` |
| Saídas brutas | `/tmp/wifi-recon/` (`OUT=/tmp/wifi-recon`) |

## TL;DR — veredito

**Viável com ressalvas.** O custo real é muito menor do que o número de
símbolos indefinidos sugere, porque a Espressif **já isolou o SO atrás de uma
vtable versionada** (`wifi_osi_funcs_t`, 120 slots, 480 B): os blobs de WiFi
**não importam um único símbolo de FreeRTOS**. O que falta não é "implementar
762 funções do FreeRTOS", é:

1. **120 slots da vtable** (96 são realmente tocados no caminho de
   init/start/scan/connect), sendo 35 de SO de verdade (semáforo, mutex, fila,
   event group, task), 12 de NVS, 10 de heap, 5 de timer, 6 de ISR, 13 de
   PHY/clock e 23 de coexistência;
2. **28 símbolos externos** (não-ROM) — e só 4 exigem código real
   (`*_printf`, `phy_enter/exit_critical`, `hexstr2bin`); o resto é dado,
   `puts/sprintf` ou stub de mesh;
3. **infraestrutura que o kernel do Inferno *não tem hoje*:** dispatcher de
   interrupção nível 1 e handlers de *window overflow/underflow* — os 16
   vetores de `os/esp32s3/trap.S` saltam todos para um handler que imprime e
   para. Sem isso o blob nem chega a `esp_wifi_init`.

O que **não** é problema: lwIP (0 imports), segundo core, MMU, e a ABI
windowed (o padrão `callx8` + `psram_romcall` já está provado no port).

Os três números que decidem:

| | |
|---|---|
| **APIs a shimar** | **120 slots** de vtable (480 B) + **28 símbolos** externos; 96 slots usados, 24 nunca chamados no caminho puxado |
| **Memória** | **287.685 B de `.text`** (IROM) + 47.938 B `.rodata` + 13.652 B de `.data`+`.bss` (DRAM) + buffers de RX/TX (16–42 KB) — contra **241 KB de DRAM livre** no Inferno e 8 MB de PSRAM |
| **Interrupções** | **2 linhas**: MAC em `CPU int 0` (`wDev_ProcessFiq`, prio 1) e BB em `CPU int 9` (`bb_intr_handl`); ambas nível 1, registradas por `_set_intr`/`_set_isr`/`_ints_on` |

---

## 1. Inventário dos blobs

Arquitetura: **Xtensa, 32 bits, little-endian, ABI windowed**. Provas por
objeto (`readelf -h` + `objdump -d`): `e_flags = 0x300` e somente instruções
`entry`/`retw.n`/`callx8`/`callx12` — **zero** `ret`/`call0`. Um objeto de
cada arquivo foi amostrado; os 8 amostrados deram o mesmo resultado (script
`01-inventory.sh`).

| Arquivo (S3) | bytes | KB | objs | indef. | definidos | papel |
|---|---:|---:|---:|---:|---:|---|
| `esp_wifi/lib/esp32s3/libnet80211.a` | 1.427.796 | 1.394 | 50 | 762 | 1.181 | 802.11 MAC, scan/connect, API `esp_wifi_*` |
| `esp_wifi/lib/esp32s3/libpp.a` | 707.008 | 690 | 30 | 510 | 939 | packet processor, LMAC/HAL, TX/RX, task `ppTask` |
| `esp_wifi/lib/esp32s3/libcore.a` | 4.848 | 4,7 | 1 | 4 | 8 | `misc_nvs` (wrapper de NVS do blob) |
| `esp_wifi/lib/esp32s3/libwapi.a` | 52.394 | 51 | 3 | 26 | 25 | WAPI (padrão chinês), **não** é o supplicant WPA |
| `esp_wifi/lib/esp32s3/libespnow.a` | 65.080 | 63 | 2 | 57 | 48 | ESP-NOW |
| `esp_wifi/lib/esp32s3/libsmartconfig.a` | 197.730 | 193 | 8 | 97 | 154 | SmartConfig |
| `esp_wifi/lib/esp32s3/libmesh.a` | 995.432 | 972 | 15 | 300 | 596 | mesh (802.11s da Espressif) |
| `esp_phy/lib/esp32s3/libphy.a` | 257.184 | 251 | 22 | 137 | 294 | PHY/RF, calibração, `register_chipv7_phy_init_param` |
| `esp_phy/lib/esp32s3/libbtbb.a` | 23.346 | 22 | 1 | 4 | 32 | baseband de BT |
| `esp_coex/lib/esp32s3/libcoexist.a` | 110.772 | 108 | 11 | 47 | 208 | árbitro de coexistência WiFi/BT |
| `bt/controller/lib_esp32c3_family/esp32s3/libbtdm_app.a` | 1.543.778 | 1.507 | 102 | 1.368 | 1.675 | controlador BLE (BTDM) |
| `…/esp32s3/libbtdm_app_flash.a` | 1.794.170 | 1.752 | — | — | — | variante "tudo em flash" (não usada) |
| `esp_phy/lib/esp32s3/librftest.a`, `libbttestmode.a` | 261.298 / 229.768 | 255 / 224 | — | — | — | RF/BT test mode (não usar) |

Conjunto mínimo para scan/connect = `net80211 + pp + core + wapi + phy`
(**2.449.230 B ≈ 2,39 MB** de arquivo; com mesh/espnow/smartconfig vai a 3,7 MB;
somando BLE, 5,2 MB). O que entra na imagem é bem menos — ver §4.

Notas:
- `libcore.a` tem 1 objeto e 8 símbolos: é o `misc_nvs` (lê/escreve config do
  WiFi via NVS).
- `libwapi.a` **não** é o `wpa_supplicant`: o supplicant WPA/WPA2/WPA3 do IDF
  é **código-fonte** (`esp-idf/components/wpa_supplicant/src`, ~3 MB de
  fonte) e os blobs definem **1** símbolo dessa família
  (`wpa_crypto_funcs_init`). Ou seja: **rede aberta não precisa de
  supplicant; WPA2-PSK precisa** (§6).
- Os blobs vêm sob a licença Apache-2.0
  (`esp-idf/components/esp_wifi/lib/LICENSE` na IDF v5.5.6): uma imagem
  que os leva tem de levar o aviso da Espressif junto (README, "Third-party
  code and data").

## 2. Mapa de importações

Método (`scripts/recon/02-imports.sh`): `nm -u` por arquivo → união do
conjunto → remove o que é definido dentro do próprio conjunto → remove o que a
máscara ROM do S3 exporta (`esp32s3.rom.ld` + symtab de
`.espressif/tools/esp-rom-elfs/20260528/esp32s3_rev0_rom.elf`, 5.237 símbolos)
→ o resto é a superfície do shim.

### 2.1 Funil (conjunto mínimo: net80211 + pp + core + wapi + phy)

| Etapa | símbolos |
|---|---:|
| indefinidos únicos na união | **1.362** |
| definidos dentro do conjunto (outro objeto/arquivo) | — 1.242 |
| **externos de verdade** | **120** |
| já fornecidos pela ROM do S3 | — 92 |
| **sobram para o shim** | **28** |

Com `mesh + espnow` no link, os 28 caem para **19** (9 símbolos `mesh_*`/
`ieee80211_vnd_mesh_*`/`mt_get_peer_info` são definidos por `libmesh.a`/
`libespnow.a`).

**Zero** símbolos de FreeRTOS em qualquer blob (`xQueue*`, `vTask*`,
`xSemaphore*`, `port*`, `pc*`, `ux*`: nenhum). Toda a interface de SO passa
pela vtable (§2.2).

### 2.2 A vtable `wifi_osi_funcs_t` — o verdadeiro contrato

`esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h`

- **120 slots de 4 bytes = 480 B** para o ESP32-S3 (o `#if` de C6/C5/C61, o de
  ESP32/S2 e o de HE ficam de fora; `_slowclk_cal_get` **entra** no S3).
- `ESP_WIFI_OS_ADAPTER_VERSION = 8`, `ESP_WIFI_OS_ADAPTER_MAGIC = 0xDEADBEAF`.
- Conferido **no binário**: `wifi_osi_funcs_register()`
  (`libnet80211.a:ieee80211_api.o`) lê a versão em `[a2+0]` e compara com 8, e
  o magic em `[a2+0x1dc]` — `0x1dc/4 = 119` = último slot. Fecha exatamente
  com 120 slots. (`scripts/recon/slots.py` extrai a ordem; o índice 93 é
  `_wifi_zalloc`, o que bate com o código: `movi a10, 0x244` = `zalloc(580)`.)

Categorias (120 slots):

| categoria | slots | usados no caminho puxado | exemplos |
|---|---:|---:|---|
| primitivas RTOS | 35 | 28 | `_semphr_*` (5), `_mutex_*`/`_recursive_mutex_create`/`_spin_lock_*` (7), `_queue_*` (8) + `_wifi_{create,delete}_queue` (2), `_event_group_*` (5), `_task_*` (7), `_wifi_thread_semphr_get` |
| heap | 10 | 7 | `_malloc`, `_free`, `_*alloc_internal`, `_wifi_{malloc,realloc,calloc,zalloc}` |
| NVS | 12 | 10 | `_nvs_{open,close,commit,set,get}_{i8,u8,u16,blob}`, `_nvs_erase_key` |
| ISR | 6 | 6 | `_set_intr`, `_clear_intr`, `_set_isr`, `_ints_on`, `_ints_off`, `_is_from_isr` |
| timers | 5 | 5 | `_timer_arm`, `_timer_arm_us`, `_timer_disarm`, `_timer_done`, `_timer_setfn` |
| PHY/clock/reset/mac | 13 | 10 | `_phy_enable`, `_phy_disable`, `_phy_update_country_info`, `_wifi_{reset_mac,clock_enable,clock_disable,rtc_enable_iso,rtc_disable_iso,apb80m_request,apb80m_release}`, `_read_mac`, `_slowclk_cal_get`, `_env_is_chip` |
| coexistência | 23 | 18 | `_coex_*` |
| log/tempo/random/misc | 16 | 12 | `_log_write`, `_log_writev`, `_log_timestamp`, `_esp_timer_get_time`, `_get_time`, `_get_random`, `_random`, `_get_free_heap_size`, `_event_post`, `_wifi_int_disable/restore`, `_dport_*`, `_version`, `_magic` |

(Total 120. `_task_yield_from_isr` está contado nas primitivas de task.)

### 2.3 Os 28 símbolos que sobram (o "shim de verdade")

| símbolo | origem real | custo |
|---|---|---|
| `WIFI_EVENT` | `esp_wifi/src/wifi_init.c:59` (`ESP_EVENT_DEFINE_BASE`) | 1 string |
| `net80211_printf`, `pp_printf` | `esp_wifi/src/lib_printf.c` | ~60 linhas (variádico) |
| `phy_printf` | `esp_phy/src/lib_printf.c` | idem |
| `phy_enter_critical`, `phy_exit_critical` | `esp_phy/src/phy_init.c:245` | 2 funções de 10 linhas (splhi/splx) |
| `hexstr2bin` | `wpa_supplicant/src/utils/common.c:80` | ~20 linhas |
| `regulatory_data`, `regdomain_table` | `esp_wifi/regulatory/esp_wifi_regulatory.c` | **tabelas de dados** (país→canais); dá para copiar o `.c` |
| `puts`, `sprintf` | newlib | ~50 linhas (ou usar o `print` do kernel) |
| `g_mt` | `B` em `libespnow.a` | 4 B |
| `g_espnow_user_oui` | `D` em `libespnow.a` | 4 B |
| `coex_pti_print` | referenciado por `libphy.a`; só existe em build com coex debug | stub vazio |
| `mesh_*` (8) + `ieee80211_vnd_mesh_*` (4) + `ieee80211_init_mesh_assoc_ie` + `mt_get_peer_info` (14) | `libmesh.a` (13) e `libespnow.a` (1) | linkar 180 KB de mesh **ou** stubs |

Ou seja: dos 28, **8 são triviais/dados/libc**, **14 vêm de mesh/espnow**
(stub ou link) e só **6 exigem código real** (`net80211_printf`, `pp_printf`,
`phy_printf`, `phy_enter_critical`, `phy_exit_critical`, `hexstr2bin`).
(`chip7_phy_init_ctrl`, que aparece como indefinido quando a PHY não está no
link, é um símbolo **comum** — `C` — dentro de `libphy.a`: resolve sozinho.)

### 2.4 O que a ROM já faz (92 símbolos — não implementar)

- **libc/libgcc**: `memcpy/memmove/memset/memcmp/strcpy/strlen/strncmp/strncpy/strnlen`,
  `roundup2`, `free`, e 16 helpers de soft-float (`__divdf3`, `__muldf3`,
  `__udivdi3`, `__floatunsidf`, …). O toolchain do Inferno é `call0`, mas a ROM
  é windowed: chamar via `callx8`, como o port já faz (`psram_romcall`).
- **Estado compartilhado com a ROM (~50 ponteiros)**: `g_osi_funcs_p`
  (`0x3fcef940`), `g_ic_ptr` (`0x3fcef84c`), `net80211_funcs` (`0x3fcef858`),
  `g_wifi_global_lock`, `pp_task_hdl`, `s_wifi_queue`, `g_scan`, `pTxRx`,
  `wDevCtrl_ptr`, tabelas de rate control (`rc11NSchedTbl_ptr`), etc.
  **Importante:** esses endereços ficam em `0x3FCEF800..0x3FCEFA00`, dentro de
  D/IRAM, **acima** de `0x3FCEF000`, que é exatamente onde o linker do Inferno
  termina a região `dram` (`LENGTH = 0x66000`). Não há colisão hoje — e não
  pode passar a haver.
- **Funções**: `esp_net80211_rom_version_get`, `esp_pp_rom_version_get`,
  `phy_get_romfuncs`, `ets_delay_us`, `ets_backup_dma_copy`,
  `rom_read_hw_noisefloor`, `rom_rx_gain_force`, `rom_phy_param_addr`.

Isso indica que a máscara ROM do S3 contém uma cópia do *net80211/pp* (ou pelo
menos o "esqueleto" de dados) — a lib em flash é a versão nova que reusa os
globais da ROM. Consequência prática: não podemos "esconder" esses símbolos;
temos que linkar contra `esp32s3.rom.ld` como a IDF faz.

## 3. Pontos de entrada — o que cada um toca

Ferramentas: `entry.py` (desassembla só a seção `.text.<fn>` e cruza com a
vtable), `vtable.py` (conta sítios de chamada por slot). Saída completa em
`/tmp/wifi-recon/03-entrypoints.txt` (`scripts/recon/03-entrypoints.sh`).

### 3.1 Camada de API (tudo em `libnet80211.a:ieee80211_api.o`)

| função | instruções | o que faz |
|---|---:|---|
| `esp_wifi_init_internal(config)` | 201 | `wifi_osi_funcs_register(config->osi_funcs)`; **`wifi_api_lock/unlock` ×7**; `pm_funcs_init`, `wdev_funcs_init`, `net80211_funcs_init`; `wifi_init_in_caller_task()`; `ieee80211_ioctl(...)`; 1 slot (`_wifi_zalloc`) |
| `esp_wifi_start()` | **34** | `wifi_init_completed()`; `_wifi_zalloc(24)`; grava o op `wifi_start_process`; **`ieee80211_ioctl(24)`** |
| `esp_wifi_connect_internal()` | **44** | `wifi_init_completed()`; `_wifi_zalloc(24)`; op `wifi_connect_process`; `ieee80211_ioctl` |
| `esp_wifi_scan_start()` | 210 | `wifi_init_completed()`; `_mutex_lock`; `scan_set_scan_id`; `ieee80211_regdomain_check_channel`; `memcpy`; op `wifi_scan_start_process`; `ieee80211_ioctl` |
| `esp_wifi_set_config()` | 59 | `memcpy` + `ieee80211_ioctl` |
| `esp_wifi_stop()` | 225 | `wifi_api_lock/unlock`, `ieee80211_ioctl` ×3, `_wifi_malloc` |

Padrão: **a API não faz trabalho — empacota um "process" e chama
`ieee80211_ioctl`**. `esp_wifi_start` tem 34 instruções. Isso é ótimo para nós:
o caminho crítico de API é trivial.

### 3.2 O despachante: `ieee80211_ioctl` (244 instruções)

Chama `_wifi_thread_semphr_get` (1×), `_semphr_take` (1×), `_free` (5×),
`wifi_api_lock/unlock`, `current_task_is_wifi_task`, `wifi_get_init_state`,
`pp_post`, `ieee80211_ioctl_process`.

Modelo de execução: quem chama a API **bloqueia no semáforo da própria task**
(`_wifi_thread_semphr_get`), o pedido vai por `pp_post` para a fila, a task
`ppTask` executa e dá `_semphr_give` no semáforo da task chamadora. É um IPC
síncrono de 1 task — não um scheduler completo.

### 3.3 A única task, a única fila, os dois ISR (`libpp.a`)

`pp_create_task` (`pp.o`):

```
_task_get_max_priority()            -> prioridade da wifi task = max − 2
_wifi_create_queue(200, 8)          -> 1 fila de 200 × 8 B (1.600 B estáticos)
_semphr_create(1, 0)                -> 1 semáforo binário
_task_create_pinned_to_core(ppTask, "ppTask", config_get_wifi_task_stack_size(),
                            NULL, max−2, &pp_task_hdl, core_id)   -> 1 task
```

`ic_set_interrupt_handler` (`if_hwctrl.o`):

```
hal_init()
_set_intr(cpu, source=2 /*WIFI_PWR*/, intr_num=0, prio=1)
_set_intr(cpu, source=0 /*WIFI_MAC*/, intr_num=0, prio=1)
_set_isr(n=0, wDev_ProcessFiq, NULL)
_ints_on(1 << 0)
```

`ic_bb_check_noise_init` (`if_hwctrl.o`): `_set_isr(9, bb_intr_handl, NULL)` +
`_ints_on(0x200)`.

`wifi_init_process` (`ieee80211_ioctl.o`): `_read_mac`, `wifi_nvs_init`,
`wifi_lmac_init`, `wifi_hmac_init`, `wifi_crypto_init`.

`wifi_hw_start`: `ic_mac_init` ×2, `chm_init`, **`ic_set_interrupt_handler`**,
`chip_enable`, `pm_noise_check_enable`, `pm_mac_wakeup`,
`_wifi_apb80m_request` ×2.

**Resumo do modelo de execução:** 1 task (`ppTask`, prioridade alta), 1 fila,
1 semáforo binário, 2 ISRs e timers. Não há *worker pool*, nem tasks por
interface, nem preempção entre iguais.

## 4. Requisitos de memória

### 4.1 O que o link mínimo realmente puxa

Simulação do *pull* do linker (`linkgraph.py`, roots =
`esp_wifi_init_internal`, `esp_wifi_start`, `esp_wifi_scan_start`,
`esp_wifi_connect_internal`, `esp_wifi_set_config`; ROM pré-resolvida como no
`rom.ld`):

| lib | membros puxados | `.text` | `.rodata` | `.data` | `.bss` |
|---|---:|---:|---:|---:|---:|
| libnet80211.a | 33 / 50 | 189.787 | 38.660 | 1.034 | 7.847 |
| libpp.a | 19 / 30 | 54.935 | 6.468 | 2.179 | 1.811 |
| libcore.a | 1 / 1 | 308 | 56 | 4 | 33 |
| libphy.a | 18 / 22 | 42.655 | 2.754 | 740 | 4 |
| **total** | **71 / 103** | **287.685** | **47.938** | **3.957** | **9.695** |

Dois fatos importantes:

1. **Init já puxa quase tudo.** Com roots = só `init+start`, o resultado é o
   *mesmo* (71 membros): `net80211_funcs_init` preenche as tabelas de ops com
   ponteiros para todos os subsistemas, então não existe "WiFi parcial" por
   menos de 280 KB de código.
2. `wapi` não entra (0 membros) para rede aberta.

### 4.2 IRAM

Somando as seções `.…iram*` de **todos** os objetos de
`net80211+pp+core+phy+coexist` (arquivos inteiros, não só os puxados):

| seção | bytes | quando vai para IRAM |
|---|---:|---|
| `.iram1` (libphy) | 7.411 | **sempre** |
| `.wifi0iram` | 11.807 | `CONFIG_ESP_WIFI_IRAM_OPT=y` (default **y**) |
| `.wifirxiram` | 5.537 | `ESP_WIFI_RX_IRAM_OPT=y` (default **y**) |
| `.wifislpiram` + `.wifiorslpiram` | 5.429 | `ESP_WIFI_SLP_IRAM_OPT` |
| `.wifislprxiram` | 8.573 | idem |
| `.wifiextrairam` | 6.337 | `ESP_WIFI_EXTRA_IRAM_OPT` |
| `.coexiram` | 583 | `ESP_WIFI_IRAM_OPT` |
| **total** | **45.677** | (44.885 B sem `libcoexist`) |

`esp-idf/components/esp_wifi/linker.lf` mostra o mapeamento
(`wifi_iram → iram0_text`, senão `flash_text`). **Nós podemos desligar todos os
opts e ficar com 7,4 KB de IRAM** (só a PHY) — o código roda do IROM como o
resto do kernel. O preço é throughput e a impossibilidade de rodar ISR com o
cache desligado (§8).

### 4.3 Buffers (escolhidos por nós em `wifi_init_config_t`)

`esp-idf/components/esp_wifi/include/esp_wifi.h:96` e `Kconfig`:

| item | default IDF | observação |
|---|---|---|
| `static_rx_buf_num` | 10 | ~1,6 KB cada → **16 KB** alocados no init |
| `static_tx_buf_num` | 16 | ~1,6 KB cada → **25,6 KB** no init |
| `dynamic_rx_buf_num` | 32 | sob demanda (até ~1,6 KB cada) |
| `dynamic_tx_buf_num` | 32 | sob demanda (tamanho do frame) |
| fila do `ppTask` | 200 × 8 B | **1,6 KB** estáticos (`_wifi_create_queue`) |
| pilha da wifi task | `wifi_task_stack_size` | campo do config (escolhemos; sugiro 6 KB) |
| `rx_ba_win`, `mgmt_sbuf_num`, `beacon_max_len` | 6 / 32 / 752 | AMPDU e mgmt |

Configuração enxuta possível: `static_rx=6`, `static_tx=0` (dinâmico),
`dynamic_tx=8` → ~10 KB de buffers em vez de 42 KB.

### 4.4 O que sobra no Inferno

De `inferno-os/os/esp32s3/kernel.map` (build desta árvore):

```
_bss_end   = 0x3fcaea4c      (fim do .bss do kernel)
_stack_top = 0x3fceeff0      (pilha de 16 KB logo abaixo → base ~0x3FCEAFF0)
fim da DRAM= 0x3FCEF000      (0x3FCEF000..0x3FCF0000 = dados da ROM; NÃO USAR)
DRAM livre = 247.220 B  ≈ 241 KB
PSRAM      = 8 MB (framebuffer 128 KB + pool do Dis 8.064 KB)
```

Balanço para o WiFi:

| recurso | precisa | livre | sobra |
|---|---:|---:|---:|
| IROM (flash, código) | 287.685 + 47.938 ≈ **328 KB** | 4 MB de `.irom` (imagem atual 696.608 B) | folga |
| DRAM (`.data`+`.bss`+buffers+pilhas) | 13,6 KB + 10–42 KB + ~8 KB ≈ **32–64 KB** | 241 KB (menos o pool do Dis) | **cabe** |
| IRAM | 7,4 KB (ou 45 KB com opts) | — (o kernel usa pouca) | cabe |
| PSRAM | 0 (o blob não usa PSRAM por padrão; `cache_tx_buf` pode usar) | 8 MB | folga |

**Conclusão:** o WiFi cabe, mas ele **come ~1/4 da DRAM livre** e **quase
dobra a imagem** (696 KB → ~1,0 MB). O ponto de atenção não é espaço, é
coexistência com o pool do Dis.

## 5. Interrupções

Fontes (`esp-idf/components/soc/esp32s3/include/soc/interrupts.h:18`):

| nº | nome | uso |
|---:|---|---|
| 0 | `ETS_WIFI_MAC_INTR_SOURCE` | **usado**: MAC, level |
| 1 | `ETS_WIFI_MAC_NMI_SOURCE` | NMI do MAC ("se o MAC tiver bug a corrigir em NMI") |
| 2 | `ETS_WIFI_PWR_INTR_SOURCE` | **usado**: power/clock |
| 3 | `ETS_WIFI_BB_INTR_SOURCE` | **usado**: BB, "calibração" |
| 4/5/6 | `ETS_BT_MAC/BT_BB/BT_BB_NMI` | BT |
| 7/8/9/10 | `ETS_RWBT`, `ETS_RWBLE`, `RWBT_NMI`, `RWBLE_NMI` | BT/BLE |

Como o IDF registra (`esp-idf/components/esp_wifi/esp32s3/esp_adapter.c:178`):

```
_set_intr  -> esp_rom_route_intr_matrix(cpu_no, intr_source, intr_num)
_set_isr   -> xt_set_interrupt_handler(n, handler, arg)     // tabela do IDF
_ints_on   -> esp_cpu_intr_enable(mask)                     // INTENABLE
_ints_off  -> esp_cpu_intr_disable(mask)
_is_from_isr -> !xPortCanYield()
```

Uso efetivo pelo blob (§3.3): `CPU int 0` para MAC+PWR (prio **1** → vetor de
nível 1, `VECBASE+0x40`) com handler `wDev_ProcessFiq`; `CPU int 9` para BB
com `bb_intr_handl`. O handler de nível 1 tem que ler `INTERRUPT`/`INTSET`,
demuxar e chamar `_xt_int_enter/_xt_int_exit` (IDF:
`components/xtensa/xtensa_intr_asm.S`, `xtensa_vectors.S`).

**O que o Inferno tem hoje:** nada disso.

- `os/esp32s3/trap.S:9-44`: os **16 vetores** (reset, nível 1, níveis 2-6,
  exceção, double exception, window overflow/underflow) saltam todos para
  `_vec`, que imprime `EXCCAUSE/EPC1/EXCVADDR` e **para** (`j 1b`).
- `os/esp32s3/main.c:325`: "este port ainda não tem interrupção de timer
  (clock.c), então não há `tsleep`".
- `spllo` existe (`l.s`, `rsil a2,0`) mas ninguém chama: o kernel roda com
  interrupções mascaradas.

Portanto, para hospedar o WiFi é **obrigatório** acrescentar ao kernel:

1. **vetor de nível 1** com dispatcher (INTC + CCOMPARE do clock, que pode
   finalmente virar o timer do sistema);
2. **vetores de window overflow/underflow** (4/8/12) — ver §8.5: o blob é
   windowed e passa de 8 chamadas aninhadas com facilidade;
3. `_xt_int_enter/_xt_int_exit` (salvar `SAR`, `LITBASE`, `WINDOWSTART`,
   `PS.CALLINC`) no caminho do ISR.

## 6. Dependências de inicialização

| dependência | o blob usa? | indispensável para scan? | para connect? | veredito |
|---|---|---|---|---|
| `wifi_osi_funcs_t` (vtable) | sim, 120 slots | **sim** | **sim** | obrigatório |
| NVS | `wifi_nvs_init` → `_nvs_open` (1 sítio) | não (dá para `nvs_enable=0` + `misc_nvs` stub) | não para rede aberta | **dispensável** no 1º bring-up; necessário para persistir config/calibração |
| dados de calibração da PHY | `register_chipv7_phy_init_param` | **sim** | **sim** | tabela está em **fonte** (`components/esp_phy/esp32s3/phy_init_data.c`, 2.463 B) |
| `esp_timer` | `_esp_timer_get_time` (31 sítios), `_timer_*` | **sim** | **sim** | CCOMPARE de 1 MHz do port resolve o "get_time"; falta o timer wheel |
| event loop (`esp_event`) | `_event_post` (2 sítios: `wifi_event_post`) | não | não | **stub/queue** própria; vira evento 9P depois |
| lwIP / `esp_netif` | **0 imports** | **não** | **não** | o blob entrega/consome frames por `esp_wifi_internal_tx` + rxcb; a pilha IP é problema nosso |
| coexistência (BT) | `_coex_*` (29 slots) | com BT ligado, sim | idem | **stub** com WiFi sozinho |
| supplicant WPA | 0 símbolos no blob | não | **sim, para WPA2/WPA3** | portar `components/wpa_supplicant` (3,1 MB de fonte) **ou** usar só rede aberta/WEP |
| crypto | `wpa_crypto_funcs_t` (11 callbacks, `esp_wifi_crypto_types.h:395`) | não | sim p/ WPA2 | implementável sobre a ROM (`ets_aes_*`, `ets_sha_*`) sem mbedtls |
| random | `_get_random`/`_random` (5 sítios) | sim | sim | registrador `WDEV_RND_REG` |

Resumo: **scan + connect em rede aberta** exige vtable (SO + timers + heap +
ISR) + PHY + `esp_timer`. NVS, event loop, lwIP e coex são dispensáveis.
**WPA2-PSK** acrescenta o supplicant e a camada de crypto.

## 7. Estimativa do shim

### 7.1 Tabela por categoria

Esforço em "dias de uma pessoa focada", incluindo teste em QEMU/silício.

| bloco | slots | linhas (est.) | dias | essencial p/ scan+connect |
|---|---:|---:|---:|---|
| núcleo RTOS: semáforo, mutex, recursivo, fila, event group, task, delay, tick | 35 | 900–1.400 | 5–8 | **sim** (28 dos 35 usados) |
| ISR: dispatcher nível 1 + `_set_isr`/`_ints_*` + enter/exit + `_task_yield_from_isr` | 6 | 400–600 (asm+C) | 4–6 | **sim** |
| window overflow/underflow (3+3 vetores) | — | 200–350 (asm) | 2–4 | **sim** |
| timers (`_timer_*`) | 5 | 250–350 | 2–3 | **sim** |
| heap (`_malloc`/`_wifi_*alloc`) sobre pool do kernel | 10 | 150–250 | 1–2 | **sim** |
| PHY/clock/reset/mac (`_phy_*`, `_wifi_clock_*`, `_reset_mac`, `_read_mac`, `_apb80m_*`) | 13 | 300–500 | 2–4 | **sim** |
| NVS (ou `nvs_enable=0` + stub) | 12 | 0–500 | 0–3 | não |
| coexistência (stubs no-op) | 23 | ~100 | 1 | sim (stub) |
| log (`_log_write*`, `printf` do blob, `hexstr2bin`) | 3+5 | 150 | 1 | sim |
| trampolins windowed↔call0 + tabela | 120 | ~120 + 8 B/slot | 1–2 | **sim** |
| crypto (`wpa_crypto_funcs_t`, 11 callbacks) | — | 300–500 | 2–3 | só WPA2 |
| supplicant WPA2/WPA3 | — | (porte grande) | 10–20 | só WPA2 |
| **total (rede aberta)** | **120** | **≈ 2.700–4.300** | **≈ 20–30** | |

O caminho "scan + connect em rede aberta" é o produto mínimo: ~20–25 dias.
WPA2-PSK: +12–23 dias (supplicant + crypto).

### 7.2 Veredito

**Viável com ressalvas.** A favor:

- **0 símbolos de FreeRTOS** nos blobs: o contrato é uma vtable de 480 B,
  pública, versionada (v8) e com implementação de referência **completa** em
  `esp-idf/components/esp_wifi/esp32s3/esp_adapter.c` (755 linhas, 63
  wrappers + mapeamentos diretos para FreeRTOS/IDF; **119 dos 120 slots**
  preenchidos — só `_coex_condition_set` fica NULL, e ele é justamente um dos
  que o blob nunca chama) — é código que podemos ler e reimplementar linha a
  linha.
- **28 símbolos externos**, só 6 com código real; **92 já na ROM** (libc, soft-float,
  globais compartilhados).
- Modelo de execução modesto: **1 task, 1 fila, 1 semáforo binário, 2 ISRs**.
- ABI windowed já resolvida na prática pelo port (`psram_romcall`,
  `callx8` para a ROM).
- lwIP não é necessário; a rede pode ser exposta por 9P/`/net` sem trazer
  pilha IP nenhuma para dentro do blob.

Contra (as ressalvas, em ordem de risco):

1. **Falta infraestrutura de interrupção e de janela de registradores** no
   kernel (hoje: tudo → `halt`). É o item mais caro e o mais "invasivo" no
   kernel — mas é genérico e útil para o resto do port.
2. **O blob é uma caixa-preta sem MMU**: qualquer ponteiro ruim = exceção →
   `_vec` → halt. Não há sandbox, não há recuperação.
3. **Suposições de timing do FreeRTOS**: tick, watchdog, "block for N ticks"
   (§8).
4. **WPA2** é um segundo projeto (supplicant), não um detalhe.

## 8. Riscos

### 8.1 Preempção

O blob **espera** um scheduler preemptivo, mas o que ele usa de fato é pouco:
1 task própria + bloqueio da task chamadora (§3.2). Um scheduler cooperativo
como o do Inferno serve, **desde que**:

- `_semphr_take` bloqueie de verdade e acorde a task chamadora quando
  `ppTask` der `_semphr_give`;
- `_task_yield_from_isr` (1 sítio, no caminho de RX) marque "yield pendente" e
  o epílogo do ISR chame `sched()`;
- `_wifi_thread_semphr_get` devolva o semáforo **da kproc atual** (mapa
  task→semáforo; no Inferno, um campo em `Proc` ou uma tabela hash por
  `up->p`).

Risco real: o blob assume que a task chamadora **não** é a mesma que executa o
`process`. Se chamarmos `esp_wifi_start` da própria `ppTask` (ou de um
contexto que não pode bloquear, como um ISR), ele detecta
(`current_task_is_wifi_task`) e cai em caminho alternativo — que não foi
testado por nós. Chamar sempre de uma kproc dedicada.

### 8.2 Prioridades

`ppTask` roda em `max_priority − 2` (no IDF, ~22 de 24). No Inferno isso
significa: **nenhuma outra kproc pode ficar "na frente" quando há tráfego**.
Com scheduler cooperativo, prioridade só importa na hora de escolher quem
roda ao desbloquear; ainda assim, a política tem que dar prioridade à
`ppTask`, senão o MAC perde *deadlines* (beacon, ACK, SIFS).

### 8.3 Pilhas

- `wifi_task_stack_size` é **campo do config** (escolhemos; sugiro 6 KB —
  o default do IDF fica na casa de 2,5–3,5 KB e é apertado para o nosso shim
  com `printf`).
- `_exc_stack` do kernel tem **4 KB** (`trap.S:51-55`). O handler do MAC
  (`wDev_ProcessFiq`) não é pequeno; provavelmente precisa de 8 KB.
- A pilha da kproc chamadora precisa acomodar `esp_wifi_scan_start` (210
  instruções + buffers de scan no *nosso* lado).

### 8.4 Watchdog

Não temos task WDT — o risco se inverte: **um blob travado trava o kernel em
silêncio**. Mitigação: contador de progresso no shim (`_semphr_take` com
timeout máximo), e um "heartbeat" da `ppTask` que, se parar, derruba o WiFi
(desabilitar ISR, marcar `wifi=down`) em vez de travar o sistema.

### 8.5 ABI: windowed (blob) × call0 (kernel)

- **Blob → nós**: cada slot chamado é um `callx8` do blob. O nosso lado tem que
  estar em **ABI windowed** na entrada: trampolim `entry a1,32` → salva `a0`
  → `call0 impl` → restaura `a0` → `retw.n`. Custo: ~6 instruções por slot;
  dá para fazer um stub de 8 B por slot (`movi a9, idx` + `j comum`) e um
  despachante comum.
- **Nós → blob**: `callx8` com os args 1–6 em `a10..a15` e 7+ na pilha, como
  `psram_romcall` já faz (`l.s:388-449`). Reutilizável.
- **Obrigatório**: handlers de **WindowOverflow4/8/12** e
  **WindowUnderflow4/8/12**. O arquivo de janelas é de 64 registradores → 8
  `call8` aninhados. O caminho `scan_parse_beacon → ... → crypto` passa disso
  com folga; sem handler, o primeiro overflow vira `halt`.
- `a12..a15` são *callee-saved* no call0 e caem na janela do chamado — o
  trampolim tem que salvar/restaurar (o `psram_romcall` já documenta isso).
- `PS.CALLINC` e `WINDOWBASE` **não** podem ser tocados por código call0
  chamado de dentro do trampolim (o `call0` sobrescreve `a0`).

### 8.6 Se o blob travar

Não há MMU, não há *fault isolation*. Um `LoadStoreError` dentro do blob cai
em `exchandler` → imprime e para o sistema inteiro. Alternativas: (a) aceitar
(novo boot), (b) rodar o blob em uma "kproc supervisionada" com
`setlabel/gotolabel` (o port tem!) para tentar voltar ao ponto de entrada e
marcar o WiFi como morto — funciona para falhas recuperáveis, não para
corrupção de estado.

### 8.7 Coexistência BT/WiFi

Somar BLE significa: `libbtdm_app.a` (1,5 MB), `libbtbb.a`, `libcoexist.a`,
uma segunda vtable (`struct osi_funcs_t` com **62 slots** em
`bt/controller/esp32c3/bt.c:182`, registrada por `btdm_osi_funcs_register`),
mais task/ISRs próprios (`RWBT`/`RWBLE`) e o árbitro de coexistência. O lado
bom: a superfície externa do BT é ainda menor — **184 externos, 179 na ROM, 5
no shim** (`bt_track_pll_cap`, `g_phyFuns`, `phy_param`, `phy_printf`,
`set_chan_freq_sw_start`). O lado ruim: dobra o número de ISRs e de estados
compartilhados, e a PHY passa a ser compartilhada com *timing* de rádio.
**Recomendação: WiFi primeiro, BT depois, coex por último.**

### 8.8 Cache/IROM

O código do blob vai para o IROM e roda com o cache ligado. Se o Inferno
desligar o cache (gravação de flash), qualquer ISR do WiFi que dispare nesse
intervalo dá `instruction fetch error`. Mitigação: manter o caminho de ISR em
IRAM (`ESP_WIFI_IRAM_OPT` = 11,8 KB + `RX_IRAM_OPT` = 5,5 KB) ou mascarar as
interrupções do WiFi durante operações de flash.

### 8.9 Região de dados da ROM

O blob usa ~50 globais em `0x3FCEF800..0x3FCEFA00` (ex.: `g_osi_funcs_p` em
`0x3fcef940`). O linker do Inferno termina a `dram` em `0x3FCEF000`, então hoje
não há colisão — mas **essa faixa não pode ser usada** por nada nosso
(pool, pilha, framebuffer). Vale adicionar um `ASSERT` no linker.

## 9. Alternativas medidas

| opção | o que exige | custo | veredito |
|---|---|---|---|
| **(A) blob no kernel + shim** (esta análise) | vtable 120 slots; 28 símbolos; ISR nível 1 + window handlers; ~20–30 dias | 328 KB IROM + ~32–64 KB DRAM; 1 core; sem 2º SO | **viável com ressalvas** — é a única que atende "sem 2º SO e sem core dedicado" |
| **(B) AMP: 2º SO no core 1** (Linux + esp-hosted) | portar Linux NOMMU p/ S3 (já existe: `paulneja/Linux-on-esp32-S3`, sobre o port do `jcmvbkbc`), firmware esp-hosted no core 0, IPC em memória compartilhada | kernel 2,42 MB; boot 15,2 s; 4.248 KB livres de 7.852; STA-only (sem AP); fork 5–10 ms | funciona e está medido — mas é **exatamente** o que o objetivo exclui (2º SO + core dedicado) |
| **(C) esp-hosted com chip companion** | 2º ESP32 (C3/S3) rodando firmware esp-hosted; no Inferno, escrever o lado host: transporte SPI/SDIO/UART + protocolo de controle | usaríamos o flavour **FG** (802.3 + controle proprietário + HCI, aceita host MCU); o NG exige Linux/cfg80211; driver host: ~1.500–2.500 linhas (transporte + filas + controle) | **melhor custo/benefício** se aceitarmos o chip extra: WiFi b/g/n + BLE 4.2/5.0/5.3, zero blob no kernel, um core, sem ABI windowed |
| **(D) esp32-open-mac** | MAC aberto em Rust sobre o hardware do ESP32; ainda usa os blobs para init do hardware | roda **só no ESP32 (LX6)**; S3 não suportado; sem WPA2 (só rede aberta); AP + dual AP/client ok | **inviável hoje para S3**; referência para um driver nativo futuro |
| **(E) 9P sobre UART/USB** (roadmap 3.1) | nada de rádio; exportar `/net` de outra máquina | dias | não é WiFi no Sticky, mas é a rede mais barata e não conflita com (A)/(C) |

Notas das fontes:

- **Linux-on-esp32-S3** (`github.com/paulneja/Linux-on-esp32-S3`): Linux 7.2.4
  NOMMU nativo no core 1, core 0 com ESP-IDF (WiFi/BLE/flash), IPC por memória
  compartilhada; "builds on ... Max Filippov's port of Linux and esp-hosted to
  the ESP32-S3"; WiFi STA-only, WPA2; RAM livre 4.248 kB de 7.852; kernel
  2,42 MB; boot ~15,2 s. É a prova de que (B) funciona — e a medida do seu
  preço.
- **esp-hosted** (`github.com/jcmvbkbc/esp-hosted`): duas gerações; **FG**
  expõe 802.3 (Ethernet) + controle proprietário e aceita **host MCU**; **NG**
  expõe 802.11 + nl80211/cfg80211, só host Linux; transportes SPI/SDIO/UART;
  WiFi b/g/n; BLE 4.2/5.0/5.3; suporta ESP32/S2/S3/C2/C3/C6. Para o Inferno, FG
  é o alvo (não precisamos de cfg80211).
- **esp32-open-mac** (`esp32-open-mac.be`): MAC aberto (C + Rust) para o ESP32
  original; "at the moment, this only runs on the plain ESP32 (so not the
  ESP32-S2, ESP32-S3 or other variants)"; ainda depende dos blobs para
  inicializar o hardware; sem WPA2; sem FreeRTOS desde jan/2025.

## 10. Se fôssemos implementar — ordem sugerida (walking skeleton)

1. **Window overflow/underflow** + teste sintético: uma cadeia de 20 chamadas
   windowed a partir de `call0` (sem blob). Se isso não funcionar, nada
   funciona.
2. **Vetor nível 1** + dispatcher + `_xt_int_enter/exit`, validado com o
   CCOMPARE do clock (que ganha `tsleep` de brinde).
3. **Vtable mínima** (14 slots de SO) com `panic` nos outros; `esp_wifi_init`
   deve chegar até o fim.
4. **`ic_set_interrupt_handler`** + `_set_isr/_ints_on` reais; medir se o
   `wDev_ProcessFiq` dispara e é drenado.
5. **`esp_wifi_start`** → `wifi_hw_start` → PHY calibrada
   (`register_chipv7_phy_init_param` + `phy_init_data.c`).
6. **`esp_wifi_scan_start`** → primeiros `beacon`s.
7. **`esp_wifi_connect`** em rede aberta → frames em `esp_wifi_internal_tx`.
8. Só então: 9P/`/net`, WPA2, BT.

Cada passo é verificável isoladamente e não exige o seguinte — é o que torna
essa opção atrativa apesar dos 20–30 dias.

## Apêndice A — como reproduzir

```sh
cd /Users/anderson/repos/esp32
export OUT=/tmp/wifi-recon
scripts/recon/01-inventory.sh       # tamanhos, ABI, membros, versões
scripts/recon/02-imports.sh         # nm -u, funil, categorias, listas
scripts/recon/03-entrypoints.sh     # desassembly dos pontos de entrada + vtable
scripts/recon/04-memory.sh          # seções puxadas, IRAM, buffers, DRAM livre
```

Peças: `lib.sh` (variáveis/comuns), `linkgraph.py` (simula o pull do linker),
`vtable.py` (sítios de chamada por slot), `entry.py` (uma função por vez),
`slots.py` (ordem exata dos 120 slots do S3, conferida contra o binário).

## Apêndice B — os 96 slots usados (sítios de chamada estáticos)

Contagem de `callx` que chegam em cada slot, somando os objetos de
`libnet80211.a`, `libpp.a` e `libphy.a` (34 objetos usam a vtable; **1.032
sítios**). É contagem estática de código, não de execução.

```
    _wifi_zalloc 148  _timer_disarm 125  _free 119  _timer_done 95
    _mutex_unlock 69  _mutex_lock 56  _timer_setfn 52  _coex_status_get 50
    _timer_arm 37  _esp_timer_get_time 31  _wifi_malloc 26  _timer_arm_us 22
    _coex_wifi_release 14  _coex_wifi_request 13  _wifi_int_restore 8  _env_is_chip 7
    _coex_pti_get 7  _coex_schm_interval_get 6  _get_time 5  _slowclk_cal_get 5
    _coex_event_duration_get 5  _wifi_int_disable 5  _get_random 4  _wifi_clock_enable 4
    _coex_schm_curr_period_get 4  _coex_schm_interval_set 4  _calloc_internal 3  _semphr_give 3
    _wifi_apb80m_request 3  _phy_enable 3  _phy_disable 3  _wifi_clock_disable 3
    _semphr_take 3  _malloc_internal 3  _set_isr 3  _task_delete 3
    _wifi_delete_queue 3  _task_ms_to_tick 2  _event_post 2  _event_group_set_bits 2
    _wifi_apb80m_release 2  _wifi_rtc_disable_iso 2  _wifi_rtc_enable_iso 2  _read_mac 2
    _nvs_set_u16 2  _nvs_get_i8 2  _nvs_get_u16 2  _nvs_get_blob 2
    _ints_on 2  _set_intr 2  _clear_intr 2  _task_get_max_priority 2
    _semphr_create 2  _task_delay 2  _semphr_delete 2  _queue_msg_waiting 2
    _spin_lock_delete 1  _mutex_delete 1  _spin_lock_create 1  _recursive_mutex_create 1
    _mutex_create 1  _is_from_isr 1  _log_writev 1  _log_write 1
    _coex_wifi_channel_set 1  _task_get_current_task 1  _wifi_reset_mac 1  _coex_enable 1
    _coex_disable 1  _wifi_thread_semphr_get 1  _nvs_commit 1  _nvs_set_blob 1
    _nvs_get_u8 1  _nvs_set_u8 1  _nvs_close 1  _nvs_open 1
    _phy_update_country_info 1  _random 1  _coex_register_start_cb 1  _coex_schm_register_cb 1
    _ints_off 1  _coex_schm_curr_phase_get 1  _coex_schm_process_restart 1  _coex_schm_status_bit_clear 1
    _coex_schm_status_bit_set 1  _malloc 1  _coex_schm_flexible_period_get 1  _coex_schm_flexible_period_set 1
    _coex_schm_get_phase_by_idx 1  _wifi_create_queue 1  _task_create_pinned_to_core 1  _queue_send_from_isr 1
    _task_yield_from_isr 1  _queue_send 1  _queue_recv 1  _zalloc_internal 1
```

Os **24 slots nunca chamados** no caminho puxado (candidatos a stub):
`_version`, `_queue_create`, `_queue_delete`, `_queue_send_to_back`, `_queue_send_to_front`, `_event_group_create`, `_event_group_delete`, `_event_group_clear_bits`, `_event_group_wait_bits`, `_task_create`, `_get_free_heap_size`, `_rand`, `_dport_access_stall_other_cpu_start_wrap`, `_dport_access_stall_other_cpu_end_wrap`, `_nvs_set_i8`, `_nvs_erase_key`, `_log_timestamp`, `_realloc_internal`, `_wifi_realloc`, `_wifi_calloc`, `_coex_init`, `_coex_deinit`, `_coex_condition_set`, `_magic`.

Note que `_task_create` (não-pinned), `_event_group_create/wait`,
`_queue_send_to_back/front` e `_get_free_heap_size` **nunca** aparecem — só a
variante usada. E `_coex_condition_set` é o único slot que o próprio IDF deixa
NULL no S3.

## Apêndice C — números para a memória do projeto

```
blobs (S3, IDF v5.5.6):
  net80211  1.427.796 B  50 obj   762 indef
  pp          707.008 B  30 obj   510 indef
  core          4.848 B   1 obj     4 indef
  wapi         52.394 B   3 obj    26 indef
  phy         257.184 B  22 obj   137 indef
  coexist     110.772 B  11 obj    47 indef
  btdm_app  1.543.778 B 102 obj  1368 indef

link mínimo (init+start+scan+connect):
  71 de 103 membros
  .text 287.685  .rodata 47.938  .data 3.957  .bss 9.695
  externos: 120  ->  ROM 92  ->  shim 28

vtable: 120 slots (480 B), versão 8, magic 0xDEADBEAF em [0x1dc]
  1.032 sítios de chamada, 96 slots usados

execução: 1 task "ppTask" (prio max-2, stack do config, core 0)
          1 fila 200x8 B, 1 semáforo binário
          ISR: CPU int 0 = wDev_ProcessFiq (MAC, prio 1)
               CPU int 9 = bb_intr_handl   (BB)

Inferno: DRAM livre 247.220 B (~241 KB), PSRAM 8 MB
         ROM data 0x3FCEF800..0x3FCEFA00 (g_osi_funcs_p=0x3fcef940)
```
