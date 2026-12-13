#!/usr/bin/env python3
"""Empacota uma familia de fontes do Inferno num arquivo unico (fontpack).

    mkfontpack.py <arquivo.font> <saida.pack>
    mkfontpack.py --dir <rootimg/fonts/mesa>     # todos os *.font do diretorio

Um `.font' do Inferno nao e' uma fonte: e' um INDICE de subfontes.  Abrir
`/fonts/mesa/text.13.font' custa 1 abertura para o texto + 1 abertura por
FAIXA (`emoji.13' aparece 59 vezes!) so' para o `subfontname()' conferir
que o arquivo existe + 1 abertura/leitura por subfonte distinta.  No
silicio cada abertura e' uma caminhada de path no devroot com
release/acquire do Dis (~10 ms): 73 aberturas por fonte (ver
docs/port-plan.md, round 79).

O pack junta o texto do `.font' e o BYTE A BYTE de cada subfonte que ele
referencia.  O `openfont' do libdraw reconhece a magia "MFP1", carrega o
arquivo inteiro de uma vez e monta as Images na RAM pelo mesmo caminho do
`creadimage' -- 1 abertura por familia em vez de 73.

Formato (little-endian):

    0   "MFP1"
    4   u32 nsub          numero de subfontes
    8   u32 textlen       tamanho do texto do .font (inclui o NUL final)
    12  u32 indexoff      offset do indice
    16  u32 dataoff       offset do primeiro blob
    20  texto do .font    (textlen bytes, termina em NUL)
    indexoff: nsub entradas, na ordem em que aparecem no .font:
        u16 namelen
        char name[namelen]   nome da subfonte COMO ESTA no .font
        u32 off              offset do blob no pack
        u32 len              tamanho do blob (o arquivo original inteiro)
    dataoff: os blobs, na ordem do indice, alinhados em 4 bytes

O blob e' o arquivo da subfonte inteiro: o cabecalho "compressed\\n", os
blocos da imagem e a tabela Fontchar que vem depois.  Nada e'
re-codificado -- a imagem que chega na tela e' identica a que o
`readsubfonti()' leria do arquivo solto.

A magia "MFP1" nao colide com um .font de texto (que comeca com um
digito) nem com uma subfonte (que comeca com "compressed").
"""
import os
import struct
import sys

MAGIC = b'MFP1'
HDR = 20
ALIGN = 4


def align(n, a=ALIGN):
    return (n + a - 1) & ~(a - 1)


def subfont_names(text):
    """Nomes de subfonte referenciados, na ordem do .font, sem repetir."""
    out = []
    for line in text.splitlines():
        t = line.split()
        if len(t) < 2:
            continue
        if not t[0].startswith('0x'):
            continue        # linha de altura/ascento (ou lixo)
        name = t[-1]
        if name not in out:
            out.append(name)
    return out


def pack(font_path, out_path, verbose=True):
    with open(font_path, 'rb') as f:
        text = f.read()
    if MAGIC in text[:4]:
        raise SystemExit('%s: ja e um fontpack' % font_path)
    if not text:
        raise SystemExit('%s: vazio' % font_path)
    names = subfont_names(text.decode('utf-8', 'replace'))
    if not names:
        raise SystemExit('%s: nenhuma subfonte' % font_path)

    base = os.path.dirname(os.path.abspath(font_path))
    blobs = []
    total = 0
    for n in names:
        p = os.path.normpath(os.path.join(base, n))
        if not os.path.isfile(p):
            raise SystemExit('%s: subfonte %s nao existe (%s)' % (font_path, n, p))
        with open(p, 'rb') as f:
            d = f.read()
        if not d.startswith(b'compressed\n'):
            raise SystemExit('%s: subfonte %s nao e "compressed"' % (font_path, p))
        blobs.append((n, d))
        total += len(d)

    textblob = text + b'\x00'
    textlen = len(textblob)
    indexoff = align(HDR + textlen)
    indexsize = sum(2 + len(n.encode()) + 8 for n in names)
    dataoff = align(indexoff + indexsize)

    offs = []
    o = dataoff
    for n, d in blobs:
        offs.append((o, len(d)))
        o = align(o + len(d))

    size = o
    out = bytearray(size)
    out[0:4] = MAGIC
    struct.pack_into('<IIII', out, 4, len(names), textlen, indexoff, dataoff)
    out[HDR:HDR + textlen] = textblob
    q = indexoff
    for (n, d), (off, ln) in zip(blobs, offs):
        nb = n.encode()
        struct.pack_into('<H', out, q, len(nb))
        q += 2
        out[q:q + len(nb)] = nb
        q += len(nb)
        struct.pack_into('<II', out, q, off, ln)
        q += 8
        out[off:off + ln] = d
    assert q == indexoff + indexsize

    with open(out_path, 'wb') as f:
        f.write(out)
    if verbose:
        print('fontpack: %s -> %s: %d subfontes, texto %d, dados %d, total %d'
              % (os.path.basename(font_path), os.path.basename(out_path),
                 len(names), textlen, total, size))
    return size


def verify(font_path, pack_path):
    """Le o pack de volta e confere texto + cada blob contra o original."""
    base = os.path.dirname(os.path.abspath(font_path))
    d = open(pack_path, 'rb').read()
    assert d[:4] == MAGIC, 'magia'
    nsub, textlen, indexoff, dataoff = struct.unpack_from('<IIII', d, 4)
    text = d[HDR:HDR + textlen]
    assert text.endswith(b'\x00'), 'texto sem NUL'
    assert text[:-1] == open(font_path, 'rb').read(), 'texto difere'
    q = indexoff
    names = []
    for _ in range(nsub):
        nl = struct.unpack_from('<H', d, q)[0]
        q += 2
        name = d[q:q + nl].decode()
        q += nl
        off, ln = struct.unpack_from('<II', d, q)
        q += 8
        names.append(name)
        p = os.path.normpath(os.path.join(base, name))
        orig = open(p, 'rb').read()
        assert len(orig) == ln, '%s: tamanho' % name
        assert d[off:off + ln] == orig, '%s: bytes' % name
    assert q <= dataoff
    assert names == subfont_names(text.decode('utf-8', 'replace')), 'ordem'
    return True


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    if argv[1] == '--dir':
        if len(argv) != 3:
            raise SystemExit('uso: mkfontpack.py --dir <dir>')
        d = argv[2]
        for fn in sorted(os.listdir(d)):
            if not fn.endswith('.font'):
                continue
            fp = os.path.join(d, fn)
            pp = os.path.join(d, fn[:-len('.font')] + '.pack')
            pack(fp, pp)
            verify(fp, pp)
        return 0
    if len(argv) != 3:
        raise SystemExit(__doc__)
    pack(argv[1], argv[2])
    verify(argv[1], argv[2])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
