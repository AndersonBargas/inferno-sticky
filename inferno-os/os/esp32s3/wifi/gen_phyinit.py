#!/usr/bin/env python3
"""Gera wifi/phyinit.c: a tabela `esp_phy_init_data_t` do ESP32-S3.

`register_chipv7_phy()` (libphy.a, blob) recebe um `esp_phy_init_data_t`
= `{ uchar params[128]; }` com os parametros de RF por taxa.  O IDF os
define em `components/esp_phy/esp32s3/phy_init_data.c` com
`LIMIT(CONFIG_ESP_PHY_MAX_TX_POWER * 4, 0, 0xNN)`; aqui resolvemos o
`LIMIT` para a potencia maxima PADRAO do IDF (20 dBm) e emitimos a
tabela como um vetor estatico, sem nenhum cabecalho do IDF no kernel
(-nostdinc).

O caminho do IDF vem de $IDF_PATH, senao do irmao `../esp32/esp-idf`
(a copia isolada do repo nao tem o esp-idf dentro).

    python3 wifi/gen_phyinit.py
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))

MAXTX = 20              # CONFIG_ESP_PHY_MAX_TX_POWER (default do IDF)


def idfpath():
    p = os.environ.get('IDF_PATH')
    if p and os.path.isdir(p):
        return p
    for c in (os.path.join(ROOT, 'esp-idf'),
              os.path.join(ROOT, '..', 'esp32', 'esp-idf')):
        if os.path.isdir(c):
            return os.path.abspath(c)
    sys.exit('gen_phyinit: esp-idf nao encontrado (use IDF_PATH=...)')


def limit(expr):
    """LIMIT(CONFIG_ESP_PHY_MAX_TX_POWER * 4, lo, hi) -> valor"""
    return min(max(MAXTX * 4, 0), int(expr, 0))


def main():
    src = os.path.join(idfpath(), 'components', 'esp_phy', 'esp32s3',
                       'phy_init_data.c')
    text = open(src).read()
    m = re.search(r'const esp_phy_init_data_t\s+phy_init_data\s*=\s*\{\s*\{(.*?)\}\s*\}',
                  text, re.S)
    if not m:
        sys.exit('gen_phyinit: nao achei a tabela em %s' % src)
    body = m.group(1)
    vals = []
    tok = re.compile(r'LIMIT\s*\(\s*CONFIG_ESP_PHY_MAX_TX_POWER\s*\*\s*4\s*,'
                     r'\s*(0x[0-9a-fA-F]+|\d+)\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*\)'
                     r'|(0x[0-9a-fA-F]+|\d+)')
    for m2 in tok.finditer(body):
        if m2.group(1) is not None:
            vals.append(min(max(MAXTX * 4, int(m2.group(1), 0)),
                            int(m2.group(2), 0)))
        else:
            vals.append(int(m2.group(3), 0))
    if len(vals) > 128:
        sys.exit('gen_phyinit: %d bytes, o struct so tem 128' % len(vals))
    # a tabela do IDF e' menor que 128 e o resto e' zero (agregado init)
    implicit = 128 - len(vals)
    vals += [0] * implicit

    out = os.path.join(HERE, 'phyinit.c')
    with open(out, 'w') as f:
        f.write('/* GERADO por wifi/gen_phyinit.py -- nao editar.\n'
                ' *\n'
                ' * esp_phy_init_data_t do ESP32-S3 (128 B), de\n'
                ' * components/esp_phy/esp32s3/phy_init_data.c com\n'
                ' * LIMIT(CONFIG_ESP_PHY_MAX_TX_POWER*4, 0, 0xNN) resolvido para\n'
                ' * %d dBm (o default do IDF).  O `register_chipv7_phy()` do\n'
                ' * libphy.a le exatamente estes 128 bytes.\n'
                ' */\n\n'
                '#include "u.h"\n\n'
                'const uchar phy_init_params[128] = {\n' % MAXTX)
        for i in range(0, 128, 8):
            f.write('\t' + ', '.join('0x%02x' % v for v in vals[i:i + 8]) + ',\n')
        f.write('};\n')
    print('gen_phyinit: %s (%d + %d implicitos = %d bytes)'
          % (out, 128 - implicit, implicit, len(vals)))


if __name__ == '__main__':
    main()
