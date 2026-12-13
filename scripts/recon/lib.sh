#!/usr/bin/env bash
# lib.sh -- variaveis e funcoes comuns dos scripts de reconhecimento de WiFi/BLE.
#
# Nao compila nada, nao grava no hardware: so' le os .a do IDF com o
# toolchain e produz tabelas em texto.
#
# Uso:  . "$(dirname "$0")/lib.sh"
#
# Saidas vao para $OUT (default: /tmp/wifi-recon).  Nada e' escrito na
# arvore do repositorio.

set -u
export LC_ALL=C

REPO=${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}
IDF=${IDF:-$REPO/esp-idf}
OUT=${OUT:-/tmp/wifi-recon}

# O toolchain multilib do IDF 5.5 instala um unico prefixo xtensa-esp-elf
# (sem sufixo de chip): o alvo vem do -march do build, nao do nome do binario.
TCDIR=${TCDIR:-$(echo "$REPO"/.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin)}
TC=$TCDIR/xtensa-esp-elf
AR=$TC-ar
NM=$TC-nm
OD=$TC-objdump
RE=$TC-readelf
SZ=$TC-size

# ROM do S3 (symbol table de verdade, 7k simbolos): e' a fonte autoritativa
# do que a mascara ROM exporta e que, portanto, nao precisamos implementar.
ROMELF=${ROMELF:-$REPO/.espressif/tools/esp-rom-elfs/20260528/esp32s3_rev0_rom.elf}

# Conjuntos de blobs.  "wifi" e' o que um scan/connect minimo precisa:
# net80211 (MAC/802.11/API), pp (packet processor / TX-RX), core (nvs misc),
# wapi (WPA supplicant).  mesh/espnow/smartconfig ficam de fora do minimo.
WIFIDIR=$IDF/components/esp_wifi/lib/esp32s3
PHYDIR=$IDF/components/esp_phy/lib/esp32s3
COEXDIR=$IDF/components/esp_coex/lib/esp32s3
BTDIR=$IDF/components/bt/controller/lib_esp32c3_family/esp32s3

WIFI_LIBS="$WIFIDIR/libnet80211.a $WIFIDIR/libpp.a $WIFIDIR/libcore.a $WIFIDIR/libwapi.a"
WIFI_EXTRA_LIBS="$WIFIDIR/libespnow.a $WIFIDIR/libsmartconfig.a $WIFIDIR/libmesh.a"
PHY_LIBS="$PHYDIR/libphy.a $PHYDIR/libbtbb.a"
COEX_LIBS="$COEXDIR/libcoexist.a"
BT_LIBS="$BTDIR/libbtdm_app.a"

mkdir -p "$OUT"

die() { echo "erro: $*" >&2; exit 1; }

check_tools() {
	local t
	for t in "$AR" "$NM" "$OD" "$RE"; do
		[ -x "$t" ] || die "toolchain nao encontrado: $t"
	done
	[ -f "$ROMELF" ] || die "ROM ELF nao encontrado: $ROMELF"
}

# nm -u canonico: so' os nomes, sem duplicatas, ordenados.
undef_of() { "$NM" -u "$1" 2>/dev/null | awk '$1=="U"{print $2}' | sort -u; }

# nm --defined-only canonico: "tipo nome" (tipo em T/W/D/B/R/V).
# weak (W/V) conta como definido: o linker resolve sem erro.
defined_of() { "$NM" --defined-only "$1" 2>/dev/null | awk 'NF>=3{print $2, $3}'; }

# Simbolos que a ROM exporta (authoritative).
rom_syms() { "$NM" --defined-only "$ROMELF" 2>/dev/null | awk 'NF>=3{print $3}' | sort -u; }

# Todos os simbolos definidos de um conjunto de .a (T/W/D/B/R).
defined_set() {
	local f
	for f in "$@"; do defined_of "$f"; done | awk '{print $2}' | sort -u
}

hdr() { printf '\n===== %s =====\n' "$*"; }

# Conta e imprime uma lista de simbolos em colunas compactas.
dump_list() {
	local file=$1
	if [ -s "$file" ]; then tr '\n' ' ' <"$file" | fold -s -w 110 | sed 's/^/    /'; echo;
	else echo "    (nenhum)"; fi
}

