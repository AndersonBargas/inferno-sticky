#!/usr/bin/env python3
"""Parse the logs of one scripts/baseline.sh run into a stable metrics table.

    python3 scripts/baseline-metrics.py out/baseline/20261213-1930

Reads (whatever exists):

    build-info              key=value written by baseline.sh
    rep*/seq.log            boot + palm/cards 01..08 run (UART log)
    rep*/idle.log           idle run (only the beat lines matter)
    click.png               documented frame check
    bench-*.log             Dis benchmark image (bench + dispro lines)
    typing.log              TapTrace build (mesa: tecla ... lines)

Writes:

    metrics.tsv             metric, value, unit, n, min, max
    metrics-raw.tsv         one line per repetition, for the A/B diff

Prints the same table to stdout.  A missing block is simply skipped (the
`--no-bench`/`--no-typing` modes), never an error: the point is to have one
place that knows how to read every instrument.
"""

import glob
import os
import re
import statistics
import sys

# --------------------------------------------------------------------------
# small helpers

def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def nums(vals):
    return [v for v in vals if v is not None]


def stats(vals):
    vals = nums(vals)
    if not vals:
        return None
    return {
        "median": statistics.median(vals),
        "min": min(vals),
        "max": max(vals),
        "n": len(vals),
    }


class Metrics:
    def __init__(self):
        self.raw = {}   # name -> [(rep, value, unit)]

    def add(self, name, value, unit, rep=0):
        if value is None:
            return
        self.raw.setdefault(name, []).append((rep, value, unit))

    def table(self):
        out = []
        for name in self.raw:
            entries = self.raw[name]
            unit = entries[0][2]
            vals = [v for _, v, _ in entries]
            if all(isinstance(v, (int, float)) for v in vals):
                s = stats(vals)
                out.append((name, s["median"], unit, s["n"], s["min"], s["max"]))
            else:
                out.append((name, vals[-1], unit, len(vals), "", ""))
        return out


# --------------------------------------------------------------------------
# perf: boot marks (perf.c)

# Every boot mark is printed as name=VALUE(+DELTA); the final
# "| reset->app=125ms" of the same line has no (+...) and must not
# overwrite the `app' mark.
MARK = re.compile(r"([a-z][a-z0-9_]*)=(\d+)\(\+(\d+)\)")


def parse_perf(text):
    marks = {}
    for line in text.splitlines():
        if not line.startswith("perf: boot"):
            continue
        for name, absus, _delta in MARK.findall(line):
            marks[name] = int(absus)
    return marks


def boot_metrics(m, text, rep):
    marks = parse_perf(text)
    if not marks:
        return
    order = ["app", "psram", "mem", "clock", "rootfs", "proc", "epd0",
             "epd", "btn", "dis0", "ink1", "ref1", "late0"]

    def ms(name, key):
        if name in marks:
            m.add(key, marks[name] / 1000.0, "ms", rep)

    # The task's names: reset->app, app->psram, clock, rootfs, dis0, ink1,
    # ref1 (full refresh), late0.  Absolute is since chip reset; the deltas
    # are the stage costs.
    for name in order:
        if name not in marks:
            continue
        ms(name, "boot_%s_ms" % name)
        prev = order[order.index(name) - 1] if order.index(name) > 0 else None
        if prev and prev in marks:
            m.add("df_%s_%s_ms" % (prev, name),
                  (marks[name] - marks[prev]) / 1000.0, "ms", rep)
    if "app" in marks:
        m.add("boot_reset_app_ms", marks["app"] / 1000.0, "ms", rep)


# --------------------------------------------------------------------------
# Mesa taps and epd refresh lines

TAP = re.compile(
    r"mesa: toque tap #(\d+) tgt=(\d+) dedo=(\d+) hit=(\d+) handler=(\d+) "
    r"compose=(\d+) commit=(\d+) total=(\d+)ms")
