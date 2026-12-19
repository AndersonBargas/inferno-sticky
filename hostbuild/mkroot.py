#!/usr/bin/env python3
"""Gera o root FS do Inferno para o ESP32-S3 (tabelas do devroot e imagem).

Duas saidas, dois modos:

1) FS embutido no kernel (o fallback de console, como antes):

    mkroot.py <dir> <saida.c> --prefix <p> --section <sec> [--hdr]

   Gera, no arquivo <saida.c>:

       <p><q>code[]   bytes de cada arquivo, na secao <sec>
       <p>roottab[]   Dirtab[]   -> .data (RAM: rootattach escreve .length)
       <p>rootdata[]  Rootdata[] -> .data
       <p>maxq        int        -> .data

   e, ao lado, <saida>.h com `#define <P>NQID <n>`.

   Com --hdr, emite tambem (na mesma secao dos dados) um cabecalho de
   validacao em runtime `const ulong <p>hdr[4] = {magic, nqid, nbytes, sum}`.

2) FS numa particao da flash (o FS principal, ver os/esp32s3/flash.c):

    mkroot.py <dir> --prefix <p> --image <saida.img> --c <saida.c>
               [--section <sec>]

   Gera:

     <saida.img>  imagem binaria: cabecalho RFS1 (64 B) + area de dados
                  com os arquivos na ordem BFS (cada um alinhado em 16 B).
                  E' isso que scripts/mkflash.sh grava na particao
                  `rootfs' (a mesma que o kernel mapeia na janela de
                  0x3D000000 -- ver os/esp32s3/flash.c).
                  A area de dados comeca pela tabela do devroot (um
                  registro de 56 B por qid: nome, tipo, tamanho, offset,
                  primeiro filho, numero de filhos, dotdot).
     <saida.c>    so' <p>hdr[4] (magic, nqid, nbytes, soma da area de
                  dados): o kernel so' monta a imagem com que foi
                  compilado.

   O kernel monta `rootdata[]' no boot (os/esp32s3/rootsel.c) apontando
   para a janela da flash; o devroot nao muda (le' byte a byte, como
   fazia com o DROM).

Layout do qid e' o mesmo do os/port/mkroot: BFS a partir da raiz, e
`roottab[i]' sempre corresponde a `rootdata[i]' (o devroot depende disso).
"""
import os
import struct
import sys

MAGIC = 0x52465331          # 'RFS1'
SUM_MUL = 31

# binario: u32 LE, 64 bytes
#   0 magic, 4 version, 8 nqid, 12 nfiles, 16 nbytes, 20 sum,
#   24 dataoff, 28 imgsize, 32 datasize, 36 taboff, 40 tabsize,
#   44..63 reservado
#
# taboff/tabsize were reserved (zero) before the tables moved into the
# image.  The version stays 2: an installed kernel checks it before it
# accepts an update (ota.c) and ignores the reserved words.
#
# `sum' e' o acumulador (s = s*31 + byte, 32 bits) de TODOS os bytes da
# area de dados (dataoff..imgsize), incluindo o preenchimento de
# alinhamento entre arquivos -- e' o mesmo laco que o rootsel.c faz no
# boot, byte a byte, pelo mesmo caminho de leitura do devroot.
FMT_VERSION = 2
HDRSIZE = 64
FHDR = '<11I'
# the table of the partition image (header words 9 and 10: offset, size):
# name[28], isdir, length, offset of the bytes in the image, first child,
# number of children, dotdot, reserved -- u32 LE
FTAB = '<28s6I4x'
TABREC = 56


