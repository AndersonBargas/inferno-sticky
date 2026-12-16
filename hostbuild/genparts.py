#!/usr/bin/env python3
"""Tabela de particoes do ESP32-S3: CSV -> binario (formato da IDF).

    genparts.py <partitions.csv> --bin <saida.bin>
    genparts.py <partitions.csv> --print
    genparts.py <partitions.csv> --get rootfs --field offset

O CSV e' o mesmo formato do `gen_esp32part.py' da IDF (nome, tipo,
subtipo, offset, tamanho[, flags]), para a tabela poder ser lida pelo
bootloader da IDF e pelo `esptool`.  Este script existe porque o kernel
deste port NAO usa o build da IDF: ele precisa da tabela so' como dado
para o `mkflash.sh' gravar em 0x8000 e para o `ckimage.py' conferir os
offsets.

Formato binario (components/partition_table/gen_esp32part.py):
  32 bytes por entrada: magic 0xAA50 (2), tipo (1), subtipo (1),
  offset (4 LE), tamanho (4 LE), nome (16), flags (4);
  uma entrada final com magic 0xEBEB + MD5 (16 bytes) das entradas;
  o resto do setor de 4 KB com 0xFF.

Offset e tamanho aceitam decimal, 0x..., e sufixos K/M (1024/1048576).
O campo offset pode ficar vazio: nesse caso ele vem logo depois da
particao anterior (alinhado), como no gen_esp32part.py.

A tabela e' conferida: sem sobreposicao, dentro de 16 MB (limite da
janela de 24 bits do cache do S3 -- ver docs/port-plan.md §67), e
`app' com offset alinhado em 64 KB (o bootloader mapeia a imagem em
paginas de 64 KB).
"""
import hashlib
import struct
import sys

MAGIC = b'\xaa\x50'
MD5_MAGIC = b'\xeb\xeb' + b'\xff' * 14
ENTRY = '<2sBBLL16sL'
PART_MAX = 0x1000          # setor da tabela de particoes
FLASH_MAX = 0x1000000      # 16 MB: limite da janela de cache do S3

TYPES = {'app': 0, 'data': 1}
SUBTYPES = {
    'factory': 0x00, 'test': 0x20,
    'ota': 0x00, 'phy': 0x01, 'nvs': 0x02, 'coredump': 0x03,
    'nvs_keys': 0x04, 'efuse': 0x05, 'undefined': 0x06,
    'esphttpd': 0x80, 'fat': 0x81, 'spiffs': 0x82, 'littlefs': 0x83,
}
# app ota_0..ota_15 (0x10..0x1f)
SUBTYPES.update({'ota_%d' % i: 0x10 + i for i in range(16)})


def die(msg):
    raise SystemExit('genparts: ' + msg)


def number(s):
    s = s.strip()
    if not s:
        return None
    mul = 1
    if s[-1] in 'KkMm':
        mul = 1024 if s[-1] in 'Kk' else 1024 * 1024
        s = s[:-1]
    try:
        return int(s, 0) * mul
    except ValueError:
        die('numero invalido: %r' % s)


def parse(path):
    parts = []
    for ln, line in enumerate(open(path), 1):
        line = line.split('#')[0].strip()
        if not line:
            continue
        f = [x.strip() for x in line.split(',')]
        if len(f) < 5:
            die('%s:%d: faltam campos' % (path, ln))
        name, typ, sub, off, size = f[:5]
        flags = number(f[5]) if len(f) > 5 and f[5] else 0
        if len(name) >= 16:
            die('%s:%d: nome %r tem >= 16 bytes' % (path, ln, name))
        t = TYPES.get(typ, None)
        if t is None:
            t = number(typ)
            if t is None:
                die('%s:%d: tipo invalido %r' % (path, ln, typ))
        st = SUBTYPES.get(sub, None)
        if st is None:
            st = number(sub)
            if st is None:
                die('%s:%d: subtipo invalido %r' % (path, ln, sub))
        parts.append({'name': name, 'type': t, 'subtype': st,
                      'offset': number(off), 'size': number(size),
                      'flags': flags or 0, 'line': ln})
    if not parts:
        die('%s: tabela vazia' % path)
    if len(parts) >= PART_MAX // 32:
        die('entradas demais (max %d)' % (PART_MAX // 32 - 1))

    pos = 0
    for p in parts:
        if p['size'] is None or p['size'] <= 0:
            die('%s:%d: tamanho invalido' % (path, p['line']))
        if p['offset'] is None:
            p['offset'] = (pos + 0xfff) & ~0xfff
        if p['offset'] % 0x1000:
            die('%s:%d: offset %#x nao e\' multiplo de 4 KB'
                % (path, p['line'], p['offset']))
        if p['offset'] < pos:
            die('%s:%d: %r em %#x sobrepoe a particao anterior (fim %#x)'
                % (path, p['line'], p['name'], p['offset'], pos))
        pos = p['offset'] + p['size']
        if pos > FLASH_MAX:
            die('%s:%d: %r termina em %#x, acima de %#x (janela do cache)'
                % (path, p['line'], p['name'], pos, FLASH_MAX))
    for p in parts:
        if p['type'] == 0 and p['offset'] % 0x10000:
            die('%s: particao de app %r em %#x nao esta\' alinhada em 64 KB'
                % (path, p['name'], p['offset']))
    return parts


def binary(parts):
    b = b''
    for p in parts:
        b += struct.pack(ENTRY, MAGIC, p['type'], p['subtype'],
                         p['offset'], p['size'], p['name'].encode(), p['flags'])
    b += MD5_MAGIC + hashlib.md5(b).digest()
    return b + b'\xff' * (PART_MAX - len(b))


def get(parts, name, field):
    for p in parts:
        if p['name'] == name:
            return p[field]
    die('particao %r nao existe' % name)


def main():
    if len(sys.argv) < 3:
        die(__doc__)
    csv = sys.argv[1]
    out = None
    fields = {}
    show = False
    i = 2
    while i < len(sys.argv):
        a = sys.argv[i]
        if a == '--bin':
            i += 1
            out = sys.argv[i]
        elif a == '--print':
            show = True
        elif a == '--get':
            i += 1
            fields['name'] = sys.argv[i]
        elif a == '--field':
            i += 1
            fields['field'] = sys.argv[i]
        else:
            die('opcao desconhecida: %s' % a)
        i += 1
    parts = parse(csv)
    if fields:
        if 'name' not in fields or 'field' not in fields:
            die('--get exige --field')
        if fields['field'] not in ('offset', 'size', 'type', 'subtype'):
            die('campo invalido: %s' % fields['field'])
        print('0x%x' % get(parts, fields['name'], fields['field']))
        return
    if show:
        print('%-10s %-5s %-8s %10s %10s' % ('nome', 'tipo', 'subtipo', 'offset', 'tamanho'))
        for p in parts:
            print('%-10s %-5d 0x%02x     0x%08x 0x%08x'
                  % (p['name'], p['type'], p['subtype'], p['offset'], p['size']))
        print('fim: 0x%x (%d KB), setor da tabela: %d bytes'
              % (parts[-1]['offset'] + parts[-1]['size'],
                 (parts[-1]['offset'] + parts[-1]['size']) // 1024, PART_MAX))
    if out:
        open(out, 'wb').write(binary(parts))
        print('genparts: %s -> %s (%d particoes)' % (csv, out, len(parts)))


if __name__ == '__main__':
    main()
