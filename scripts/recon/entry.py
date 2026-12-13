#!/usr/bin/env python3
"""entry.py -- o que cada ponto de entrada do blob toca.

Para uma lista de simbolos, localiza o membro do .a que os define,
desassembla SO' a secao da funcao e reporta:
  - tamanho (instrucoes / bytes)
  - chamadas diretas (alvos de relocacao que nao sao a propria funcao)
  - slots da vtable wifi_osi_funcs_t usados (por nome, via slots.py)
  - tasks/filas/timers/ISR: derivados dos slots e de nomes de chamada

Uso: entry.py --toolchain PREFIX --archive lib.a --funcs a,b [--slots FILE]
"""
import argparse, os, re, subprocess, sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import importlib.util
spec = importlib.util.spec_from_file_location("slotsmod", os.path.join(os.path.dirname(os.path.abspath(__file__)), "slots.py"))
slotsmod = importlib.util.module_from_spec(spec)
try:
    spec.loader.exec_module(slotsmod)
except SystemExit:
    pass

SLOTNAMES = []

def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace").stdout

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--toolchain", required=True)
    ap.add_argument("--archive", required=True)
    ap.add_argument("--funcs", required=True)
    ap.add_argument("--header", default=None)
    ap.add_argument("--work", default="/tmp/recon-entry")
    a = ap.parse_args()
    tc = a.toolchain
    nm, ar, od = tc + "-nm", tc + "-ar", tc + "-objdump"
    os.makedirs(a.work, exist_ok=True)
    global SLOTNAMES
    hdr = a.header or "esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h"
    SLOTNAMES = slotsmod.slots(hdr)

    defs = {}
    for line in run([nm, "--defined-only", a.archive]).splitlines():
        p = line.split()
        if len(p) == 3 and p[1] in "TtWw":
            defs.setdefault(p[2], p[0])

    for fn in a.funcs.split(","):
        if fn not in defs:
            print("### %s: NAO definido em %s" % (fn, os.path.basename(a.archive)))
            continue
        # localiza o membro
        member = None
        pat = re.compile(r"^.*?\.a:(.*?\.o):[0-9a-f]+\s+[TtWw]\s+(\S+)$")
        for line in run([nm, "-A", "--defined-only", a.archive]).splitlines():
            m = pat.match(line)
            if m and m.group(2) == fn:
                member = m.group(1)
                break
        if member is None:
            print("### %s: membro nao encontrado" % fn)
            continue
        objp = os.path.join(a.work, member)
        if not os.path.exists(objp):
            data = subprocess.run([ar, "p", a.archive, member], capture_output=True).stdout
            open(objp, "wb").write(data)
        dis = run([od, "-dr", "-j", ".text." + fn, objp])
        body = dis.splitlines()
        ins = [l for l in body if re.match(r"^\s+[0-9a-f]+:", l)]
        # alvos de relocacao da secao
        callees = Counter()
        for m in re.finditer(r"R_XTENSA_(?:SLOT0_OP|ASM_EXPAND)\s+([A-Za-z_.$][\w.$]*)", dis):
            t = m.group(1)
            if t.startswith(".text."):
                continue
            t = t.split("+")[0]
            if t in (".rodata",) or t.startswith(".rodata") or t.startswith(".bss") or t.startswith(".literal"):
                continue
            callees[t] += 1
        # slots: mesma tecnica do vtable.py, restrita a secao
        lit = set(int(m.group(1), 16) for m in re.finditer(r"^\s*([0-9a-f]+):\s+R_XTENSA_32\s+g_osi_funcs_p\s*$", dis, re.M))
        regs, slots = {}, []
        for line in body:
            m = re.match(r"^\s*([0-9a-f]+):\s+[0-9a-f ]+\s+(\S+)\s*(.*)$", line)
            if not m:
                continue
            insn, ops = m.group(2), m.group(3)
            if insn.startswith("l32r"):
                r = re.match(r"(a\d+),\s*(?:0x)?([0-9a-f]+)", ops)
                if r:
                    regs[r.group(1)] = "osi" if int(r.group(2), 16) in lit else None
                continue
            lm = re.match(r"(a\d+),\s*(a\d+),\s*(0x[0-9a-f]+|\d+)", ops)
            if lm and insn in ("l32i", "l32i.n"):
                d, s, off = lm.group(1), lm.group(2), int(lm.group(3), 0)
                if regs.get(s) == "osi" and off == 0:
                    regs[d] = "deref"
                elif regs.get(s) == "deref" and off % 4 == 0 and 0 < off <= 4 * len(SLOTNAMES):
                    regs[d] = ("slot", off // 4)
                else:
                    regs[d] = None
                continue
            cm = re.match(r"(a\d+)", ops)
            if insn.startswith("callx") and cm and isinstance(regs.get(cm.group(1)), tuple):
                slots.append(SLOTNAMES[regs[cm.group(1)][1]])
                regs = {}
                continue
            if insn.startswith("call"):
                for r in ("a10", "a11", "a12", "a13", "a14", "a15", "a0"):
                    regs[r] = None
                continue
            wm = re.match(r"(a\d+),", ops)
            if wm:
                regs[wm.group(1)] = None
        print("### %s  (%s, membro %s)" % (fn, os.path.basename(a.archive), member))
        print("    instrucoes: %d   slots: %d   chamadas diretas: %d" %
              (len(ins), len(slots), sum(callees.values())))
        if slots:
            print("    vtable: " + ", ".join("%s%s" % (n, ("x%d" % c) if c > 1 else "")
                                             for n, c in Counter(slots).most_common()))
        if callees:
            print("    chama: " + ", ".join("%s%s" % (n, ("x%d" % c) if c > 1 else "")
                                            for n, c in callees.most_common(18)))
        print()

if __name__ == "__main__":
    main()
