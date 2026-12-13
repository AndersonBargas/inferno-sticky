#!/usr/bin/env bash
# 02-imports.sh -- mapa de importacoes dos blobs (nm -u) por origem.
#
# Resolve, para cada conjunto de link, o que e' interno (definido em outro
# objeto do mesmo conjunto), o que a mascara ROM do S3 ja' fornece
# (esp32s3.rom.ld + symtab do ROM ELF) e o que sobra para o shim.
#
# Conjuntos:
#   wifi-min   net80211 pp core wapi phy        (scan/connect minimo)
#   wifi-full  + espnow smartconfig mesh coex   (tudo que a lib oferece)
#   bt         btdm_app btbb                    (controlador BLE)
#
# Saida: stdout + $OUT/02-imports.txt; listas em $OUT/class/.

. "$(cd "$(dirname "$0")" && pwd)/lib.sh"
check_tools

OUTFILE=$OUT/02-imports.txt
exec > >(tee "$OUTFILE") 2>&1

rom_syms >"$OUT/rom-syms.txt"
echo "ROM do S3: $(wc -l <"$OUT/rom-syms.txt" | tr -d ' ') simbolos definidos no ROM ELF"

hdr "1. indefinidos unicos por blob"
printf '%-18s %8s\n' blob indef
for f in $WIFI_LIBS $WIFI_EXTRA_LIBS $PHY_LIBS $COEX_LIBS $BT_LIBS; do
	[ -f "$f" ] || continue
	b=$(basename "$f" .a); b=${b#lib}
	undef_of "$f" >"$OUT/u.$b.txt"
	printf '%-18s %8s\n' "$b" "$(wc -l <"$OUT/u.$b.txt" | tr -d ' ')"
done

# analyze_set <nome> <libs...>
analyze_set() {
	local name=$1; shift
	local libs="$*"
	local blobs="" f
	for f in $libs; do blobs="$blobs $(basename "$f" .a | sed 's/^lib//')"; done

	cat $(for b in $blobs; do echo "$OUT/u.$b.txt"; done) 2>/dev/null | sort -u >"$OUT/u.$name-union.txt"
	defined_set $libs >"$OUT/$name-defined.txt"

	hdr "conjunto $name:$blobs"
	echo "  indefinidos unicos (uniao)  : $(wc -l <"$OUT/u.$name-union.txt" | tr -d ' ')"
	echo "  definidos dentro do conjunto: $(wc -l <"$OUT/$name-defined.txt" | tr -d ' ')"

	comm -23 "$OUT/u.$name-union.txt" "$OUT/$name-defined.txt" >"$OUT/$name-ext.txt"
	comm -12 "$OUT/$name-ext.txt" "$OUT/rom-syms.txt" >"$OUT/$name-rom.txt"
	comm -23 "$OUT/$name-ext.txt" "$OUT/$name-rom.txt" >"$OUT/$name-shim.txt"
	echo "  externos de verdade         : $(wc -l <"$OUT/$name-ext.txt" | tr -d ' ')"
	echo "    ja' na ROM                : $(wc -l <"$OUT/$name-rom.txt" | tr -d ' ')"
	echo "    sobram para o shim        : $(wc -l <"$OUT/$name-shim.txt" | tr -d ' ')"

	classify "$OUT/$name-shim.txt" "$name"
	printf '  shim por categoria:'
	for c in freertos idf lwip libc globals unknown; do
		printf ' %s=%s' "$c" "$(wc -l <"$OUT/class/$name-$c.txt" | tr -d ' ')"
	done
	echo
}

analyze_set wifi-min $WIFI_LIBS $PHYDIR/libphy.a
analyze_set wifi-full $WIFI_LIBS $WIFI_EXTRA_LIBS $PHYDIR/libphy.a $PHYDIR/libbtbb.a $COEX_LIBS
analyze_set bt $BT_LIBS $PHYDIR/libbtbb.a

hdr "2. wifi-min: o que a ROM cobre (nao implementar)"
dump_list "$OUT/wifi-min-rom.txt"

hdr "3. wifi-min: superficie do shim"
for c in freertos idf lwip libc globals unknown; do
	hdr "3.$c ($(wc -l <"$OUT/class/wifi-min-$c.txt" | tr -d ' ') simbolos)"
	dump_list "$OUT/class/wifi-min-$c.txt"
done

hdr "4. conjunto completo: o que so' o wifi-full precisa"
comm -23 "$OUT/wifi-full-shim.txt" "$OUT/wifi-min-shim.txt" >"$OUT/extra-only.txt"
dump_list "$OUT/extra-only.txt"

hdr "5. BT: shim"
dump_list "$OUT/bt-shim.txt"
hdr "5.1 BT: ROM cobre ($(wc -l <"$OUT/bt-rom.txt" | tr -d ' ') simbolos) -- amostra"
head -80 "$OUT/bt-rom.txt" | tr '\n' ' ' | fold -s -w 110

echo
echo "listas: $OUT/{u.*-union.txt,*-ext.txt,*-rom.txt,*-shim.txt,class/}"
