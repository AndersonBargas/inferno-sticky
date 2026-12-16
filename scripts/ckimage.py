#!/usr/bin/env python3
"""Confere uma imagem de app do ESP32-S3 contra as regras do bootloader da IDF.

    python3 scripts/ckimage.py kernel.bin [kernel.elf]
        [--part partitions.bin] [--fs rootfs.img]

Sem o ELF, valida so' a imagem.  Com o ELF, confere tambem que o entry do
header e' o entry do ELF, que e' o primeiro byte do segmento IROM, e que os
bytes do segmento batem com a secao `.irom` do ELF.

Com --part, le' a tabela de particoes gerada pelo hostbuild/genparts.py:
confere o MD5 da tabela, imprime-a, usa o offset real da primeira particao
de app (`ota_0', ou `factory' numa tabela antiga) nas checagens de
congruencia de 64 KB e confere que a imagem do app cabe nela (3 MB por slot
agora; ver docs/ota.md).

Com --fs, valida a imagem do root FS ('RFS1') que vai para a particao
`rootfs': magic/versao, tamanho, e a soma dos bytes da area de dados -- a
mesma que o kernel confere no boot (os/esp32s3/rootsel.c).  A particao e'
a `rootfs0' (tabela A/B) ou a `rootfs' (tabela antiga).

As regras vem de components/bootloader_support/src/esp_image_format.c e
bootloader_utility.c:

  * magic 0xE9 e chip id do ESP32-S3;
  * segmento 0 no DROM com esp_app_desc_t (magic 0xABCD5432, >= 256 bytes);
  * no maximo um segmento DROM e um IROM (o bootloader so' mapeia o primeiro
    de cada);
  * para cada segmento mapeado, (0x10000 + offset_no_arquivo) % 64K tem que
    ser igual a load_addr % 64K;
  * o entry tem que cair dentro do segmento IROM;
  * checksum XOR (init 0xEF) e SHA-256, se presentes.

Sai com codigo 1 e uma mensagem clara em caso de violacao.
"""

import hashlib
import struct
import sys

IMAGE_MAGIC = 0xE9
SEG_HDR_LEN = 8
IMG_HDR_LEN = 24
APP_DESC_MAGIC = 0xABCD5432
APP_DESC_MIN = 256
ESP32S3_CHIP_ID = 9
PART_OFFSET = 0x10000          # default: 1a particao de app do partitions.csv
APP_MAX = 0x300000             # `ota_0' (3 MB, ver partitions.csv)
FS_MAGIC = 0x52465331          # 'RFS1'
FS_VERSION = 2
FS_HDRSIZE = 64
MMU_PAGE = 0x10000
CHECKSUM_MAGIC = 0xEF

DROM_LOW, DROM_HIGH = 0x3C000000, 0x3C800000
IROM_LOW, IROM_HIGH = 0x42000000, 0x44000000

errors = []


def err(msg):
    errors.append(msg)
    print("ERRO: " + msg)


