#!/usr/bin/env python3
"""Sum the JITPROF=1 lines of a console log (jitsz/jitop, comp-xtensa.c).

    python3 scripts/jitprof.py log [module ...]

Prints, per opcode, how many Dis instructions and how many bytes of Xtensa
code (plus 4-byte literals) they took, the biggest first; with module
names, only those modules count."""
import re, sys, os

root = os.path.dirname(os.path.abspath(__file__)) + "/.."
names = []
src = open(root + "/inferno-os/include/isa.h").read()
body = src[src.index("INOP"):]
body = body[:body.index("MAXDIS")]
for w in re.findall(r"\b(I[A-Z0-9]+)\b", body):
    names.append(w[1:].lower())

log = open(sys.argv[1], errors="replace").read().splitlines()
only = set(sys.argv[2:])
mods = {}
ops = {}
for l in log:
    f = l.split()
    if len(f) == 5 and f[0] == "jitsz":
        if only and f[1] not in only:
            continue
        mods[f[1]] = (int(f[2]), int(f[3]), int(f[4]))
    elif len(f) == 6 and f[0] == "jitop":
        if only and f[1] not in only:
            continue
        o = int(f[2])
        n, b, li = ops.get(o, (0, 0, 0))
        ops[o] = (n + int(f[3]), b + int(f[4]), li + int(f[5]))

ninst = sum(v[0] for v in ops.values())
code = sum(v[1] for v in ops.values())
lits = sum(v[2] for v in ops.values())
tot = sum(m[0] + 4 * m[1] + 4 for m in mods.values())
mac = sum(m[0] - m[2] for m in mods.values())
print("%d modules, %d Dis instructions" % (len(mods), ninst))
print("total %d bytes: code %d (%.1f/inst), literals %d (%.1f/inst), macros %d" %
      (tot, code, code / ninst, 4 * lits, 4.0 * lits / ninst, mac))
print("%-10s %8s %6s %9s %6s %7s %6s" % ("op", "count", "%n", "bytes", "%b", "b/inst", "lit"))
for o, (n, b, li) in sorted(ops.items(), key=lambda x: -(x[1][1] + 4 * x[1][2]))[:40]:
    nm = names[o] if o < len(names) else str(o)
    print("%-10s %8d %5.1f%% %9d %5.1f%% %7.1f %6d" %
          (nm, n, 100.0 * n / ninst, b + 4 * li, 100.0 * (b + 4 * li) / tot, (b + 4.0 * li) / n, li))