EPD_SUM = re.compile(
    r"^epd: r#(\d+) gen=.*? part=(\d+) nchg=(\d+) off=")
EPD_TIME = re.compile(
    r"^epd: r#(\d+) hash=.*? upd=(\d+)us rise=(\d+) wave=(\d+)us "
    r"total=(\d+)us lev=(\d+)/(\d+)/(\d+)/(\d+)")
BEAT = re.compile(r"^beat: (\d+) ")


def parse_beats(text):
    beats = []
    for line in text.splitlines():
        if not BEAT.match(line):
            continue
        b = {"line": line}
        for key, rx in (
            ("seq", r"^beat: (\d+) "),
            ("ref", r" ref=(\d+)\("),
            ("draw", r" draw=(\d+) "),
            ("memkb", r" mem=(\d+)KB/"),
            ("blocks", r"KB/(\d+) "),
            ("dramkb", r" free=(\d+)/"),
            ("psramkb", r"/(\d+)KB "),
            ("procs", r" procs=(\d+)/"),
            ("nproc", r"/(\d+) vm="),
            ("vm", r" vm=(\d+)%"),
            ("gcidle", r" gc=(\d+)/"),
            ("gcsweeps", r"gc=\d+/(\d+)/"),
            ("gcepochs", r"gc=\d+/\d+/(\d+) "),
            ("idles", r" idle=(\d+)s"),
        ):
            mm = re.search(rx, line)
            b[key] = int(mm.group(1)) if mm else None
        beats.append(b)
    return beats


def tap_metrics(m, text, rep):
    taps = [tuple(map(int, t)) for t in TAP.findall(text)]
    if not taps:
        return
    fields = ["dedo", "hit", "handler", "compose", "commit", "total"]
    for i, name in enumerate(fields, start=2):
        vals = [t[i] for t in taps]
        # a mediana e' o que interessa; min/max ficam no metrics.tsv
        m.add("tap_%s_ms" % name, statistics.median(vals), "ms", rep)
    m.add("tap_count", len(taps), "n", rep)
    m.add("tap_total_max_ms", max(t[7] for t in taps), "ms", rep)


def epd_metrics(m, text, rep):
    parts = {}
    for line in text.splitlines():
        mm = EPD_SUM.match(line)
        if mm:
            r = int(mm.group(1))
            parts.setdefault(r, {})["part"] = int(mm.group(2))
            parts[r]["nchg"] = int(mm.group(3))
            continue
        mm = EPD_TIME.match(line)
        if mm:
            r = int(mm.group(1))
            parts.setdefault(r, {}).update({
                "upd": int(mm.group(2)), "wave": int(mm.group(4)),
                "total": int(mm.group(5)),
            })
    if not parts:
        return
    # Refresh 1 is the boot frame: exclude it from the per-action numbers.
    rest = [p for r, p in sorted(parts.items()) if r > 1 and "total" in p]
    if not rest:
        return
    m.add("epd_refresh_seq", len(rest), "n", rep)
    taps = len(TAP.findall(text))
    if taps:
        m.add("epd_per_tap", len(rest) / float(taps), "ratio", rep)
    m.add("epd_total_seq_ms", statistics.median([p["total"] for p in rest]) / 1000.0,
          "ms", rep)
    m.add("epd_wave_seq_ms", statistics.median([p["wave"] for p in rest]) / 1000.0,
          "ms", rep)
    m.add("epd_nchg_seq", statistics.median([p.get("nchg", 0) for p in rest]),
          "px", rep)
    m.add("epd_full_seq", sum(1 for p in rest if p.get("part", 0) == 0), "n", rep)
    m.add("epd_part_seq", sum(1 for p in rest if p.get("part", 0) == 1), "n", rep)
    boot = parts.get(1)
    if boot and "total" in boot:
        m.add("epd_boot_total_ms", boot["total"] / 1000.0, "ms", rep)
        m.add("epd_boot_wave_ms", boot["wave"] / 1000.0, "ms", rep)
        lev = re.search(r"lev=(\d+)/(\d+)/(\d+)/(\d+)", text)
        if lev:
            lv = [int(x) for x in lev.groups()]
            m.add("frame_lev_L0", lv[0], "px", rep)
            m.add("frame_lev_L1", lv[1], "px", rep)
            m.add("frame_lev_L2", lv[2], "px", rep)
            m.add("frame_lev_L3", lv[3], "px", rep)


