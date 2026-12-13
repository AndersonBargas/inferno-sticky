#!/usr/bin/env python3
"""Gera o /icons/inferno.bit do rootimg a partir do logo do tree.

O original (`inferno-os/icons/inferno.bit`) e' o banner classico do Inferno
4e: 300x207, canal **m8** com a paleta padrao do Inferno (`memdefcmap`),
21.069 B.  Ele nao serve no Sticky por tres motivos:

1. tamanho: 300x207 + titlebar + a linha de versao dao uma janela de
   314x253 numa tela de 400x240 (314x253 nao cabe nem sem a toolbar, que
   ocupa os 32 px de baixo: sobram 400x208);
2. cores: o painel e-ink so' mostra **4 niveis** (`epd.c`: `lvl = v>>6`),
   e o vermelho do wordmark (221,0,0) tem luminancia 66 -- viraria o
   nivel 1 (cinza escuro) sobre fundo preto, praticamente invisivel;
3. orcamento: o FS tem 262.144 B nas 4 paginas de DROM.

Este script decodifica o .bit do tree, aplica o mapa de cinza do painel e
grava um .bit **m8** (1 byte/pixel) reduzido/cortado para caber na janela,
usando so' 4 indices da paleta -- os que caem nos 4 tons do painel:

    nivel do painel  0    1     2     3
    indice m8        0x00 0x55  0xAA  0xFF
    luminancia       0    85    170   255

O canal tem de continuar **m8**: no `libtk/label.c` um bitmap com
componente CGrey (`k1/k2/k4/k8`) nao e' desenhado como imagem, e' usado
como **mascara** com a cor de frente do label (`draw(i, s, fgnd, img, ZP)`)
-- um .bit k2 com o fundo preto saia todo preto na tela (aconteceu).

    # o que esta' na imagem hoje: banner inteiro reduzido para 232x160
    ./scripts/inferno-logo.py --fit 232 160 -o rootimg/icons/inferno.bit

    # alternativa 1:1 (sem reducao, corta o resto da face)
    ./scripts/inferno-logo.py --crop 300 150 -o rootimg/icons/inferno.bit

    # so' conferir (grava PNG de preview, nao toca no rootimg)
    ./scripts/inferno-logo.py --fit 232 160 --preview out/logo

O mapa de cinza e' `max(luminancia, 0.75*max(r,g,b))`: a luminancia pura
apaga o vermelho do wordmark (66/255) e o valor maximo do canal o estoura
(255); a mistura deixa o wordmark no nivel 2 (cinza claro) e mantem a
textura da face.  A quantizacao e' por posterizacao (sem dithering): no
e-ink o dithering de Floyd-Steinberg vira um chuvisco e o banner perde a
nitidez das letras.
"""
import re
import sys

import numpy as np
from PIL import Image

NMEM = 1024          # janela do codec de .bit comprimido (include/draw.h)
NMATCH = 3
NCBLOCK = 6000       # _compblocksize() minimo (include/draw.h)
LEVELS = (0, 64, 128, 255)    # os 4 tons que o epd.c mostra (v>>6)
# indice m8 (paleta do Inferno) de cada nivel: o cinza da rampa 0x00..0xFF
M8INDEX = (0x00, 0x55, 0xAA, 0xFF)


# ---------------------------------------------------------------- leitura

