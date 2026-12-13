#!/usr/bin/env python3
"""linkgraph.py -- simula o "pull" do linker de arquivos .a do IDF.

Dado um conjunto de .a e um conjunto de simbolos de entrada, resolve quais
membros do arquivo o linker realmente puxa (BFS sobre definicoes/undefined),
e reporta:
  - membros puxados por biblioteca e bytes por secao (.text/.rodata/.data/.bss)
  - o conjunto exato de simbolos externos que sobram (a superficie do shim)
  - simbolos que a ROM do S3 ja' fornece

Uso:
  linkgraph.py --out DIR [--rom-syms FILE] --libs a.a,b.a --roots sym1,sym2
"""
import argparse, os, subprocess, sys, json
from collections import defaultdict, deque

def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, check=False,
                          errors="replace").stdout

def run_bytes(cmd, cwd=None):
    return subprocess.run(cmd, capture_output=True, check=False, cwd=cwd).stdout

def nm_defs(obj, nm):
    out = run([nm, "--defined-only", obj])
    d = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 3 and p[1] in "TtWwDdBbRrVvGgSsCc":
            name, typ, val = p[2], p[1], int(p[0], 16)
            # prefere definicao forte sobre fraca
            if name not in d or (d[name][0] in "WwVv" and typ not in "WwVv"):
                d[name] = (typ, val)
    return d

def nm_undef(obj, nm):
    out = run([nm, "-u", obj])
    names = set()
    for line in out.splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "U":
            names.add(p[1])
    return names

def obj_sizes(obj, size):
    out = run([size, "-A", obj])
    tot = defaultdict(int)
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 2 and p[0].startswith("."):
            sec = p[0]
            try: n = int(p[1])
            except ValueError: continue
            if sec.startswith(".text") or sec.startswith(".literal"): tot[".text"] += n
            elif sec.startswith(".rodata"): tot[".rodata"] += n
            elif sec.startswith(".data"): tot[".data"] += n
            elif sec.startswith(".bss"): tot[".bss"] += n
            else: tot[".outro"] += n
    tot["objsize"] = os.path.getsize(obj)
    return tot

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--libs", required=True)
    ap.add_argument("--roots", required=True)
    ap.add_argument("--rom-syms", default=None)
    ap.add_argument("--out", required=True)
    ap.add_argument("--work", default="/tmp/linkgraph-objs")
    ap.add_argument("--toolchain", required=True, help="prefixo, ex. .../bin/xtensa-esp-elf")
    a = ap.parse_args()

    tc = a.toolchain
    nm, ar, size = tc + "-nm", tc + "-ar", tc + "-size"
    libs = a.libs.split(",")
    roots = [s for s in a.roots.split(",") if s]
    rom = set(open(a.rom_syms).read().split()) if a.rom_syms else set()
    os.makedirs(a.work, exist_ok=True)

    # symbol -> [(lib, member, type, val)]
    providers = defaultdict(list)
    member_info = {}       # (lib, member) -> dict(defs, undefs, sizes)
    liborder = {lib: i for i, lib in enumerate(libs)}

    for lib in libs:
        members = [m for m in run([ar, "t", lib]).split() if m and not m.startswith("/")]
        libdir = os.path.join(a.work, os.path.basename(lib) + ".d")
        os.makedirs(libdir, exist_ok=True)
        for m in members:
            obj = os.path.join(libdir, m)
            data = run_bytes([ar, "p", lib, m])
            if not data:
                continue
            with open(obj, "wb") as f:
                f.write(data)
            defs = nm_defs(obj, nm)
            und = nm_undef(obj, nm)
            sz = obj_sizes(obj, size)
            member_info[(lib, m)] = dict(defs=defs, undefs=und, sizes=sz)
            for s, (t, v) in defs.items():
                providers[s].append((lib, m, t, v))

    pulled = []            # ordem de pull
    pulled_set = set()
    resolved = set(rom)    # a ROM vem antes dos .a (PROVIDE do rom.ld)
    external = set()       # sem provedor no conjunto
    q = deque((s, None) for s in roots)
    seen_need = set()
    while q:
        sym, origin = q.popleft()
        if sym in resolved or sym in seen_need:
            continue
        seen_need.add(sym)
        cands = providers.get(sym)
        if not cands:
            external.add(sym)
            continue
        # o linker pega o primeiro arquivo (ordem de linha) que define
        cands.sort(key=lambda c: (liborder[c[0]], c[1]))
        lib, mem, typ, val = cands[0]
        key = (lib, mem)
        if key in pulled_set:
            resolved.add(sym)
            continue
        pulled_set.add(key)
        pulled.append((lib, mem, sym))
        mi = member_info[key]
        resolved.add(sym)
        resolved.update(mi["defs"].keys())
        for u in mi["undefs"]:
            if u not in resolved:
                q.append((u, sym))

    # relatorio
    per_lib = defaultdict(lambda: defaultdict(int))
    for lib, mem, _ in pulled:
        s = member_info[(lib, mem)]["sizes"]
        for k, v in s.items():
            per_lib[lib][k] += v
        per_lib[lib]["membros"] += 1

    ext_rom = sorted(s for s in external if s in rom)
    ext_shim = sorted(s for s in external if s not in rom)

    lines = []
    def p(s=""):
        print(s)
        lines.append(s)

    p("### roots: " + " ".join(roots))
    p()
    p("membros puxados: %d de %d" % (len(pulled), len(member_info)))
    p("%-16s %8s %10s %10s %10s %10s" % ("lib", "membros", ".text", ".rodata", ".data", ".bss"))
    tot = defaultdict(int)
    for lib in libs:
        d = per_lib[lib]
        p("%-16s %8d %10d %10d %10d %10d" % (os.path.basename(lib), d["membros"],
          d[".text"], d[".rodata"], d[".data"], d[".bss"]))
        for k in d: tot[k] += d[k]
    p("%-16s %8d %10d %10d %10d %10d" % ("TOTAL", tot["membros"], tot[".text"],
      tot[".rodata"], tot[".data"], tot[".bss"]))
    p()
    p("externos sem provedor: %d  (ROM: %d, shim: %d)" % (len(external), len(ext_rom), len(ext_shim)))
    p()
    p("-- ROM --")
    p(" ".join(ext_rom))
    p()
    p("-- SHIM --")
    p(" ".join(ext_shim))
    p()
    p("-- membros puxados --")
    for lib, mem, why in pulled:
        p("  %-14s %-28s <- %s" % (os.path.basename(lib), mem, why))

    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, "linkgraph.txt"), "w").write("\n".join(lines) + "\n")
    json.dump(dict(pulled=[[l, m] for l, m, _ in pulled], external=ext_shim, rom=ext_rom,
                   sizes={k: dict(v) for k, v in per_lib.items()}),
              open(os.path.join(a.out, "linkgraph.json"), "w"), indent=1)
    return 0

if __name__ == "__main__":
    sys.exit(main())