def seq_metrics(m, path, rep):
    text = read(path)
    if not text:
        return
    boot_metrics(m, text, rep)
    tap_metrics(m, text, rep)
    epd_metrics(m, text, rep)
    # runes/fonts from the Mesa init line (stable boot signature)
    mm = re.search(r"\| (\d+) runes, (\d+) ausentes", text)
    if mm:
        m.add("mesa_runes", int(mm.group(1)), "n", rep)
        m.add("mesa_missing_runes", int(mm.group(2)), "n", rep)


def idle_metrics(m, path, rep):
    text = read(path)
    if not text:
        return
    beats = parse_beats(text)
    if len(beats) < 3:
        return
    # Skip the boot beats (the first refresh and the initial batch land in
    # the first 10 s); the window is from the beat nearest t=10 s to the last.
    first = None
    for b in beats:
        if b["idles"] is not None and b["idles"] >= 10:
            first = b
            break
    if first is None:
        first = beats[0]
    last = beats[-1]
    period = 5
    mm = re.search(r"beat: inicio \(periodo (\d+)s", text)
    if mm:
        period = int(mm.group(1))
    window = max(0, (last["seq"] - first["seq"]) * period)
    m.add("idle_window_s", window, "s", rep)
    for key in ("ref", "draw", "gcsweeps", "gcepochs", "gcidle"):
        if first.get(key) is not None and last.get(key) is not None:
            m.add("idle_delta_%s" % key, last[key] - first[key], "n", rep)
    # the absolute last values: memory, procs and the VM idle share
    for key in ("memkb", "blocks", "dramkb", "psramkb", "procs", "nproc"):
        if last.get(key) is not None:
            m.add("last_%s" % key, last[key], "n", rep)
    # bank totals from the boot line: "8208 KB livres (144 KB DRAM + 8064 KB PSRAM)"
    mm = re.search(r"KB livres \((\d+) KB DRAM \+ (\d+) KB PSRAM\)", text)
    if mm:
        dram_total, psram_total = int(mm.group(1)), int(mm.group(2))
        m.add("dram_total_kb", dram_total, "KB", rep)
        m.add("psram_total_kb", psram_total, "KB", rep)
        if last.get("dramkb") is not None:
            m.add("dram_free_kb", last["dramkb"], "KB", rep)
            m.add("dram_used_kb", dram_total - last["dramkb"], "KB", rep)
        if last.get("psramkb") is not None:
            m.add("psram_used_kb", psram_total - last["psramkb"], "KB", rep)
            m.add("psram_free_kb", last["psramkb"], "KB", rep)
    if last.get("memkb") is not None:
        m.add("dis_pool_kb", last["memkb"], "KB", rep)
    if last.get("blocks") is not None:
        m.add("dis_heap_blocks", last["blocks"], "n", rep)
    if last.get("vm") is not None:
        m.add("idle_vm_pct", last["vm"], "%", rep)
    if first.get("gcsweeps") is not None and last.get("gcsweeps") is not None:
        m.add("idle_gc_sweeps", last["gcsweeps"] - first["gcsweeps"], "n", rep)


# --------------------------------------------------------------------------
# Dis benchmark (bench.sh image + DISPROF)

BENCH = re.compile(
    r"^bench (\w+)\s+n=\s*(\d+) t=\s*(\d+)ms\s+(\d+) k/s", re.M)
DISPRO = re.compile(r"^dispro: t=(\d+)ms n=(\d+) (\d+) instr/s", re.M)
DISPRO_TOTAL = re.compile(r"^dispro: total=(\d+) instrucoes", re.M)


