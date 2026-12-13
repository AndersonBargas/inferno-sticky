#!/usr/bin/env python3
"""Resume as linhas 'epd: r#N ...' de um log do Inferno/Sticky.

    python3 scripts/epdstats.py out/boot-*.log

Cada refresh do epd.c (round 63, docs/port-plan.md §61) imprime tres
linhas com as fases: rajada de desenho (draw), silencio (quiet), init
(reset/SW/fills), as duas passadas de plano (build/send), o update e o
waveform do vidro (wave).  Este script poe tudo numa tabela em ms e soma
no fim: e' o que separa "culpa do bit-bang" de "culpa do vidro" (wave) e
de "culpa do wm desenhando" (draw).
"""
import re, sys

num = r'(\d+)'
line1 = re.compile(r'epd: r#(\d+) gen=(\d+) dirty=(\d+)\+(\d+) \[(-?\d+) (-?\d+) (-?\d+) (-?\d+)\] draw=(\d+)us wait=(\d+)us quiet=(\d+)us it=(\d+) gap=(\d+)us(?: gmax=(\d+)us g150=(\d+) g400=(\d+) blast=(\d+)us)?')
line2 = re.compile(r'epd: r#(\d+) hash=(\d+)us init=(\d+)us\(rst=(\d+)us sw=(\d+)us f1=(\d+)us f2=(\d+)us\) p0=(\d+)us\(b=(\d+)us s=(\d+)us\) p1=(\d+)us\(b=(\d+)us s=(\d+)us\) upd=(\d+)us rise=(\d+) wave=(\d+)us total=(\d+)us lev=([\d/]+)')
line3 = re.compile(r'epd: r#(\d+) hi=([0-9a-f]+) lo=([0-9a-f]+)(.*)')

def ms(us): return us/1000.0

def main(path):
    L = open(path, errors='replace').read().splitlines()
    ref = {}
    for l in L:
        m = line1.search(l)
        if m:
            r = int(m.group(1)); ref.setdefault(r, {})['a'] = m.groups()
        m = line2.search(l)
        if m:
            r = int(m.group(1)); ref.setdefault(r, {})['b'] = m.groups()
        m = line3.search(l)
        if m:
            r = int(m.group(1)); ref.setdefault(r, {})['c'] = m.groups()
    print(f"{'r#':>3} {'dirty':>5} {'draw':>8} {'wait':>7} {'quiet':>8} {'init':>7} {'rst':>6} {'f1':>6} {'f2':>6} "
          f"{'p0b':>7} {'p0s':>8} {'p1b':>7} {'p1s':>8} {'rise':>5} {'wave':>8} {'total':>8} {'gap':>8} {'gmax':>7} {'blast':>7}  extra")
    tot = {}
    for r in sorted(ref):
        a = ref[r].get('a'); b = ref[r].get('b'); c = ref[r].get('c')
        if not b: continue
        dirty = int(a[2]) + int(a[3]) if a else 0
        draw = int(a[8]) if a else 0
        wait = int(a[9]) if a else 0
        quiet = int(a[10]) if a else 0
        gap = int(a[12]) if a else 0
        gmax = int(a[13]) if a and a[13] else 0
        blast = int(a[16]) if a and len(a) > 16 and a[16] else 0
        init = int(b[2]); rst = int(b[3]); sw = int(b[4]); f1 = int(b[5]); f2 = int(b[6])
        p0 = int(b[7]); p0b = int(b[8]); p0s = int(b[9])
        p1 = int(b[10]); p1b = int(b[11]); p1s = int(b[12])
        rise = int(b[14]); wave = int(b[15]); total = int(b[16]); lev = b[17]
        extra = (c[3].strip() if c else '')
        for k, v in (('total', total), ('wave', wave), ('init', init), ('planes', p0+p1),
                     ('send', p0s+p1s), ('build', p0b+p1b), ('quiet', quiet), ('draw', draw),
                     ('wait', wait)):
            tot[k] = tot.get(k, 0) + v
        print(f"{r:>3} {dirty:>5} {ms(draw):8.1f} {ms(wait):7.1f} {ms(quiet):8.1f} {ms(init):7.1f} {ms(rst):6.1f} "
              f"{ms(f1):6.1f} {ms(f2):6.1f} {ms(p0b):7.1f} {ms(p0s):8.1f} {ms(p1b):7.1f} {ms(p1s):8.1f} "
              f"{rise/1000:5.1f} {ms(wave):8.1f} {ms(total):8.1f} {ms(gap):8.1f} {ms(gmax):7.1f} {ms(blast):7.1f}  {extra}")
    if tot:
        n = len([r for r in ref if 'b' in ref[r]])
        print(f"\n{n} refreshes.  soma(ms): total={ms(tot['total']):.1f} wave={ms(tot['wave']):.1f} "
              f"init={ms(tot['init']):.1f} planes={ms(tot['planes']):.1f} "
              f"(send={ms(tot['send']):.1f} build={ms(tot['build']):.1f}) quiet={ms(tot['quiet']):.1f} draw={ms(tot['draw']):.1f}")
        print(f"  media por refresh: total={ms(tot['total'])/n:.0f}ms wave={ms(tot['wave'])/n:.0f}ms "
              f"send={ms(tot['send'])/n:.0f}ms init={ms(tot['init'])/n:.0f}ms")

if __name__ == '__main__':
    for p in sys.argv[1:]:
        print("==", p)
        main(p)
