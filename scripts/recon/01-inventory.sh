#!/usr/bin/env bash
# 01-inventory.sh -- inventario dos blobs WiFi/BLE do ESP32-S3.
#
# Para cada .a imprime: tamanho, numero de objetos, arquitetura/ABI (pelo
# conjunto de instrucoes entry/retw vs ret), e o total de simbolos
# definidos/indefinidos.  Tambem lista os membros de cada arquivo (ar t).
#
# Saida: stdout + $OUT/01-inventory.txt

. "$(cd "$(dirname "$0")" && pwd)/lib.sh"
check_tools

OUTFILE=$OUT/01-inventory.txt
exec > >(tee "$OUTFILE") 2>&1

hdr "toolchain"
"$TC-gcc" --version | head -1
echo "  prefixo : $TC"
echo "  IDF     : $(cat "$IDF/version.txt" 2>/dev/null) ($(cd "$IDF" && git describe --tags 2>/dev/null || echo sem-git))"
echo "  ROM ELF : $ROMELF"

hdr "tamanho dos blobs (bytes)"
printf '%-58s %10s %8s %6s\n' arquivo bytes KB objs
for f in $WIFI_LIBS $WIFI_EXTRA_LIBS $PHY_LIBS $COEX_LIBS $BT_LIBS; do
	[ -f "$f" ] || continue
	n=$("$AR" t "$f" | wc -l | tr -d ' ')
	printf '%-58s %10s %8s %6s\n' "${f#$IDF/}" "$(stat -f%z "$f" 2>/dev/null || stat -c%s "$f")" \
		"$(( $(stat -f%z "$f" 2>/dev/null || stat -c%s "$f") / 1024 ))" "$n"
done

hdr "arquitetura / ABI (amostra de um objeto por blob)"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
for f in $WIFI_LIBS $PHY_LIBS $COEX_LIBS $BT_LIBS; do
	[ -f "$f" ] || continue
	obj=$("$AR" t "$f" | grep -v '^/' | head -1)
	(cd "$TMP" && "$AR" x "$OLDPWD/$f" "$obj" 2>/dev/null || "$AR" x "$f" "$obj" 2>/dev/null)
	[ -f "$TMP/$obj" ] || { echo "  $f: nao consegui extrair $obj"; continue; }
	machine=$("$RE" -h "$TMP/$obj" | awk -F: '/Machine/{print $2}' | sed 's/^ *//')
	flags=$("$RE" -h "$TMP/$obj" | awk -F: '/Flags/{print $2}' | sed 's/^ *//')
	dis=$("$OD" -d "$TMP/$obj" 2>/dev/null)
	wincall=$(printf '%s\n' "$dis" | grep -cE '\b(entry|retw|retw\.n|call8|call12|callx8|callx12)\b')
	call0=$(printf '%s\n' "$dis" | grep -cE '\b(ret|ret\.n|call0|callx0)\b')
	printf '  %-22s obj=%-14s machine=%s e_flags=%s windowed=%s call0=%s\n' \
		"$(basename "$f")" "$obj" "$machine" "$flags" "$wincall" "$call0"
	rm -f "$TMP/$obj"
done
echo
echo "  e_flags=0x300 + entry/retw/callx8 => ABI windowed (o kernel Inferno e' call0)."

hdr "simbolos por blob (definidos / indefinidos unicos)"
printf '%-24s %10s %12s\n' blob definidos indefinidos
for f in $WIFI_LIBS $WIFI_EXTRA_LIBS $PHY_LIBS $COEX_LIBS $BT_LIBS; do
	[ -f "$f" ] || continue
	d=$("$NM" --defined-only "$f" 2>/dev/null | awk 'NF>=3' | wc -l | tr -d ' ')
	u=$(undef_of "$f" | wc -l | tr -d ' ')
	printf '%-24s %10s %12s\n' "$(basename "$f" .a)" "$d" "$u"
done

hdr "membros (ar t)"
for f in $WIFI_LIBS $PHY_LIBS $COEX_LIBS; do
	[ -f "$f" ] || continue
	echo "  $(basename "$f"): $("$AR" t "$f" | tr '\n' ' ')"
done

hdr "versoes embutidas nos blobs"
for f in $WIFI_LIBS $PHY_LIBS $COEX_LIBS $BT_LIBS; do
	[ -f "$f" ] || continue
	echo "  --- $(basename "$f")"
	"$TC-strings" "$f" 2>/dev/null | grep -iE "^(esp|idf|version|v[0-9]|lib.*\.a)" | grep -iE "version|v5\.|v4\.|git" | sort -u | head -5 | sed 's/^/      /'
done