def bench_metrics(m, paths, reps):
    for i, path in enumerate(paths):
        text = read(path)
        if not text:
            continue
        rep = i + 1
        for name, n, ms, kps in BENCH.findall(text):
            name = name.lower()
            m.add("bench_%s_ms" % name, int(ms), "ms", rep)
            m.add("bench_%s_kps" % name, int(kps), "k/s", rep)
        rates = [int(r) for _, _, r in DISPRO.findall(text)]
        if rates:
            m.add("bench_instr_per_s_median", statistics.median(rates),
                  "instr/s", rep)
            m.add("bench_instr_per_s_max", max(rates), "instr/s", rep)
        mm = DISPRO_TOTAL.search(text)
        if mm:
            m.add("bench_instr_total", int(mm.group(1)), "instr", rep)


# --------------------------------------------------------------------------
# typing (TapTrace probe build)

TECLA = re.compile(r"mesa: tecla (\w+) dedo=(-?\d+) campo=(\d+) total=(-?\d+)ms")


def typing_metrics(m, path, rep):
    text = read(path)
    if not text:
        return
    keys = [(int(dedo), int(campo), int(total))
            for _, dedo, campo, total in TECLA.findall(text)]
    if not keys:
        return
    m.add("type_key_count", len(keys), "n", rep)
    m.add("type_campo_ms", statistics.median([c for _, c, _ in keys]), "ms", rep)
    totals = [t for _, _, t in keys if t >= 0]
    if totals:
        m.add("type_total_ms", statistics.median(totals), "ms", rep)
    # The field partial right after the keys: the epd half of the latency.
    # Both patterns are ^-anchored, so they have to be matched line by line
    # (a findall over the whole log only sees the first line).
    epd, nchg = [], []
    for line in text.splitlines():
        mm = EPD_TIME.match(line)
        if mm:
            epd.append(mm.groups())
            continue
        mm = EPD_SUM.match(line)
        if mm:
            nchg.append(int(mm.group(3)))
    field = [e for e in epd if int(e[4]) < 800000]
    if field:
        m.add("type_epd_total_ms",
              statistics.median([int(e[4]) for e in field]) / 1000.0, "ms", rep)
        m.add("type_epd_wave_ms",
              statistics.median([int(e[3]) for e in field]) / 1000.0, "ms", rep)
    if nchg:
        m.add("type_nchg", statistics.median(nchg), "px", rep)


# --------------------------------------------------------------------------

def parse_build_info(path):
    info = {}
    for line in read(path).splitlines():
        if "=" in line and not line.startswith("#"):
            k, v = line.split("=", 1)
            info[k.strip()] = v.strip()
    return info


def sha256(path):
    import hashlib
    h = hashlib.sha256()
    try:
        with open(path, "rb") as f:
            for block in iter(lambda: f.read(1 << 16), b""):
                h.update(block)
    except OSError:
        return None
    return h.hexdigest()


def load_tsv(path):
    vals = {}
    for line in read(path).splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 2 or parts[0] == "metric":
            continue
        vals[parts[0]] = parts[1]
    return vals


def compare(a, b):
    """A/B table: metric, A, B, delta and percent (A = before, B = after)."""
    ta = load_tsv(os.path.join(a, "metrics.tsv"))
    tb = load_tsv(os.path.join(b, "metrics.tsv"))
    if not ta or not tb:
        print("compare: metrics.tsv missing in %s or %s" % (a, b),
              file=sys.stderr)
        sys.exit(2)

    def num(v):
        try:
            return float(v)
        except (TypeError, ValueError):
            return None

    rows = []
    for name in sorted(set(ta) | set(tb)):
        va, vb = ta.get(name), tb.get(name)
        na, nb = num(va), num(vb)
        if na is None or nb is None:
            if va != vb:
                rows.append((name, va, vb, "", ""))
            continue
        d = nb - na
        pct = (100.0 * d / na) if na else 0.0
        rows.append((name, va, vb, "%+.2f" % d, "%+.1f%%" % pct))
    width = max([len(r[0]) for r in rows] + [10])
    print("%-*s %14s %14s %12s %8s" % (width, "metric", "A (before)", "B (after)",
                                       "delta", "%"))
    print("-" * (width + 54))
    for name, va, vb, d, pct in rows:
        print("%-*s %14s %14s %12s %8s" % (width, name, va or "-", vb or "-",
                                           d, pct))


