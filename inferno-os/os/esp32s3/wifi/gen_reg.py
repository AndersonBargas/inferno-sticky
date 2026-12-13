#!/usr/bin/env python3
"""Gera wifi/regdata.c: as tabelas regulatorias do IDF para o ESP32-S3.

`libnet80211.a` referencia `regulatory_data` e `regdomain_table` (pais ->
faixas de canal / potencia).  O IDF as define em
`components/esp_wifi/regulatory/esp_wifi_regulatory.c`, em duas metades
(`#ifdef CONFIG_SOC_WIFI_SUPPORT_5G` / `#else`); o S3 nao tem 5 GHz, logo
vale a segunda (20 perfis + sentinela, 2 regras por perfil).

Extraimos o texto do `#else` e trocamos os nomes do enum pelos valores,
para nao depender de nenhum cabecalho do IDF no kernel (-nostdinc).  Os
tipos sao reescritos aqui com o MESMO layout (bitfields inclusive): o
blob le essas tabelas com o layout do compilador dele.

    wifi_regdomain_t  { char cn[2]; uchar regulatory_type; }   -> 3 B
    wifi_reg_rule_t   { uchar ini, fim; ushort bw:3, eirp:6,
                        dfs:1, res:6; }                       -> 4 B
    wifi_regulatory_t { uchar n; wifi_reg_rule_t r[2]; }       -> 10 B
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
SRC = os.path.join(ROOT, 'esp-idf', 'components', 'esp_wifi', 'regulatory',
                   'esp_wifi_regulatory.c')

HEAD = '''/* GERADO por wifi/gen_reg.py -- nao editar.
 *
 * Tabelas regulatorias do IDF (components/esp_wifi/regulatory/
 * esp_wifi_regulatory.c, metade sem CONFIG_SOC_WIFI_SUPPORT_5G = a do
 * ESP32-S3).  Layout replicado: wifi_regdomain_t 3 B, wifi_reg_rule_t
 * 4 B (bitfields ushort), wifi_regulatory_t 10 B.
 */

#include "u.h"

typedef struct WifiRegRule WifiRegRule;
struct WifiRegRule {
\tuchar\tstart_channel;
\tuchar\tend_channel;
\tushort\tmax_bandwidth : 3;
\tushort\tmax_eirp : 6;
\tushort\tis_dfs : 1;
\tushort\treserved : 6;
};

typedef struct WifiRegulatory WifiRegulatory;
struct WifiRegulatory {
\tuchar\t\tn_reg_rules;
\tWifiRegRule\treg_rules[2];
};

typedef struct WifiRegdomain WifiRegdomain;
struct WifiRegdomain {
\tchar\tcn[2];
\tuchar\tregulatory_type;
};

'''


def block(text, start):
    """Devolve o texto de `{ ... }` a partir do primeiro `{` em start."""
    i = text.index('{', start)
    depth = 0
    for j in range(i, len(text)):
        c = text[j]
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                return text[i:j + 1]
    raise SystemExit('chaves desbalanceadas')


def main():
    src = open(SRC).read()
    m = re.search(r'^#else\s*$', src, re.M)
    if not m:
        raise SystemExit('nao achei o #else do CONFIG_SOC_WIFI_SUPPORT_5G')
    tail = src[m.end():]
    tail = re.split(r'^#endif', tail, 1, re.M)[0]

    enums = {}
    em = re.search(r'typedef enum \{(.*?)\}\s*esp_wifi_regulatory_type_t;', tail, re.S)
    if not em:
        raise SystemExit('enum regulatorio nao encontrado')
    val = 0
    for line in em.group(1).splitlines():
        line = line.split('/*')[0].strip().rstrip(',')
        if not line:
            continue
        mm = re.match(r'^(ESP_WIFI_REGULATORY_TYPE_\w+)\s*(?:=\s*(\d+))?$', line)
        if not mm:
            raise SystemExit('linha de enum estranha: %r' % line)
        if mm.group(2) is not None:
            val = int(mm.group(2))
        enums[mm.group(1)] = val
        val += 1

    def table(name, prefix):
        i = tail.index('const %s %s[] =' % (prefix, name))
        body = block(tail, i)
        body = re.sub(r'\b(ESP_WIFI_REGULATORY_TYPE_\w+)\b',
                      lambda mm: str(enums[mm.group(1)]), body)
        return body

    reg = table('regdomain_table', 'wifi_regdomain_t')
    dat = table('regulatory_data', 'wifi_regulatory_t')

    out = os.path.join(HERE, 'regdata.c')
    with open(out, 'w') as fp:
        fp.write(HEAD)
        fp.write('char *wifi_reg_index[%d] = {\n' % (max(enums.values()) + 1))
        for k, v in sorted(enums.items(), key=lambda kv: kv[1]):
            fp.write('\t[%2d] = "%s",\n' % (v, k.replace('ESP_WIFI_REGULATORY_TYPE_', '')))
        fp.write('};\n\n')
        fp.write('const WifiRegdomain regdomain_table[] = %s;\n\n' % reg)
        fp.write('const WifiRegulatory regulatory_data[] = %s;\n' % dat)
    nreg = reg.count('{') - reg.count('{ ')
    print('wifi/gen_reg.py: %s' % out)
    print('  enum: %d valores, regdomain_table: %d entradas, '
          'regulatory_data: %d perfis' %
          (len(enums), reg.count('\n    {'), dat.count('\n    /*')))


if __name__ == '__main__':
    sys.exit(main())