def decode_bit(path, strict=False):
    """Decodifica um .bit comprimido: devolve (chan, (w,h), bytes).

    Com `strict`, aplica a checagem de "phase error" do `cloadmemimage`
    (run ou copia que atravessa a fronteira de uma linha e' erro) -- e' o
    que o kernel faz ao carregar o bitmap.
    """
    d = open(path, 'rb').read()
    if d[:11] != b'compressed\n':
        raise SystemExit('%s: nao e um .bit comprimido' % path)
    o = 11
    f = [d[o + 12 * i:o + 12 * (i + 1)] for i in range(5)]
    chan = f[0].strip().decode()
    x0, y0, x1, y1 = [int(v) for v in f[1:]]
    o += 60
    w, h = x1 - x0, y1 - y0
    try:
        depth = {'m8': 8, 'k8': 8, 'k4': 4, 'k2': 2, 'k1': 1}[chan]
    except KeyError:
        raise SystemExit('%s: canal %s nao suportado' % (path, chan))
    bpl = (w * depth + 7) // 8
    out = bytearray()
    miny = y0
    while miny != y1:
        hdr = d[o:o + 24]
        o += 24
        maxy = int(hdr[0:11])
        nb = int(hdr[12:23])
        data = d[o:o + nb]
        o += nb
        need = (maxy - miny) * bpl
        mem = bytearray(NMEM)
        mp = 0
        u = 0
        res = bytearray()
        while len(res) < need:
            c = data[u]
            u += 1
            if c >= 128:            # run de literais
                if strict and (len(res) % bpl) + (c - 127) > bpl:
                    raise SystemExit('%s: phase error (run) em %d' % (path, len(res)))
                for _ in range(c - 127):
                    b = data[u]
                    u += 1
                    res.append(b)
                    mem[mp] = b
                    mp = (mp + 1) % NMEM
            else:                   # copia da janela
                if strict and (len(res) % bpl) + ((c >> 2) + NMATCH) > bpl:
                    raise SystemExit('%s: phase error (copia) em %d' % (path, len(res)))
                offs = data[u] + ((c & 3) << 8) + 1
                u += 1
                om = (mp - offs) % NMEM
                for _ in range((c >> 2) + NMATCH):
                    b = mem[om]
                    res.append(b)
                    mem[mp] = b
                    mp = (mp + 1) % NMEM
                    om = (om + 1) % NMEM
        out += res
        miny = maxy
    return chan, (w, h), bytes(out)