# Classifica um arquivo de nomes (um por linha) em $OUT/class/<cat>.txt.
# Regras em ordem de prioridade; o primeiro match vence.
classify() {
	local infile=$1 prefix=$2
	mkdir -p "$OUT/class"
	local rest=$infile
	local cat
	# freeRTOS: nomes e simbolos exportados pelo FreeRTOS e pelo port Xtensa
	awk '
	/^x(Queue|Semaphore|EventGroup|Timer|Task|StreamBuffer|MessageBuffer|RecursiveMutex)[A-Za-z]*$/ ||
	/^v(Queue|Semaphore|Task|EventGroup|Timer|Port)[A-Za-z]*$/     ||
	/^ux[A-Za-z]*$/ || /^pc[A-Za-z]*$/ || /^prv[A-Za-z]*$/         ||
	/^port[A-Za-z_]*$/ || /^esp_vApplication[A-Za-z]*$/           ||
	/^esp_task_wdt_[A-Za-z]*$/ || /^esp_ipc_[A-Za-z]*$/           ||
	/^xPort[A-Za-z]*$/ || /^vPort[A-Za-z]*$/ || /^pxPort[A-Za-z]*$/ ||
	/^xActiveScheduler/ || /^pxCurrentTCB/ || /^xTickCount/       ||
	/^xSchedulerRunning/ || /^uxTopReadyPriority/                 ||
	/^esp_crosscore_[A-Za-z]*$/ || /^esp_intr_[A-Za-z]*$/         ||
	/^esp_cpu_[A-Za-z]*$/
	' "$rest" >"$OUT/class/$prefix-freertos.txt"
	comm -23 "$rest" "$OUT/class/$prefix-freertos.txt" >"$OUT/.r1"

	# IDF: glue do esp_system/esp_timer/event/nvs/phy/coex/pm/sleep/netif
	grep -E '^(esp_|nvs_|esp_timer|esp_event|esp_netif|esp_phy|esp_coex|esp_log|esp_pm|esp_sleep|esp_wifi|esp_hw|esp_clk|esp_mac|esp_chip|esp_system|esp_int_wdt|esp_private|esp_modem|esp_efuse|esp_rtc|esp_tsens|esp_adc|esp_dbg|esp_gdb)' \
		"$OUT/.r1" >"$OUT/class/$prefix-idf.txt"
	comm -23 "$OUT/.r1" "$OUT/class/$prefix-idf.txt" >"$OUT/.r2"

	# lwIP / netif
	grep -E '^(netif|tcp|udp|ip|icmp|igmp|etharp|pbuf|dhcp|dns|nd6|mld6|sys_|lwip|raw|altcp|tcpip_|netconn|sntp|sockets|inet_|gethostbyname)' \
		"$OUT/.r2" >"$OUT/class/$prefix-lwip.txt"
	comm -23 "$OUT/.r2" "$OUT/class/$prefix-lwip.txt" >"$OUT/.r3"

	# libc/newlib (so' chegam aqui os que a ROM NAO exporta)
	grep -E '^(mem|str|bzero|bcopy|printf|puts|putchar|sprintf|snprintf|vsnprintf|vprintf|malloc|free|calloc|realloc|abort|assert|qsort|atoi|strtol|strtoul|rand|srand|abs|labs|div|__aeabi|__divdi|__udivdi|__moddi|__umoddi|__muldi|__ashldi|__lshrdi|__ashrdi|__float|__fix|__extendsf|__truncdf|__addsf|__mulsf|__subsf|__divsf|fabs|sqrt|sin|cos|tan|log|exp|pow|floor|ceil|isnan|isinf)' \
		"$OUT/.r3" >"$OUT/class/$prefix-libc.txt"
	comm -23 "$OUT/.r3" "$OUT/class/$prefix-libc.txt" >"$OUT/.r4"

	# simbolos de dados/globais (g_*, s_*, _*, .bss/.data) vindos do IDF
	grep -E '^(g_|s_|_|\.|__)' "$OUT/.r4" >"$OUT/class/$prefix-globals.txt"
	comm -23 "$OUT/.r4" "$OUT/class/$prefix-globals.txt" >"$OUT/class/$prefix-unknown.txt"
}