# --------------------------------------------------------------------------
# reference table for docs/baseline.md

# Curated, in reading order.  --markdown prints just these; the complete set
# of parsed metrics is always in metrics.tsv.  Each entry is
# (metric, label); a metric missing from the run is skipped.
TABLE = [
    ("Boot -- absolute marks (ms since reset)", [
        ("boot_reset_app_ms", "reset -> app"),
        ("boot_dis0_ms", "dis0 (Dis VM up)"),
        ("boot_ink1_ms", "ink1 (first pixel)"),
        ("boot_ref1_ms", "ref1 (first full refresh done)"),
        ("boot_late0_ms", "late0 (touch and sensors up)"),
    ]),
    ("Boot -- stage deltas (ms)", [
        ("df_app_psram_ms", "app -> psram"),
        ("df_psram_mem_ms", "psram -> mem"),
        ("df_mem_clock_ms", "mem -> clock"),
        ("df_clock_rootfs_ms", "clock -> rootfs"),
        ("df_rootfs_proc_ms", "rootfs -> proc"),
        ("df_proc_epd0_ms", "proc -> epd0"),
        ("df_epd0_epd_ms", "epd0 -> epd (controller up)"),
        ("df_epd_btn_ms", "epd -> btn"),
        ("df_btn_dis0_ms", "btn -> dis0"),
        ("df_dis0_ink1_ms", "dis0 -> ink1"),
        ("df_ink1_ref1_ms", "ink1 -> ref1 (panel full)"),
        ("df_ref1_late0_ms", "ref1 -> late0"),
    ]),
    ("CPU -- Dis benchmark (scale 10)", [
        ("bench_instr_total", "Dis instructions executed"),
        ("bench_instr_per_s_median", "Dis instructions/s"),
        ("bench_arith_ms", "arith"),
        ("bench_call_ms", "call"),
        ("bench_index_ms", "index"),
        ("bench_bytes_ms", "bytes"),
        ("bench_obj_ms", "obj"),
        ("bench_alloc_ms", "alloc"),
        ("bench_bigalloc_ms", "bigalloc"),
        ("bench_str_ms", "str"),
        ("bench_gc_ms", "gc"),
        ("bench_syscall_ms", "syscall"),
        ("bench_print_ms", "print"),
        ("bench_spawn_ms", "spawn"),
    ]),
    ("Memory", [
        ("dram_total_kb", "DRAM total"),
        ("dram_free_kb", "DRAM free"),
        ("dram_used_kb", "DRAM used"),
        ("psram_total_kb", "PSRAM total"),
        ("psram_free_kb", "PSRAM free"),
        ("psram_used_kb", "PSRAM used"),
        ("dis_pool_kb", "Dis heap pool"),
        ("dis_heap_blocks", "live Dis blocks"),
        ("last_procs", "procs"),
        ("last_nproc", "max procs"),
    ]),
    ("Latency -- tap (ms)", [
        ("tap_dedo_ms", "dedo (finger to event)"),
        ("tap_hit_ms", "hit (hit test)"),
        ("tap_handler_ms", "handler"),
        ("tap_compose_ms", "compose"),
        ("tap_commit_ms", "commit"),
        ("tap_total_ms", "total (median)"),
        ("tap_total_max_ms", "total (max)"),
        ("tap_count", "taps in the sequence"),
    ]),
    ("Latency -- typing (TapTrace build)", [
        ("type_key_count", "keys traced"),
        ("type_campo_ms", "campo (apply + draw)"),
        ("type_total_ms", "total (finger to field)"),
        ("type_epd_wave_ms", "panel wave"),
        ("type_epd_total_ms", "panel total"),
        ("type_nchg", "panel pixels changed"),
    ]),
    ("E-paper", [
        ("epd_refresh_seq", "refreshes after the boot frame"),
        ("epd_per_tap", "refreshes per tap"),
        ("epd_part_seq", "partial refreshes"),
        ("epd_full_seq", "full refreshes"),
        ("epd_nchg_seq", "pixels changed per refresh"),
        ("epd_wave_seq_ms", "wave per refresh"),
        ("epd_total_seq_ms", "refresh total"),
        ("epd_boot_wave_ms", "boot frame wave"),
        ("epd_boot_total_ms", "boot frame total"),
        ("frame_lev_L0", "boot frame L0 (black)"),
        ("frame_lev_L1", "boot frame L1 (dark)"),
        ("frame_lev_L2", "boot frame L2 (light)"),
        ("frame_lev_L3", "boot frame L3 (white)"),
    ]),
    ("Idle", [
        ("idle_window_s", "window"),
        ("idle_delta_ref", "refreshes during the window"),
        ("idle_delta_draw", "draw calls during the window"),
        ("idle_vm_pct", "VM blocked share of uptime"),
        ("idle_delta_gcsweeps", "idle GC sweeps"),
        ("idle_delta_gcepochs", "idle GC epochs"),
        ("idle_delta_gcidle", "idle GC rounds"),
        ("last_procs", "procs at the end"),
    ]),
    ("Build", [
        ("build_kernel_mesa_bytes", "kernel"),
        ("build_rootfs_bytes", "rootfs"),
        ("build_rootfs_files", "rootfs files"),
        ("build_git", "git"),
        ("build_flags", "flags"),
    ]),
]