def default_palette():
    """cmap2rgb do memdefcmap (libmemdraw/cmap.c) -- a paleta do m8."""
    src = open('inferno-os/libmemdraw/cmap.c').read()
    i = src.index('/* cmap2rgb */ {') + len('/* cmap2rgb */ {')
    j = src.index('}', i)
    v = [int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', src[i:j])]
    if len(v) != 768:
        raise SystemExit('cmap.c: tabela cmap2rgb com %d bytes' % len(v))
    return np.array(v, dtype=np.uint8).reshape(256, 3)


def load_logo(path):
    """Le o banner do tree e devolve (w, h, RGB uint8) usando a paleta."""
    chan, (w, h), data = decode_bit(path)
    if chan != 'm8':
        raise SystemExit('%s: esperava m8, veio %s' % (path, chan))
    idx = np.frombuffer(data, dtype=np.uint8).reshape(h, w)
    return w, h, default_palette()[idx]


# ---------------------------------------------------------------- cinza

def to_grey(rgb):
    """Luminancia do Inferno (RGB2K) com o reforco dos canais saturados."""
    r = rgb.astype(np.uint32)
    k = ((156763 * r[:, :, 0] + 307758 * r[:, :, 1] + 59769 * r[:, :, 2]) >> 19)
    v = rgb.max(axis=2)
    return np.clip(np.maximum(k, 0.75 * v), 0, 255).astype(np.uint8)


def posterize(grey):
    """Aproxima cada pixel do nivel mais proximo entre os 4 do painel."""
    lev = np.array(LEVELS, dtype=np.int32)
    d = np.abs(grey.astype(np.int32)[:, :, None] - lev[None, None, :])
    return lev[d.argmin(axis=2)].astype(np.uint8)


def m8index(grey):
    """Converte os 4 niveis (0/64/128/255) nos indices m8 da rampa."""
    lev = np.array(LEVELS, dtype=np.int32)
    idx = np.abs(grey.astype(np.int32)[:, :, None] - lev[None, None, :])
    out = np.array(M8INDEX, dtype=np.uint8)[idx.argmin(axis=2)]
    # fidelidade: o que nao for um dos 4 tons tem de ter sido posterizado
    if not np.isin(grey, LEVELS).all():
        raise SystemExit('m8index: imagem nao posterizada')
    return out


# ---------------------------------------------------------------- escrita

def encode_bit(w, h, pixels, chan='m8', rows=64):
    """Grava um .bit comprimido m8 (1 byte/pixel) com LZ77."""
    if chan != 'm8':
        raise SystemExit('encode_bit: so m8')
    bpl = w
    raw = np.ascontiguousarray(pixels, dtype=np.uint8).tobytes()
    out = bytearray(b'compressed\n')
    out += ('%11s %11d %11d %11d %11d ' % (chan, 0, 0, w, h)).encode()
    for y0 in range(0, h, rows):
        y1 = min(y0 + rows, h)
        enc = lz77(raw[y0 * bpl:y1 * bpl], bpl)
        if len(enc) > NCBLOCK:
            raise SystemExit('bloco comprimido %d > %d' % (len(enc), NCBLOCK))
        out += ('%11d %11d ' % (y1, len(enc))).encode()
        out += enc
    return bytes(out)


def lz77(raw, bpl):
    """Codec do libmemdraw (janela 1024, match de 3..34, runs de 128).

    O decoder (`cloadmemimage`) recusa run ou copia que atravesse a
    fronteira de uma linha ("phase error"), entao o codificador trabalha
    linha a linha: a janela de 1024 B atravessa linhas, mas nada que sai
    do codec ocupa bytes de duas linhas.
    """
    out = bytearray()
    n = len(raw)
    lit = bytearray()

    def flush():
        while lit:
            c = min(128, len(lit))
            out.append(128 + c - 1)
            out.extend(lit[:c])
            del lit[:c]

    for row in range(0, n, bpl):
        rowend = min(row + bpl, n)
        i = row
        while i < rowend:
            best = 0
            bestoff = 0
            start = max(0, i - NMEM)
            key = raw[i:i + NMATCH]
            if rowend - i >= NMATCH and len(key) == NMATCH:
                j = start
                while j < i:
                    if raw[j:j + NMATCH] == key:
                        ln = NMATCH
                        while (ln < 34 and i + ln < rowend
                               and raw[j + ln] == raw[i + ln]):
                            ln += 1
                        if ln > best:
                            best = ln
                            bestoff = i - j - 1
                            if ln == 34:
                                break
                    j += 1
            if best >= NMATCH:
                flush()
                out.append(((best - NMATCH) << 2) + (bestoff >> 8))
                out.append(bestoff & 255)
                i += best
            else:
                lit.append(raw[i])
                i += 1
                if len(lit) == 128:
                    flush()
        flush()
    flush()
    return bytes(out)


# ---------------------------------------------------------------- main

def main(argv):
    src = 'inferno-os/icons/inferno.bit'
    out = None
    preview = None
    mode = None
    size = None
    i = 1
    while i < len(argv):
        a = argv[i]
        if a in ('--fit', '--crop'):
            mode, size = a[2:], (int(argv[i + 1]), int(argv[i + 2]))
            i += 3
            continue
        if a == '-o':
            out = argv[i + 1]
            i += 2
            continue
        if a == '--preview':
            preview = argv[i + 1]
            i += 2
            continue
        if a == '--src':
            src = argv[i + 1]
            i += 2
            continue
        raise SystemExit('opcao desconhecida: %s' % a)
    if mode is None:
        raise SystemExit(__doc__)

    w, h, rgb = load_logo(src)
    grey = to_grey(rgb)
    tw, th = size
    img = Image.fromarray(grey, 'L')
    if mode == 'fit':
        img = img.resize((tw, th), Image.LANCZOS)
    else:
        if tw > w or th > h:
            raise SystemExit('crop %dx%d maior que o logo %dx%d' % (tw, th, w, h))
        img = img.crop((0, 0, tw, th))
    q = posterize(np.array(img))
    pix = m8index(q)

    print('logo %dx%d (%s) -> %dx%d %s' % (w, h, src, tw, th, mode))
    print('niveis do painel: %s' % np.bincount(
        (q // 64).ravel().clip(0, 3), minlength=4).tolist())

    if preview:
        Image.fromarray(q, 'L').resize((tw * 2, th * 2), Image.NEAREST).save(
            preview + '.png')
        print('preview %s.png' % preview)

    if out:
        data = encode_bit(tw, th, pix)
        open(out, 'wb').write(data)
        # rele com a checagem de linha do kernel e compara com o pedido
        chan, (rw, rh), back = decode_bit(out, strict=True)
        if (rw, rh) != (tw, th) or bytes(back) != pix.tobytes():
            raise SystemExit('%s: round-trip diferente do original' % out)
        print('%s: %d B (%s %dx%d, round-trip ok)' % (out, len(data), chan, rw, rh))


if __name__ == '__main__':
    main(sys.argv)