def parse_args(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    src = argv[1]
    opts = {"prefix": None, "section": ".iromdata", "hdr": False,
            "out": None, "image": None, "c": None, "exclude": [], "max": None}
    i = 2
    while i < len(argv):
        a = argv[i]
        if a == "--prefix":
            i += 1
            opts["prefix"] = argv[i]
        elif a == "--section":
            i += 1
            opts["section"] = argv[i]
        elif a == "--exclude":
            # a path under <dir> left out of the image (a board without a
            # screen drops the wm, acme and the fonts)
            i += 1
            opts["exclude"].append(argv[i].strip("/"))
        elif a == "--max":
            # the rootfs partition size: a bigger image is an error
            i += 1
            opts["max"] = int(argv[i], 0)
        elif a == "--hdr":
            opts["hdr"] = True
        elif a == "--image":
            i += 1
            opts["image"] = argv[i]
        elif a == "--c":
            i += 1
            opts["c"] = argv[i]
        elif a.startswith("--"):
            raise SystemExit("mkroot: opcao desconhecida: %s" % a)
        elif opts["out"] is None:
            opts["out"] = a
        else:
            raise SystemExit("mkroot: argumento demais: %s" % a)
        i += 1
    if not opts["prefix"]:
        raise SystemExit("mkroot: --prefix e' obrigatorio")
    if opts["image"]:
        if not opts["c"]:
            raise SystemExit("mkroot: --image exige --c <saida.c>")
        if opts["out"]:
            raise SystemExit("mkroot: --image nao usa saida .c posicional")
    elif not opts["out"]:
        raise SystemExit("mkroot: falta a saida .c (ou use --image)")
    return src, opts


def excluded(path, exclude):
    return any(path == e or path.startswith(e + os.sep) for e in exclude)


def walk_tree(src, exclude=()):
    paths = []
    for dirpath, dirnames, filenames in os.walk(src):
        dirnames.sort()
        filenames.sort()
        for d in dirnames:
            paths.append((os.path.relpath(os.path.join(dirpath, d), src), True))
        for f in filenames:
            paths.append((os.path.relpath(os.path.join(dirpath, f), src), False))
    paths = [(p, d) for p, d in paths if not excluded(p, exclude)]

    name = {0: "."}
    dotdot = {0: 0}
    isdir = {0: True}
    data = {}
    walk = {}
    qid = 1
    for path, isd in paths:
        comps = path.split(os.sep)
        q = 0
        for i, c in enumerate(comps):
            key = (q, c)
            if key not in walk:
                walk[key] = qid
                name[qid] = c
                dotdot[qid] = q
                isdir[qid] = (i < len(comps) - 1 or isd)
                q = qid
                qid += 1
            else:
                q = walk[key]
        if not isd:
            data[q] = open(os.path.join(src, path), "rb").read()

    N = qid
    children = {q: [] for q in range(N)}
    for q in range(1, N):
        children[dotdot[q]].append(q)
    for q in children:
        children[q].sort()

    order = []
    queue = [0]
    while queue:
        q = queue.pop(0)
        order.append(q)
        queue.extend(children[q])
    return name, dotdot, isdir, data, children, order, N


def cname(s):
    """Literal C de uma string com escapes (nomes do FS)."""
    out = []
    for ch in s:
        o = ord(ch)
        if ch == '"' or ch == '\\':
            out.append('\\' + ch)
        elif 32 <= o < 127:
            out.append(ch)
        else:
            out.append('\\%03o' % o)
    return ''.join(out)


def tree_sums(src, order, data):
    total = 0
    csum = 0
    for q in order:
        if q not in data:
            continue
        total += len(data[q])
        for b in data[q]:
            csum = (csum * SUM_MUL + b) & 0xFFFFFFFF
    return total, csum


def common_header(src, p, sec, N, nfiles, total):
    return ['/* gerado por hostbuild/mkroot.py -- nao editar */',
            '/* %s: %d qids, %d arquivos, %d bytes; secao %s */'
            % (os.path.basename(src), N, nfiles, total, sec),
            '#include "u.h"',
            '#include "../port/lib.h"',
            '#include "mem.h"',
            '#include "dat.h"',
            '#include "fns.h"',
            '#include "../port/error.h"',
            '']


def check_names(N, name):
    for q in range(N):
        if len(name[q].encode()) >= 28:      # KNAMELEN (28)
            raise SystemExit("mkroot: nome grande demais (>= 28): %r" % name[q])


def write_h(hout, p, N):
    open(hout, 'w').write('/* gerado por hostbuild/mkroot.py -- nao editar */\n'
                          '#define %sNQID %d\n' % (p.upper(), N))


# ---------------------------------------------------------------- modo 1
def embedded(src, opts):
    p = opts["prefix"]
    sec = opts["section"]
    name, dotdot, isdir, data, children, order, N = walk_tree(src, opts["exclude"])
    check_names(N, name)
    pos = {q: i for i, q in enumerate(order)}
    total, csum = tree_sums(src, order, data)

    attr = '__attribute__((section("%s")))' % sec
    l = common_header(src, p, sec, N, len(data), total)
    for q in order:
        if q in data:
            l.append('%s const uchar %s%dcode[] = {%s};'
                     % (attr, p, q, ','.join(str(x) for x in data[q])))
            l.append('int %s%dlen = %d;' % (p, q, len(data[q])))
    l.append('')
    l.append('int %smaxq = %d;' % (p, N))
    l.append('Dirtab %sroottab[%d] = {' % (p, N))
    for q in order:
        t = 'QTDIR' if isdir[q] else 'QTFILE'
        perm = '0555' if isdir[q] else '0444'
        length = len(data[q]) if q in data else 0
        l.append('\t"%s",\t{%d, 0, %s},\t%d,\t%s,'
                 % (cname(name[q]), pos[q], t, length, perm))
    l.append('};')
    l.append('Rootdata %srootdata[%d] = {' % (p, N))
    for q in order:
        dd = pos[dotdot[q]]
        if isdir[q]:
            if children[q]:
                l.append('\t%d,\t&%sroottab[%d],\t%d,\tnil,'
                         % (dd, p, pos[children[q][0]], len(children[q])))
            else:
                l.append('\t%d,\tnil,\t0,\tnil,' % dd)
        else:
            l.append('\t%d,\t(void*)%s%dcode,\t0,\t&%s%dlen,'
                     % (dd, p, q, p, q))
    l.append('};')
    if opts["hdr"]:
        l.append('')
        l.append('/* magic, nqid, nbytes, soma; validado por rootsel.c */')
        l.append('%s const ulong %shdr[4] = {0x%x, %d, %d, 0x%x};'
                 % (attr, p, MAGIC, N, total, csum))
    open(opts["out"], 'w').write('\n'.join(l) + '\n')
    hout = os.path.splitext(opts["out"])[0] + '.h'
    write_h(hout, p, N)
    print('mkroot: %s -> %s (%d qids, %d arquivos, %d bytes, soma 0x%08x)'
          % (src, opts["out"], N, len(data), total, csum))
    print('mkroot: %s (%sNQID %d)' % (hout, p.upper(), N))


# ---------------------------------------------------------------- modo 2
def image(src, opts):
    p = opts["prefix"]
    sec = opts["section"]
    name, dotdot, isdir, data, children, order, N = walk_tree(src, opts["exclude"])
    check_names(N, name)
    pos = {q: i for i, q in enumerate(order)}
    total = sum(len(v) for v in data.values())

    # The devroot tables go in the image too, at the start of the data
    # area (so the data sum covers them): one TABREC-byte record per qid,
    # in qid order.  The kernel builds roottab[]/rootdata[] from them at
    # boot (rootsel.c) instead of carrying ~80 bytes of DRAM per qid.
    blob = bytearray(HDRSIZE)
    taboff = len(blob)
    tabsize = N * TABREC
    blob += bytes(tabsize)
    off = {}
    for q in order:
        if q not in data:
            continue
        while len(blob) & 15:
            blob.append(0)
        off[q] = len(blob)
        blob += data[q]
    while len(blob) & 15:
        blob.append(0)
    for i, q in enumerate(order):
        d = isdir[q]
        struct.pack_into(FTAB, blob, taboff + i*TABREC,
                         name[q].encode(),
                         1 if d else 0,
                         len(data[q]) if q in data else 0,
                         off.get(q, 0),
                         pos[children[q][0]] if (d and children[q]) else 0,
                         len(children[q]) if d else 0,
                         pos[dotdot[q]])
    datasize = len(blob) - HDRSIZE
    csum = 0
    for b in blob[HDRSIZE:]:
        csum = (csum * SUM_MUL + b) & 0xFFFFFFFF
    struct.pack_into(FHDR, blob, 0, MAGIC, FMT_VERSION, N, len(data),
                     total, csum, HDRSIZE, len(blob), datasize,
                     taboff, tabsize)
    if opts["max"] is not None and len(blob) > opts["max"]:
        raise SystemExit("mkroot: %s tem %d bytes, a particao rootfs tem %d"
                         % (opts["image"], len(blob), opts["max"]))
    open(opts["image"], "wb").write(blob)

    # ---- saida .c: tabelas (sem bytes) --------------------------------
    attr = '__attribute__((section("%s")))' % sec
    l = common_header(src, p, sec, N, len(data), total)
    l.append('/* as tabelas e os bytes do FS da particao ficam em %s */'
             % os.path.basename(opts["image"]))
    l.append('/* magic, nqid, nbytes, soma (area de dados); rootsel.c confere */')
    l.append('%s ulong %shdr[4] = {0x%x, %d, %d, 0x%x};'
             % (attr, p, MAGIC, N, total, csum))
    open(opts["c"], 'w').write('\n'.join(l) + '\n')
    hout = os.path.splitext(opts["c"])[0] + '.h'
    write_h(hout, p, N)

    # ---- autoconferencia: le' a imagem de volta ----------------------
    d = open(opts["image"], "rb").read()
    if len(d) != len(blob):
        raise SystemExit("mkroot: imagem com tamanho errado")
    magic, ver, nq, nf, nb, s, doff, isz, dsz, toff, tsz = struct.unpack_from(FHDR, d, 0)
    if (magic, ver, nq, nf, nb, s, doff, isz, dsz, toff, tsz) != \
       (MAGIC, FMT_VERSION, N, len(data), total, csum, HDRSIZE, len(blob), datasize,
        taboff, tabsize):
        raise SystemExit("mkroot: cabecalho da imagem nao confere")
    for q, o in off.items():
        if o < doff or o + len(data[q]) > isz:
            raise SystemExit("mkroot: arquivo %r fora da imagem" % name[q])
    c = 0
    for b in d[doff:doff + dsz]:
        c = (c * SUM_MUL + b) & 0xFFFFFFFF
    if c != csum:
        raise SystemExit("mkroot: soma da imagem nao confere")

    print('mkroot: imagem %s (%d qids, %d arquivos, %d bytes de dados, '
          'imagem %d B, soma 0x%08x)'
          % (opts["image"], N, len(data), datasize, len(blob), csum))
    print('mkroot: tabelas %s (%d qids; %sNQID %d)' % (opts["c"], N, p.upper(), N))
    print('mkroot: %s' % hout)


def main():
    src, opts = parse_args(sys.argv)
    if opts["image"]:
        image(src, opts)
    else:
        embedded(src, opts)


if __name__ == "__main__":
    main()