def numfmt(v):
    try:
        f = float(v)
    except (TypeError, ValueError):
        return str(v)
    if f == int(f) and abs(f) >= 10000:
        return "{:,}".format(int(f))
    return fmt(v)


def print_markdown(out):
    m, info = collect(out)
    run = os.path.basename(os.path.abspath(out))
    print("_Run `%s` -- git `%s`, flags `%s`._" % (
        run, info.get("git", "?"), info.get("flags", "?").strip()))
    print()
    for title, items in TABLE:
        rows = []
        for name, label in items:
            entries = m.raw.get(name)
            if not entries:
                continue
            unit = entries[0][2]
            vals = [v for _, v, _ in entries]
            if all(isinstance(v, (int, float)) for v in vals):
                s = stats(vals)
                if unit == "instr/s":
                    # a rate this large reads badly with a fractional part
                    med = "{:,}".format(int(round(s["median"])))
                    lo = "{:,}".format(int(round(s["min"])))
                    hi = "{:,}".format(int(round(s["max"])))
                else:
                    med = numfmt(s["median"])
                    lo, hi = numfmt(s["min"]), numfmt(s["max"])
                n = s["n"]
                rng = "" if n == 1 else (med if lo == hi else
                                         "%s-%s" % (lo, hi))
            else:
                med, rng, n = str(vals[-1]), "", len(vals)
            rows.append((label, med, rng, unit, n))
        if not rows:
            continue
        print("### %s" % title)
        print()
        print("| metric | median | min-max | unit | n |")
        print("|---|---|---|---|---|")
        for label, med, rng, unit, n in rows:
            print("| %s | %s | %s | %s | %d |" % (label, med, rng, unit, n))
        print()


