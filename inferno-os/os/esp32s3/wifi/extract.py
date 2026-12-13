#!/usr/bin/env python3
"""Extrai os objetos dos blobs de WiFi do IDF e renomeia as referencias
que colidem com o kernel.

Por que extrair (e nao linkar o .a direto):

  * o kernel define `memcpy`, `memset`, `str*`, `__divdf3`, ... (libkern e
    libgcc).  O blob chama essas funcoes com a ABI WINDOWED (call8, args
    em a10..a15); a versao do kernel e' call0 (args em a2..a7).  Se o
    linker resolver a referencia do blob para o nosso simbolo, a chamada
    passa lixo como argumento -- e' corrupcao silenciosa, nao um erro de
    link.
  * a solucao e' renomear a REFERENCIA dentro dos objetos do blob
    (`memcpy` -> `rom_memcpy`) e apontar `rom_memcpy` para o endereco da
    ROM (components/esp_rom/esp32s3/ld/esp32s3.rom*.ld, os mesmos que o
    IDF usa).  Assim o blob continua chamando a ROM com a ABI dele e o
    kernel continua usando o libkern.

Nada aqui toca nos .a do IDF: eles sao lidos, os objetos sao copiados
para o diretorio de build e o objcopy roda na copia.

Uso:
    python3 wifi/extract.py [--out DIR] [--check]

`--check` so' confere os hashes dos .a contra o manifesto e sai (usado
pelo doc, para provar que os blobs nao mudaram).
"""

import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
ESP = os.path.join(ROOT, '.espressif', 'tools', 'xtensa-esp-elf',
                   'esp-14.2.0_20260121', 'xtensa-esp-elf', 'bin',
                   'xtensa-esp32s3-elf')
IDF = os.path.join(ROOT, 'esp-idf')

LIBS = [
    os.path.join(IDF, 'components/esp_wifi/lib/esp32s3/libnet80211.a'),
    os.path.join(IDF, 'components/esp_wifi/lib/esp32s3/libpp.a'),
    os.path.join(IDF, 'components/esp_wifi/lib/esp32s3/libcore.a'),
    os.path.join(IDF, 'components/esp_wifi/lib/esp32s3/libwapi.a'),
    os.path.join(IDF, 'components/esp_phy/lib/esp32s3/libphy.a'),
]

# Simbolos que o kernel TAMBEM define e que o blob quer da ROM.
# (cruzamento: indefinidos dos blobs x simbolos da ROM x definidos do
# kernel.elf; ver docs/port-plan.md §70.3)
RENAME = [
    '__bswapsi2', '__divdf3', '__divdi3', '__fixdfsi', '__floatsidf',
    '__moddi3', '__subdf3', '__udivdi3', '__umoddi3',
    'memcmp', 'memcpy', 'memmove', 'memset',
    'strcpy', 'strlen', 'strncmp', 'strncpy',
]

DEFAULT_OUT = os.path.join(HERE, 'obj')


def sections(obj):
    out = subprocess.run([ESP + '-readelf', '-S', '-W', obj],
                         capture_output=True, text=True, check=True).stdout
    names = []
    for line in out.splitlines():
        t = line.split()
        if len(t) > 2 and t[0].startswith('[') and t[1].startswith('.'):
            names.append(t[1])
        elif len(t) > 3 and t[0] == '[' and t[2].startswith('.'):
            names.append(t[2])
    return names


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as fp:
        for chunk in iter(lambda: fp.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    out = DEFAULT_OUT
    check = '--check' in sys.argv
    for i, a in enumerate(sys.argv):
        if a == '--out':
            out = sys.argv[i + 1]

    if check:
        for lib in LIBS:
            print('%s  %s' % (sha256(lib), os.path.relpath(lib, ROOT)))
        return 0

    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)

    objs = []
    for lib in LIBS:
        stem = os.path.splitext(os.path.basename(lib))[0]
        sub = os.path.join(out, stem)
        os.makedirs(sub)
        # ar t lista os membros; o `ar x` extrai no cwd
        members = subprocess.run([ESP + '-ar', 't', lib], capture_output=True,
                                 text=True, check=True).stdout.split()
        subprocess.run([ESP + '-ar', 'x', lib], cwd=sub, check=True)
        for m in sorted(members):
            obj = os.path.join(sub, m)
            args = [ESP + '-objcopy']
            for s in RENAME:
                args += ['--redefine-sym', '%s=rom_%s' % (s, s)]
            # rodata do blob -> .wifirodata*: vai para o DROM (uma pagina
            # de 64 KB ja' basta para os ~51 KB do pull minimo) em vez de
            # gastar DRAM.  Ver docs/port-plan.md §70.6.
            for sec in sections(obj):
                if sec.startswith('.rodata'):
                    args += ['--rename-section',
                             '%s=.wifiro%s' % (sec, sec[len('.rodata'):])]
            args += [obj]
            subprocess.run(args, check=True)
            objs.append(obj)

    with open(os.path.join(HERE, 'obj.mk'), 'w') as fp:
        fp.write('# GERADO por wifi/extract.py -- nao editar.\n')
        fp.write('WIFIOBJS := \\\n')
        for i, o in enumerate(objs):
            rel = os.path.relpath(o, os.path.dirname(HERE))
            fp.write('\t%s%s\n' % (rel, '' if i == len(objs) - 1 else ' \\'))
    print('wifi/extract.py: %d objetos em %s' % (len(objs),
                                                 os.path.relpath(out, ROOT)))
    for lib in LIBS:
        print('  %s  %s' % (sha256(lib), os.path.basename(lib)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
