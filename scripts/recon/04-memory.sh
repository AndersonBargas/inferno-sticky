#!/usr/bin/env bash
# 04-memory.sh -- requisitos de memoria do WiFi/BLE x o que sobra no Inferno.
#
# 1. quanto o link minimo puxa dos blobs (texto/rodata/data/bss), por secao
# 2. quanto o IDF reserva por configuracao (buffers RX/TX, fila, pilha)
# 3. quanto o kernel do Inferno tem livre (DRAM/PSRAM) lido do kernel.map
#
# Saida: stdout + $OUT/04-memory.txt

. "$(cd "$(dirname "$0")" && pwd)/lib.sh"
check_tools
OUTFILE=$OUT/04-memory.txt
exec > >(tee "$OUTFILE") 2>&1

W=$IDF/components
LIBS_MIN="$W/esp_wifi/lib/esp32s3/libnet80211.a,$W/esp_wifi/lib/esp32s3/libpp.a,$W/esp_wifi/lib/esp32s3/libcore.a,$W/esp_phy/lib/esp32s3/libphy.a"

hdr "1. secoes puxadas pelo link minimo (init+start+scan+connect)"
python3 "$(dirname "$0")/linkgraph.py" --toolchain "$TC" --rom-syms "$OUT/rom-syms.txt" \
	--out "$OUT/lg" --work "$OUT/objs" --libs "$LIBS_MIN" \
	--roots esp_wifi_init_internal,esp_wifi_start,esp_wifi_scan_start,esp_wifi_connect_internal,esp_wifi_set_config \
	| sed -n '/membros puxados/,/^$/p'

hdr "1.1 IRAM: secoes *iram* dos objetos extraidos (arquivos inteiros)"
python3 - "$OUT/objs" "$TC" <<'PY'
import glob, subprocess, sys, re
from collections import defaultdict
objs, tc = sys.argv[1], sys.argv[2]
tot = defaultdict(int)
for o in glob.glob(objs + "/*.d/*.o"):
    out = subprocess.run([tc + "-size", "-A", o], capture_output=True, text=True).stdout
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 2 and p[0].startswith(".") and "iram" in p[0].lower():
            try: tot[p[0]] += int(p[1])
            except ValueError: pass
for k in sorted(tot): print("   %-28s %6d B" % (k, tot[k]))
print("   TOTAL iram nos blobs: %d B (%.1f KB)" % (sum(tot.values()), sum(tot.values())/1024))
PY

hdr "2. orcamento por configuracao (IDF, valores default do Kconfig)"
cat <<'EOF'
  ESP_WIFI_STATIC_RX_BUFFER_NUM   default 10   x ~1.6 KB  = 16.0 KB (no init)
  ESP_WIFI_STATIC_TX_BUFFER_NUM   default 16   x ~1.6 KB  = 25.6 KB (no init)
  ESP_WIFI_DYNAMIC_RX_BUFFER_NUM  default 32   (sob demanda, ~1.6 KB cada)
  ESP_WIFI_DYNAMIC_TX_BUFFER_NUM  default 32   (sob demanda, tamanho do frame)
  fila do ppTask (s_wifi_queue)   200 x 8 B                 =  1.6 KB (estatica)
  pilha da wifi task              wifi_task_stack_size      (campo do config)
  ESP_WIFI_IRAM_OPT=y             "more than 10 KB" de IRAM (desligavel)
  ESP_WIFI_RX_IRAM_OPT=y          "more than 17 KB" de IRAM (desligavel)
  ESP_WIFI_EXTRA_IRAM_OPT=n       5 KB de IRAM (desligavel)
EOF

hdr "3. o que o kernel do Inferno tem livre (kernel.map)"
KM=$REPO/inferno-os/os/${BOARD:-reterminal-sticky}/kernel.map
if [ -f "$KM" ]; then
	bss=$(awk '/_bss_end = /{print $1}' "$KM" | head -1)
	top=0x3FCEF000
	stk=$(awk '/_stack_top = /{print $1}' "$KM" | head -1)
	echo "  _bss_end        = $bss"
	echo "  _stack_top      = $stk (pilha de 16 KB logo abaixo)"
	echo "  fim da DRAM     = 0x3FCEF000  (0x3FCEF000-0x3FCF0000 = dados da ROM)"
	python3 - "$bss" <<'PY'
import sys
b = int(sys.argv[1], 16)
stackbot = 0x3FCEB000
print("  DRAM livre entre .bss e a pilha: %d B (%.1f KB)" % (stackbot - b, (stackbot - b)/1024))
PY
	echo "  PSRAM: 8 MB mapeados; pool do Dis = 8064 KB (framebuffer 128 KB no inicio)"
else
	echo "  kernel.map nao encontrado"
fi

hdr "4. resumo"
cat <<'EOF'
  O WiFi nao cabe "de graca": o link minimo custa ~281 KB de .text (flash/IROM)
  + ~47 KB de .rodata + ~4 KB de .data + ~10 KB de .bss, mais os buffers de
  RX/TX que o chamador escolhe em wifi_init_config_t.
  Na DRAM do Inferno sobram ~241 KB livres: cabe o .data/.bss + buffers com
  configuracao enxuta; com os defaults do IDF (42 KB de buffers) ainda cabe,
  mas sem folga para o resto do sistema crescer.
  A IRAM necessaria e' ZERO se ESP_WIFI_IRAM_OPT/RX_IRAM_OPT ficarem em n
  (o codigo roda do IROM); ligadas, custam ~32 KB de IRAM.
EOF
