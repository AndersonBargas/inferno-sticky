#!/usr/bin/env python3
"""Diff two WiFi register dumps (docs/wifi-oracle.md).

  scripts/regdiff.py oracle.log pre-start inferno.log pre-start

Each log has lines "REG <tag> <addr> <w0> <w1> <w2> <w3>" (the ESP-IDF
oracle in tools/wifi-oracle and the Inferno shim print the same windows).
Prints every word that differs, with the bits set only on each side.
"""
import re, sys

def load(path, tag):
    regs = {}
    for line in open(path, encoding='latin1'):
        x = re.search(r'REGX (\S+)((?: [0-9a-fA-F]{8}=[0-9a-fA-F]{8})+)', line)
        if x:
            if x.group(1) == tag:
                for kv in x.group(2).split():
                    k, v = kv.split('=')
                    regs[int(k, 16)] = int(v, 16)
            continue
        m = re.search(r'REG (\S+) ([0-9a-fA-F]{8})((?: [0-9a-fA-F]{8}){4})', line)
        if not m or m.group(1) != tag:
            continue
        a = int(m.group(2), 16)
        for i, w in enumerate(m.group(3).split()):
            regs[a + 4*i] = int(w, 16)
    return regs

if len(sys.argv) != 5:
    sys.exit(__doc__)
a = load(sys.argv[1], sys.argv[2])
b = load(sys.argv[3], sys.argv[4])
if not a or not b:
    sys.exit('no REG lines for one of the tags (%d / %d words)' % (len(a), len(b)))
print('%-10s %-10s %-10s %-10s %-10s' % ('addr', 'A', 'B', 'only A', 'only B'))
n = 0
for addr in sorted(set(a) | set(b)):
    x, y = a.get(addr), b.get(addr)
    if x == y:
        continue
    n += 1
    if x is None or y is None:
        print('%08x   %-10s %-10s' % (addr, '-' if x is None else '%08x' % x, '-' if y is None else '%08x' % y))
        continue
    print('%08x   %08x   %08x   %08x   %08x' % (addr, x, y, x & ~y, y & ~x))
print('%d words differ' % n)
