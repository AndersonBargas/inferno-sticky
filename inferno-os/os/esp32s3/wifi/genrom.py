#!/usr/bin/env python3
"""Gera wifi/rom.ld: os simbolos da ROM do ESP32-S3 como enderecos
absolutos, do mesmo jeito que o IDF faz.

Fonte: `esp-idf/components/esp_rom/esp32s3/ld/*.ld` (os arquivos que o
link de qualquer app IDF usa).  Sao enderecos de *interface*: muitos sao
stubs de 2 instrucoes (`l32r a9, lit; jx a9`) que saltam para a
implementacao real -- e' o que o IDF linka, entao e' o que o blob espera.

Todos saem como PROVIDE(): se um simbolo com o mesmo nome for definido
por um objeto nosso, a definicao ganha (e' o que o IDF tambem faz).

Alem dos PROVIDE, o arquivo define `rom_<nome>` para os simbolos que o
wifi/extract.py renomeou nos objetos do blob (memcpy, memset, str*,
soft-float): o blob precisa desses enderecos para chamar a ROM com a ABI
windowed, enquanto o kernel usa o libkern (call0).
"""

import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
LD = os.path.join(ROOT, 'esp-idf', 'components', 'esp_rom', 'esp32s3', 'ld')

RENAME = [
    '__bswapsi2', '__divdf3', '__divdi3', '__fixdfsi', '__floatsidf',
    '__moddi3', '__subdf3', '__udivdi3', '__umoddi3',
    'memcmp', 'memcpy', 'memmove', 'memset',
    'strcpy', 'strlen', 'strncmp', 'strncpy',
]

RE = re.compile(r'^\s*(?:PROVIDE\s*\(\s*)?(\w+)\s*=\s*(0x[0-9a-fA-F]+)\s*\)?\s*;', re.M)


def main():
    syms = {}
    dup = {}
    for f in sorted(glob.glob(os.path.join(LD, '*.ld'))):
        for m in RE.finditer(open(f, errors='ignore').read()):
            k, v = m.group(1), int(m.group(2), 16)
            if k in syms and syms[k] != v:
                dup.setdefault(k, set()).add(syms[k])
            syms.setdefault(k, v)

    out = os.path.join(HERE, 'rom.ld')
    with open(out, 'w') as fp:
        fp.write('/* GERADO por wifi/genrom.py -- nao editar.\n')
        fp.write(' * Simbolos da ROM do ESP32-S3 (esp-idf/components/esp_rom/'
                 'esp32s3/ld/*.ld).\n')
        fp.write(' * PROVIDE: uma definicao nossa tem precedencia, como no '
                 'link do IDF.\n */\n\n')
        fp.write('/* --- renomeados nos objetos do blob (ver wifi/extract.py) '
                 '--- */\n')
        for k in RENAME:
            if k not in syms:
                print('genrom: %s nao esta no rom.ld!' % k, file=sys.stderr)
                continue
            fp.write('rom_%s = 0x%08x;\n' % (k, syms[k]))
        fp.write('\n/* --- interface da ROM (%d simbolos) --- */\n' % len(syms))
        for k in sorted(syms):
            fp.write('PROVIDE(%s = 0x%08x);\n' % (k, syms[k]))
    print('wifi/genrom.py: %s (%d simbolos, %d nomes duplicados)'
          % (os.path.relpath(out, ROOT), len(syms), len(dup)))
    for k in dup:
        print('  aviso: %s tem enderecos diferentes entre arquivos' % k)
    return 0


if __name__ == '__main__':
    sys.exit(main())