def load_elf_sections(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 1:
        raise SystemExit("ckimage: %s nao e' um ELF32 little-endian" % path)
    e_entry = struct.unpack_from("<I", d, 0x18)[0]
    e_shoff = struct.unpack_from("<I", d, 0x20)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    sh = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        name, typ, flags, addr, offset, size = struct.unpack_from("<IIIIII", d, off)
        sh.append({"name_off": name, "addr": addr, "offset": offset, "size": size})
    strtab = sh[e_shstrndx]
    base = strtab["offset"]
    for s in sh:
        end = d.index(b"\0", base + s["name_off"])
        s["name"] = d[base + s["name_off"]:end].decode()
    return e_entry, {s["name"]: s for s in sh}, d


def in_range(addr, lo, hi):
    return lo <= addr < hi


def mapped(addr):
    return in_range(addr, DROM_LOW, DROM_HIGH) or in_range(addr, IROM_LOW, IROM_HIGH)



def parse_parttable(path):
    """Le' a tabela binaria da IDF e confere o MD5.  Devolve [(nome, ...)]."""
    d = open(path, "rb").read()
    parts = []
    for o in range(0, len(d) - 31, 32):
        e = d[o:o + 32]
        if e[0] == 0xFF and e[1] == 0xFF:
            break
        if e[0:2] == b"\xeb\xeb":
            if e[16:] != hashlib.md5(d[:o]).digest():
                err("tabela de particoes: MD5 nao confere")
            break
        if e[0:2] != b"\xaa\x50":
            err("tabela de particoes: magic %02x%02x em %#x"
                % (e[0], e[1], o))
            break
        off, size = struct.unpack_from("<II", e, 4)
        name = e[12:28].split(b"\0")[0].decode("latin-1")
        parts.append({"type": e[2], "subtype": e[3], "offset": off,
                      "size": size, "name": name})
    return parts


def check_fs(path, part_size=None):
    """Valida a imagem do root FS (cabecalho RFS1 + soma da area de dados)."""
    d = open(path, "rb").read()
    if len(d) < FS_HDRSIZE:
        err("root FS: imagem curta demais")
        return
    (magic, ver, nqid, nfiles, nbytes, csum, dataoff, imgsize,
     datasize) = struct.unpack_from("<9I", d, 0)
    print("root FS %s: %d bytes, magic %#x, %d qids, %d arquivos, "
          "%d bytes de dados" % (path, len(d), magic, nqid, nfiles, nbytes))
    if magic != FS_MAGIC:
        err("root FS: magic %#x != %#x ('RFS1')" % (magic, FS_MAGIC))
    if ver != FS_VERSION:
        err("root FS: versao %d != %d" % (ver, FS_VERSION))
    if dataoff != FS_HDRSIZE:
        err("root FS: dataoff %#x != %#x" % (dataoff, FS_HDRSIZE))
    if datasize == 0 or dataoff + datasize != imgsize or imgsize != len(d):
        err("root FS: geometria inconsistente (dataoff=%#x datasize=%#x "
            "imgsize=%#x arquivo=%#x)" % (dataoff, datasize, imgsize, len(d)))
    if part_size is not None and imgsize > part_size:
        err("root FS: imagem (%#x) nao cabe na particao (%#x)"
            % (imgsize, part_size))
    s = 0
    for b in d[dataoff:dataoff + datasize]:
        s = (s * 31 + b) & 0xFFFFFFFF
    if s != csum:
        err("root FS: soma %#010x != cabecalho %#010x" % (s, csum))
    else:
        print("  soma %#010x ok (%d bytes de dados)" % (csum, datasize))

def main():
    argv = sys.argv[1:]
    part_path = None
    fs_path = None
    pos = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--part":
            i += 1
            part_path = argv[i]
        elif a == "--fs":
            i += 1
            fs_path = argv[i]
        elif a.startswith("--"):
            raise SystemExit("ckimage: opcao desconhecida: %s" % a)
        else:
            pos.append(a)
        i += 1
    if not pos:
        raise SystemExit(__doc__)
    path = pos[0]
    elf_path = pos[1] if len(pos) > 1 else None
    d = open(path, "rb").read()

    global PART_OFFSET, APP_MAX
    app_part = None
    fs_part = None
    if part_path:
        parts = parse_parttable(part_path)
        print("tabela %s: %d particoes" % (part_path, len(parts)))
        for p in parts:
            print("  %-10s type=%d sub=%#04x off=%#010x size=%#010x"
                  % (p["name"], p["type"], p["subtype"], p["offset"], p["size"]))
        for p in parts:
            if p["type"] == 0 and app_part is None:
                app_part = p
            # one-slot table: `rootfs'; A/B table (OTA): `rootfs0' goes
            # with the first app partition (`ota_0')
            if p["name"] in ("rootfs", "rootfs0") and fs_part is None:
                fs_part = p
        if app_part is None:
            err("tabela sem particao de app (type 0)")
        else:
            PART_OFFSET = app_part["offset"]
            APP_MAX = app_part["size"]

    if len(d) < IMG_HDR_LEN:
        raise SystemExit("ckimage: imagem curta demais")
    if d[0] != IMAGE_MAGIC:
        err("magic 0x%02x != 0xE9" % d[0])

    segs = d[1]
    entry = struct.unpack_from("<I", d, 4)[0]
    chip_id = struct.unpack_from("<H", d, 12)[0]
    hash_appended = d[23]

    print("imagem %s: %d bytes, %d segmentos, entry %#010x, chip_id %d, hash %d"
          % (path, len(d), segs, entry, chip_id, hash_appended))
    if chip_id != ESP32S3_CHIP_ID:
        err("chip_id %d != %d (ESP32-S3)" % (chip_id, ESP32S3_CHIP_ID))
    if len(d) > APP_MAX:
        err("imagem com %d bytes nao cabe na particao de app (%d bytes)"
            % (len(d), APP_MAX))

    off = IMG_HDR_LEN
    seg_list = []
    for i in range(segs):
        if off + SEG_HDR_LEN > len(d):
            err("segmento %d: header fora do arquivo" % i)
            break
        load, length = struct.unpack_from("<II", d, off)
        data_off = off + SEG_HDR_LEN
        if data_off + length > len(d):
            err("segmento %d: dados fora do arquivo (%#x+%#x)" % (i, data_off, length))
            break
        seg_list.append({"load": load, "len": length, "file": data_off,
                         "data": d[data_off:data_off + length]})
        off = data_off + length

    # ---- segment 0: DROM with the app_desc -----------------------------
    if not seg_list:
        err("nenhum segmento")
    else:
        s0 = seg_list[0]
        if not in_range(s0["load"], DROM_LOW, DROM_HIGH):
            err("segmento 0 load %#x nao esta' no DROM" % s0["load"])
        if s0["len"] < APP_DESC_MIN:
            err("segmento 0 tem %#x bytes; o app_desc exige >= %#x"
                % (s0["len"], APP_DESC_MIN))
        magic = struct.unpack_from("<I", s0["data"], 0)[0]
        if magic != APP_DESC_MAGIC:
            err("segmento 0 nao comeca com o magic do app_desc (%#x != %#x)"
                % (magic, APP_DESC_MAGIC))
        mmu_byte = s0["data"][176] if len(s0["data"]) > 176 else 0
        print("  seg0 DROM load=%#010x len=%#06x app_desc=%#010x mmu_page_size_byte=%d"
              % (s0["load"], s0["len"], magic, mmu_byte))

    # ---- one DROM and one IROM, page alignment -------------------------
    droms = [s for s in seg_list if in_range(s["load"], DROM_LOW, DROM_HIGH)]
    iroms = [s for s in seg_list if in_range(s["load"], IROM_LOW, IROM_HIGH)]
    if len(droms) > 1:
        err("%d segmentos DROM; o bootloader so' mapeia o primeiro" % len(droms))
    if len(iroms) > 1:
        err("%d segmentos IROM; o bootloader so' mapeia o primeiro" % len(iroms))
    if not iroms:
        err("nenhum segmento IROM: o kernel nao tem codigo mapeado no flash")

    for i, s in enumerate(seg_list):
        if not mapped(s["load"]):
            print("  seg%d RAM  load=%#010x len=%#06x file=%#07x"
                  % (i, s["load"], s["len"], s["file"]))
            continue
        flash = PART_OFFSET + s["file"]
        print("  seg%d MAP  load=%#010x len=%#06x file=%#07x flash=%#07x"
              % (i, s["load"], s["len"], s["file"], flash))
        if flash % MMU_PAGE != s["load"] % MMU_PAGE:
            err("segmento %d: flash %#x %% 64K = %#x != load %#x %% 64K = %#x"
                % (i, flash, flash % MMU_PAGE, s["load"], s["load"] % MMU_PAGE))

    # ---- entry inside a loaded segment --------------------------------
    seg = None
    for s in seg_list:
        if s["load"] <= entry < s["load"] + s["len"]:
            seg = s
            break
    if seg is None:
        err("entry %#x nao cai em nenhum segmento carregado" % entry)
    else:
        print("  entry %#x dentro do segmento load=%#010x (+%#x)"
              % (entry, seg["load"], entry - seg["load"]))
    # On the ESP32-S3 the entry must be in IRAM (the bootloader does not set up
    # the instruction cache; the first fetch from 0x42000020 returns zero).
    if seg is not None and iroms and seg is iroms[0]:
        err("entry %#x esta' no IROM: no S3 o app tem que comecar na IRAM "
            "(ver .iram.text no linker.ld e docs/port-plan.md §46)" % entry)
    if seg is not None and iroms and seg is iroms[0] and entry == seg["load"]:
        first = seg["data"][0]
        if first & 0xF != 0x6:
            err("entry no inicio do segmento IROM, mas o 1o byte nao e' um "
                "`j` (op0=6): 0x%02x" % first)

    # ---- checksum and digest ------------------------------------------
    # esptool's align_file_position(size=16) advances (16-1)-(pos%16) bytes,
    # that is: the checksum ALWAYS goes in the last byte of the next 16-byte
    # block (if the end of the segments is already aligned, a whole padding
    # block is inserted).  The SHA-256 starts right after it, aligned to 16.
    cks_pos = (off // 16 + 1) * 16 - 1
    sha_off = cks_pos + 1
    if cks_pos < 0 or sha_off > len(d):
        err("checksum/digest fora do arquivo")
    else:
        cks = 0xEF
        for s in seg_list:
            for b in s["data"]:
                cks ^= b
        if d[cks_pos] != cks:
            err("checksum 0x%02x em %#x != calculado 0x%02x"
                % (d[cks_pos], cks_pos, cks))
        else:
            print("  checksum 0x%02x ok (byte %#x)" % (cks, cks_pos))
        if hash_appended:
            if sha_off + 32 > len(d):
                err("SHA-256 fora do arquivo")
            elif hashlib.sha256(d[:sha_off]).digest() != d[sha_off:sha_off + 32]:
                err("SHA-256 nao confere")
            else:
                print("  sha256 ok (%#x..%#x)" % (sha_off, sha_off + 32))

    # ---- contra o ELF --------------------------------------------------
    if fs_path:
        if part_path and fs_part is None:
            err("tabela sem particao 'rootfs0' (ou 'rootfs')")
        check_fs(fs_path, fs_part["size"] if fs_part else None)

    if elf_path:
        e_entry, sections, ed = load_elf_sections(elf_path)
        if e_entry != entry:
            err("entry do ELF %#x != entry da imagem %#x" % (e_entry, entry))
        si = sections.get(".iram.text")
        if si is not None:
            seg_ir = None
            for s in seg_list:
                if s["load"] == si["addr"]:
                    seg_ir = s
                    break
            if seg_ir is None:
                err("ELF tem .iram.text em %#x mas a imagem nao tem segmento "
                    "com esse load" % si["addr"])
            else:
                elf_ir = ed[si["offset"]:si["offset"] + si["size"]]
                if elf_ir != seg_ir["data"][:si["size"]]:
                    err("conteudo do segmento IRAM difere de .iram.text do ELF")
                else:
                    print("  .iram.text do ELF (%#x bytes em %#x) == segmento IRAM"
                          % (si["size"], si["addr"]))
        s = sections.get(".irom")
        if s is None:
            err("ELF nao tem secao .irom")
        else:
            if s["addr"] != iroms[0]["load"]:
                err(".irom do ELF em %#x != load do segmento %#x"
                    % (s["addr"], iroms[0]["load"]))
            # elf2image rounds the segment up to 4 bytes
            if iroms[0]["len"] != (s["size"] + 3) & ~3:
                err(".irom do ELF tem %#x bytes; segmento tem %#x (esperado %#x)"
                    % (s["size"], iroms[0]["len"], (s["size"] + 3) & ~3))
            elf_data = ed[s["offset"]:s["offset"] + s["size"]]
            if elf_data != iroms[0]["data"][:s["size"]]:
                err("conteudo do segmento IROM difere da secao .irom do ELF")
            else:
                print("  .irom do ELF (%#x bytes em %#x) == segmento IROM"
                      % (s["size"], s["addr"]))
        print("  ELF entry=%#x" % e_entry)

    if errors:
        print("\n%d problema(s) -- imagem NAO deve ser gravada" % len(errors))
        return 1
    print("\nOK: imagem compativel com o bootloader da IDF")
    return 0


if __name__ == "__main__":
    sys.exit(main())
