#!/usr/bin/env bash
# 03-entrypoints.sh -- o que os pontos de entrada do blob tocam.
#
# Desassembla as funcoes de API (esp_wifi_*) e as funcoes de init/hw do
# blob, e resume: instrucoes, chamadas diretas e slots da vtable usados.
# Tambem mostra os registros de ISR (ic_set_interrupt_handler e
# ic_bb_check_noise_init) e a criacao da task (pp_create_task).
#
# Saida: stdout + $OUT/03-entrypoints.txt

. "$(cd "$(dirname "$0")" && pwd)/lib.sh"
check_tools
OUTFILE=$OUT/03-entrypoints.txt
exec > >(tee "$OUTFILE") 2>&1

W=$IDF/components
NET=$W/esp_wifi/lib/esp32s3/libnet80211.a
PP=$W/esp_wifi/lib/esp32s3/libpp.a
PHY=$W/esp_phy/lib/esp32s3/libphy.a

hdr "slots de wifi_osi_funcs_t (S3)"
python3 "$(dirname "$0")/slots.py" --header "$W/esp_wifi/include/esp_private/wifi_os_adapter.h" | head -3
echo "  (120 slots = 480 B; conferido no blob: wifi_osi_funcs_register le"
echo "   versao em [0] e magic em [0x1dc] = slot 119)"

hdr "API publica (libnet80211.a:ieee80211_api.o)"
python3 "$(dirname "$0")/entry.py" --toolchain "$TC" --archive "$NET" \
	--header "$W/esp_wifi/include/esp_private/wifi_os_adapter.h" \
	--funcs esp_wifi_init_internal,esp_wifi_start,esp_wifi_scan_start,esp_wifi_connect_internal,esp_wifi_stop,esp_wifi_set_config

hdr "init/hw (net80211)"
python3 "$(dirname "$0")/entry.py" --toolchain "$TC" --archive "$NET" \
	--header "$W/esp_wifi/include/esp_private/wifi_os_adapter.h" \
	--funcs wifi_init_process,net80211_funcs_init,ieee80211_ioctl,wifi_hw_start

hdr "task, fila, ISR (libpp.a)"
python3 "$(dirname "$0")/entry.py" --toolchain "$TC" --archive "$PP" \
	--header "$W/esp_wifi/include/esp_private/wifi_os_adapter.h" \
	--funcs pp_create_task,pp_post,ppTask,ic_set_interrupt_handler,ic_bb_check_noise_init,ic_clear_interrupt_handler

hdr "detalhe: ic_set_interrupt_handler (roteamento de ISR)"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
(cd "$TMP" && "$AR" x "$PP" if_hwctrl.o pp.o)
"$OD" -dr -j .text.ic_set_interrupt_handler "$TMP/if_hwctrl.o" | sed -n '5,40p'

hdr "detalhe: pp_create_task (task, fila, semaforo)"
"$OD" -dr -j .text.pp_create_task "$TMP/pp.o" | sed -n '5,130p'

# o vtable.py precisa dos objetos extraidos: roda o linkgraph minimo antes
WIFI_LIBS_MIN="$W/esp_wifi/lib/esp32s3/libnet80211.a,$W/esp_wifi/lib/esp32s3/libpp.a,$W/esp_wifi/lib/esp32s3/libcore.a,$W/esp_phy/lib/esp32s3/libphy.a"
hdr "pull do linker para init+start (base do vtable.py)"
python3 "$(dirname "$0")/linkgraph.py" --toolchain "$TC" --rom-syms "$OUT/rom-syms.txt" \
	--out "$OUT/lg" --work "$OUT/objs" --libs "$WIFI_LIBS_MIN" \
	--roots esp_wifi_init_internal,esp_wifi_start 2>/dev/null | sed -n '3,12p'

hdr "quem usa cada slot (objetos com vtable)"
python3 "$(dirname "$0")/vtable.py" --toolchain "$TC" \
	--header "$W/esp_wifi/include/esp_private/wifi_os_adapter.h" \
	--objs "$OUT"/objs/libnet80211.a.d/*.o "$OUT"/objs/libpp.a.d/*.o "$OUT"/objs/libphy.a.d/*.o \
	--who _set_intr,_set_isr,_ints_on,_task_create_pinned_to_core,_wifi_create_queue,_semphr_create,_event_post,_read_mac,_nvs_open \
	| sed -n '/slots distintos/,$p'