def collect(out):
    m = Metrics()
    info = parse_build_info(os.path.join(out, "build-info"))
    for key in ("git", "flags", "kernel_mesa_bytes", "rootfs_bytes",
                "rootfs_files", "kernel_bench_bytes", "bootloader",
                "qemu", "started", "host"):
        if key in info:
            unit = ("bytes" if key.endswith("_bytes") else
                    "files" if key.endswith("_files") else "text")
            m.add("build_%s" % key, info[key], unit)

    seqs = sorted(glob.glob(os.path.join(out, "rep*", "seq.log")))
    for i, path in enumerate(seqs):
        seq_metrics(m, path, i + 1)
    idles = sorted(glob.glob(os.path.join(out, "rep*", "idle.log")))
    for i, path in enumerate(idles):
        idle_metrics(m, path, i + 1)
    bench_metrics(m, sorted(glob.glob(os.path.join(out, "bench-*.log"))), 0)
    typing_metrics(m, os.path.join(out, "typing.log"), 1)

    # the documented frame (no-regression gate)
    click = os.path.join(out, "click.png")
    if os.path.exists(click):
        digest = sha256(click)
        m.add("frame_sha256", digest, "text")
        want = info.get("frame_expected", "")
        if want:
            m.add("frame_ok", 1 if digest == want else 0, "bool")
    return m, info


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--compare":
        compare(sys.argv[2], sys.argv[3])
        return
    if len(sys.argv) == 3 and sys.argv[1] == "--markdown":
        if not os.path.isdir(sys.argv[2]):
            print("%s: %s is not a directory" % (sys.argv[0], sys.argv[2]),
                  file=sys.stderr)
            sys.exit(2)
        print_markdown(sys.argv[2])
        return
    if len(sys.argv) != 2:
        print("usage: %s <baseline-run-dir> | --compare DIR_A DIR_B | "
              "--markdown DIR" % sys.argv[0], file=sys.stderr)
        sys.exit(2)
    out = sys.argv[1]
    if not os.path.isdir(out):
        print("%s: %s is not a directory" % (sys.argv[0], out), file=sys.stderr)
        sys.exit(2)

    m, info = collect(out)
    table = m.table()
    # deterministic order: boot first, then cpu, memory, latency, epaper
    pref = ["frame_", "build_", "boot_", "df_", "bench_", "tap_", "type_",
            "epd_", "idle_", "last_", "mesa_"]
    def rank(item):
        for i, p in enumerate(pref):
            if item[0].startswith(p):
                return (i, item[0])
        return (len(pref), item[0])
    table.sort(key=rank)

    tsv = os.path.join(out, "metrics.tsv")
    rawtsv = os.path.join(out, "metrics-raw.tsv")
    with open(tsv, "w", encoding="utf-8") as f:
        f.write("# inferno-sticky baseline metrics\n")
        f.write("# git=%s flags=%s\n" % (info.get("git", "?"),
                                          info.get("flags", "?")))
        f.write("metric\tvalue\tunit\tn\tmin\tmax\n")
        for name, val, unit, n, lo, hi in table:
            f.write("%s\t%s\t%s\t%d\t%s\t%s\n" % (
                name, fmt(val), unit, n, fmt(lo), fmt(hi)))
    with open(rawtsv, "w", encoding="utf-8") as f:
        f.write("metric\trep\tvalue\tunit\n")
        for name, entries in m.raw.items():
            for rep, val, unit in entries:
                f.write("%s\t%d\t%s\t%s\n" % (name, rep, fmt(val), unit))

    width = max(len(t[0]) for t in table) if table else 10
    print("%-*s %14s %-8s %4s" % (width, "metric", "value", "unit", "n"))
    print("-" * (width + 30))
    for name, val, unit, n, _, _ in table:
        print("%-*s %14s %-8s %4d" % (width, name, fmt(val), unit, n))
    print("\n%s (%d metrics)" % (tsv, len(table)))


def fmt(v):
    if isinstance(v, bool):
        return "1" if v else "0"
    if isinstance(v, int):
        return str(v)
    if isinstance(v, float):
        if abs(v - round(v)) < 0.005:
            return str(int(round(v)))
        return "%.2f" % v
    return str(v)


if __name__ == "__main__":
    main()
