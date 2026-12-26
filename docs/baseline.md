# Baseline: the measured system

> **Historical.** These numbers were measured on the Mesa delivery image.
> Mesa, `scripts/baseline.sh` and `scripts/baseline-metrics.py` were removed
> from the tree (the harness drove Mesa's cards and taps); recover them from
> git history if needed.  The Dis benchmark (`scripts/bench.sh`) remains.

> **Resumo em português.** Esta é a linha de base do inferno-sticky: um
> `./scripts/baseline.sh` headless (QEMU) que roda N repetições do boot, da
> sequência de toques (palmeira + fichas 01..08), de uma janela ociosa, do
> `bench.dis` e de uma sonda de digitação, e transforma os logs numa tabela
> estável (`metrics.tsv`).  A seção *Reference table* é o número de
> referência (mediana de 3 repetições) e a seção *No-regression gates* diz o
> que não pode mudar.  As seções *Stability* e *Efficiency A/B* registram o
> que foi corrigido e o que ganhou (com os números antes/depois).  O que só o
> silício pode responder está em *Open*.

This is the reference measurement of the delivery image: the same
`kernel.bin` that boots on the Sticky, run in the emulated SSD1677/GT911
machine.  It exists to answer one question with numbers: **is the system
stable, and is it lean in CPU, DRAM and PSRAM?**  Every number here comes
from an instrument already in the tree; the scripts only run and parse.

## Reproduce

```sh
# 3 reps, 120 s of idle each, bench (2 runs), typing probe; ~12 min
./scripts/baseline.sh

# one rep, 20 s idle, scale-10 bench still runs: quick A/B loop (~4 min)
./scripts/baseline.sh --quick

# extra Makefile flags (they enter .imgconf and rebuild the affected objects)
./scripts/baseline.sh --flags "IDLEGC=1" --tag=-idlegc

# compare two runs (A = before, B = after)
./scripts/baseline.sh --compare out/baseline/RUN_A out/baseline/RUN_B

# the curated reference table (markdown) from a finished run
python3 scripts/baseline-metrics.py --markdown out/baseline/RUN
```

Each run writes `out/baseline/YYYYMMDD-HHMM[-tag]/`:

| file | what it is |
|---|---|
| `metrics.tsv` | the stable table: `metric, median, unit, n, min, max` |
| `metrics-raw.tsv` | one line per repetition, for the A/B diff |
| `build-info` | git rev, build flags, kernel/rootfs sizes, frame hash expected |
| `repN/seq.log`, `seq.png` | boot + palm + cards 01..08 (the tap sequence) |
| `repN/idle.log`, `idle.png` | the idle window (the beat lines are the proof) |
| `click.log`, `click.png` | the documented frame (the no-regression gate) |
| `bench-N.log` | the bench image: `bench` timings and `dispro` counters |
| `typing.log`, `typing.png` | the `TapTrace` build: one line per typed key |
| `build.log` | make/mkflash output |

The images are rebuilt by the script: the delivery Mesa image
(`INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 BATGUARD=1
BATLOW=15 IDLEGC=1 HOTDEC=1`), the bench image (`INITMOD=/dis/bench.dis
DISPROF=1`, scale 10) and a `TapTrace=1` variant of the Mesa image for the
typing latency.  The delivery image is rebuilt at the end, so the tree is
left with the same kernel the baseline measured.

A run can be retried by the script (up to `ATTEMPTS`, default 2): the QEMU
host main loop has a rare stall in these long headless runs (the monitor
stops reading the screendump line while the guest keeps running).  The
guest is not involved; see *Open*.  A missing artifact is retried, not
averaged.

## What is measured, and where it comes from

| group | metric | source |
|---|---|---|
| boot | `boot_*_ms`: reset->app, app->psram, mem, clock, rootfs, proc, epd0, epd, btn, dis0, ink1 (first pixel), ref1 (first full refresh), late0 | `perf: boot...` marks (`perf.c`), absolute µs since the chip reset |
| boot | `df_*_*_ms`: the delta between consecutive marks | the `(+N)` field of the same lines |
| CPU | `bench_instr_total`, `bench_instr_per_s_median`, `bench_*_ms` | `bench.dis` + `DISPROF` (`dispro:` lines) |
| CPU | `idle_vm_pct` | `beat`: `vm=N%`, the share of uptime the Dis VM spent blocked with no runnable prog (`disidleus` in `os/port/dis.c`) |
| CPU | `idle_delta_gcsweeps/epochs/idle` | `beat`: `gc=I/S/E`, from `gc.c`/`dis.c` |
| memory | `dis_pool_kb`, `dis_heap_blocks` | `beat`: `mem=KB/blocks` (`poolread`) |
| memory | `dram_free/used/total_kb`, `psram_free/used/total_kb` | `beat`: `ram=used/total` and `psram=used/total` (KB), from `memstat()` (`main.c`, over `xbankfree()`); the same numbers as `/dev/memstat`. Older logs have `free=DRAM/PSRAM` (free KB) instead |
| memory | `build_kernel_mesa_bytes`, `build_rootfs_bytes`, `build_rootfs_files` | the build |
| latency | `tap_dedo/hit/handler/compose/commit/total_ms`, `tap_total_max_ms` | Mesa's `mesa: toque tap #N ...` (`mesa.b`), one line for the first 8 taps |
| latency | `type_key_count`, `type_campo_ms`, `type_total_ms`, `type_epd_*` | Mesa's `TapTrace` build: `mesa: tecla ... dedo= campo= total=` |
| e-paper | `epd_refresh_seq`, `epd_per_tap`, `epd_part_seq`, `epd_full_seq`, `epd_nchg_seq`, `epd_wave_seq_ms`, `epd_total_seq_ms` | `epd: r#N ... part= nchg=`, `epd: r#N ... wave= total=` |
| e-paper | `epd_boot_total_ms`, `epd_boot_wave_ms`, `frame_lev_L0..L3` | the first full refresh |
| idle | `idle_delta_ref`, `idle_delta_draw`, `idle_window_s` | the beat lines of the idle run |
| gate | `frame_sha256`, `frame_ok` | `click.png` vs the documented hash |

`epd_refresh_seq` counts every refresh after the boot frame; `epd_per_tap`
is that count divided by the number of taps.  It is slightly above 1
because the content worker can land one data-batch repaint inside the
sequence (the `coalesced=1` refresh); a regression in the "one refresh per
action" rule shows as a jump, not as this constant.

The tap latency includes the synthetic `CLICKHOLD` (300 ms) in `dedo` and
`total`: subtract it to compare with a finger on glass.  `handler`,
`compose` and `commit` are pure Mesa time.

## Reference table

The table is the median of the three repetitions of run `20261213-2119`
(QEMU headless, 120 s idle window, two bench runs).  Absolute QEMU
milliseconds belong to the host, so the CPU block moves with the machine;
the invariants are `bench_instr_total` (53,852,222) and the frame hash in
*No-regression gates*.

<!-- BEGIN REFERENCE TABLE -->
<!-- generated by scripts/baseline-metrics.py --markdown out/baseline/20261213-2119 -->
_Run `20261213-2119` -- git `15fd74b`, flags `EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1`._

### Boot -- absolute marks (ms since reset)

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| reset -> app | 145.85 | 135.56-152.13 | ms | 3 |
| dis0 (Dis VM up) | 850.91 | 816.03-883.10 | ms | 3 |
| ink1 (first pixel) | 1047.36 | 1012.57-1098.04 | ms | 3 |
| ref1 (first full refresh done) | 2546.12 | 2514.37-2590.93 | ms | 3 |
| late0 (touch and sensors up) | 2546.41 | 2531.55-2591.41 | ms | 3 |

### Boot -- stage deltas (ms)

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| app -> psram | 147.24 | 146.35-155.10 | ms | 3 |
| psram -> mem | 0.81 | 0.74-0.85 | ms | 3 |
| mem -> clock | 50.69 | 49.99-51.42 | ms | 3 |
| clock -> rootfs | 147.19 | 133.97-148.32 | ms | 3 |
| rootfs -> proc | 21.48 | 20.48-22.21 | ms | 3 |
| proc -> epd0 | 137.22 | 131.52-147.34 | ms | 3 |
| epd0 -> epd (controller up) | 149.60 | 147.15-153.29 | ms | 3 |
| epd -> btn | 37.02 | 36.76-40.03 | ms | 3 |
| btn -> dis0 | 13.51 | 11.91-14.31 | ms | 3 |
| dis0 -> ink1 | 196.54 | 196.46-214.94 | ms | 3 |
| ink1 -> ref1 (panel full) | 1498.76 | 1492.89-1501.80 | ms | 3 |
| ref1 -> late0 | 0.48 | 0.28-17.18 | ms | 3 |

### CPU -- Dis benchmark (scale 10)

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| Dis instructions executed | 53,852,222 | 53,852,222 | instr | 2 |
| Dis instructions/s | 7,475,988 | 7,116,327-7,835,648 | instr/s | 2 |
| arith | 1290 | 1240-1340 | ms | 2 |
| call | 1035 | 990-1080 | ms | 2 |
| index | 2135 | 2040-2230 | ms | 2 |
| bytes | 1865 | 1780-1950 | ms | 2 |
| obj | 1115 | 1000-1230 | ms | 2 |
| alloc | 1150 | 1090-1210 | ms | 2 |
| bigalloc | 30 | 30 | ms | 2 |
| str | 1955 | 1810-2100 | ms | 2 |
| gc | 160 | 150-170 | ms | 2 |
| syscall | 0 | 0 | ms | 2 |
| print | 245 | 230-260 | ms | 2 |
| spawn | 165 | 160-170 | ms | 2 |

### Memory

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| DRAM total | 144 | 144 | KB | 3 |
| DRAM free | 144 | 144 | KB | 3 |
| DRAM used | 0 | 0 | KB | 3 |
| PSRAM total | 8064 | 8064 | KB | 3 |
| PSRAM free | 6431 | 6431 | KB | 3 |
| PSRAM used | 1633 | 1633 | KB | 3 |
| Dis heap pool | 1411 | 1411 | KB | 3 |
| live Dis blocks | 3277 | 3277 | n | 3 |
| procs | 14 | 14 | n | 3 |
| max procs | 32 | 32 | n | 3 |

### Latency -- tap (ms)

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| dedo (finger to event) | 305 | 305-310 | ms | 3 |
| hit (hit test) | 0 | 0 | ms | 3 |
| handler | 50 | 50-65 | ms | 3 |
| compose | 155 | 155-175 | ms | 3 |
| commit | 20 | 20-25 | ms | 3 |
| total (median) | 535 | 525-600 | ms | 3 |
| total (max) | 870 | 840-940 | ms | 3 |
| taps in the sequence | 8 | 8 | n | 3 |

### Latency -- typing (TapTrace build)

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| keys traced | 2 |  | n | 1 |
| campo (apply + draw) | 50 |  | ms | 1 |
| total (finger to field) | 400 |  | ms | 1 |
| panel wave | 304.97 |  | ms | 1 |
| panel total | 476.84 |  | ms | 1 |
| panel pixels changed | 353 |  | px | 1 |

### E-paper

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| refreshes after the boot frame | 10 | 9-10 | n | 3 |
| refreshes per tap | 1.25 | 1.12-1.25 | ratio | 3 |
| partial refreshes | 8 | 8-9 | n | 3 |
| full refreshes | 1 | 1-2 | n | 3 |
| pixels changed per refresh | 7206.50 | 7079-8791 | px | 3 |
| wave per refresh | 303.81 | 303.04-305.02 | ms | 3 |
| refresh total | 464.87 | 458.74-520.66 | ms | 3 |
| boot frame wave | 1201.91 | 1201.48-1217.77 | ms | 3 |
| boot frame total | 1347.49 | 1340.09-1351.04 | ms | 3 |
| boot frame L0 (black) | 32,812 | 32,812 | px | 3 |
| boot frame L1 (dark) | 41,208 | 41,208 | px | 3 |
| boot frame L2 (light) | 0 | 0 | px | 3 |
| boot frame L3 (white) | 309,980 | 309,980 | px | 3 |

### Idle

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| window | 100 | 95-100 | s | 3 |
| refreshes during the window | 0 | 0 | n | 3 |
| draw calls during the window | 0 | 0 | n | 3 |
| VM blocked share of uptime | 89 | 89-90 | % | 3 |
| idle GC sweeps | 17 | 17 | n | 3 |
| idle GC epochs | 6 | 6 | n | 3 |
| idle GC rounds | 2 | 2 | n | 3 |
| procs at the end | 14 | 14 | n | 3 |

### Build

| metric | median | min-max | unit | n |
|---|---|---|---|---|
| kernel | 766880 |  | bytes | 1 |
| rootfs | 603248 |  | bytes | 1 |
| rootfs files | 152 |  | files | 1 |
| git | 15fd74b |  | text | 1 |
| flags | EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 BATGUARD=1 BATLOW=15 IDLEGC=1 HOTDEC=1 |  | text | 1 |
<!-- END REFERENCE TABLE -->

The table above is the pre-fix delivery image (git `15fd74b`).  The A/B
in *Efficiency A/B* was measured after the report/guard and timeout lines:
the same image grows to **767,568 bytes of kernel** and **603,472 bytes
of rootfs** (the `timeoutlog` helper and the extra log fields), the Dis
instruction total stays `53,852,222` and the documented frame hash is
unchanged.  The next full baseline regenerates the numbers above.

## No-regression gates

1. **The documented frame must stay identical.** `click.png` is hashed and
   compared with `docs/img/qemu-toque-ficha01.png`
   (`5b1a4a2c5ba209ba9df084acd14ef2614c025b05d9b3323c47a5301c93ceaf38`).
   `baseline.sh` exits non-zero if it differs.
2. **The build has to keep working** in both worlds: the QEMU image
   (`qemu/build/bin/qemu-system-xtensa`) and the hardware image (same
   `make image`; nothing host-specific enters the kernel).
3. **The default build is the conservative one.** Every flag introduced
   by this session is off unless the Makefile command line turns it on;
   the delivery image is the explicit list in `Reproduce`.
4. **The bench instruction count is deterministic** (53,852,222 for scale
   10).  An optimization that changes it changed semantics and is a
   regression, not a win.

## Stability

### The "4 minutes" after tapping the palm

The silicon report: tapping the tree (palm) and then the cards 01..08
took ~4 minutes to reach card 06.  The sequence is reproduced in QEMU by
`run-qemu-display.sh` (`CLICKS="16,16;105,228;...;371,228"`), and
`baseline.sh` runs it once per repetition.

Result: the palm tap on the table is a no-op (no refresh, no line), and
each card switch completes in **0.35-1.1 s of QEMU time** (median
0.65 s; the largest `total=` in the 20261213 runs is 1.1 s, opening card
06, whose handler alone is 510 ms in that run), each card switch served
by a partial refresh except card 07.  Card 07 "sobre" is the one full of
the sequence: `drawabout()` fills the top 64 px with L1 and the mono
partial cannot paint grey, so `monoable()` refuses and the ~1.2 s grey
waveform is the correct outcome (measured in the targeted test:
`nchg=18232/18516 (two runs), grey=10394, why=grey`).  The
`part=0 nchg=0` in the older logs was a reporting bug, not an empty refresh: `monoable()` returned before
storing the count when the change needed grey, so every legitimate grey
full printed zero.  The count is now always stored, the grey pixels are
counted separately, and a real zero-pixel diff is skipped (`epd: sem
mudanca (nchg=0), refresh evitado`) instead of becoming a full.  The
4-minute stall did **not** reproduce in ~40 sequence runs.  What the
session found, and fixed, is a class of silent wedge:

* **a kproc function returning** used to end in `j 1b` in `kproctramp`: a
  full-CPU spin with no preemption, no console and no watchdog.  It is now
  parked with `kprocreturn()`, which logs
  `kproc: <name> retornou ...; parado` and lets the rest of the system
  run (see *Forcing the suspects*).
* **the emulator's host main loop** can stop reading the monitor in a long
  headless run: the screendump line is never processed (and the UART log may
  stop once the FIFO fills) while the vCPU keeps executing.  This is a
  QEMU-side stall, not a guest one -- the host threads and the evidence are
  in *Open*; `baseline.sh` retries the affected run.

### Forcing the suspects

The three suspects from the silicon log are exercised explicitly, because
the natural sequence does not hit them in QEMU:

1. **touch rearm** (`WAKERETRY` = 24 idle wakes ≈ 2 min, ~1.4 s of I2C
   setup each): build with `TOUCHWAKERETRY=1` and use `TAPGAP=6`, so every
   tap lands next to a rearm.  Measured: **11 rearms** (`touch: rearmando o
   GT911` / `touch: rearme ok`) interleaved with the sequence and **8/8
   taps served**, `total` 360-880 ms -- the same range as the normal run.
   The rearm does not drop a touch in QEMU; on silicon its 1.4 s of
   `delay()` is the cost the user feels (docs/port-plan.md §82.4).
2. **cfgproc** (the `/data` write 3 s after a config change): tap card 06
   and its "som" row inside the sequence.  Measured: the toggle tap does
   its refresh (`part=1 nchg=174` in the field), `buttons: som ligado` and
   3 s later `datafs: config som=ligado` with the flash markers
   (`Pw<...>Wp<...>P`); the following taps are 660-830 ms.  The write does
   not block the UI (it runs in `cfgproc`, never in the paint path).
3. **`epdrefdone`** (the `lateinit` wait for the first refresh): in QEMU
   `df_ref1_late0_ms` is 0.3-17 ms (median 0.5 ms), so the 45 s cap is
   never reached; the knob to force it would be an artificial delay, and
   the cap is already the safety net.

### Named timeouts

Every capped wait now names itself when it hits the cap: one line with the
wait, the measured duration and how many times it fired (first hit, then
every 100th -- a stuck poll cannot flood the UART).  Before this session a
cap could expire in silence, and the only symptom was the delay.

| line | wait | cap |
|---|---|---|
| `timeout: epdrefdone after 45000 ms (waits=1)` | `lateinit` waits for the first panel refresh (`main.c`) | 45 s |
| `timeout: cfgproc after N ms (waits=N)` | `cfgproc` sleeps 3 s before the `/data` write (`mesa.b`); a longer sleep is a stall | 3 s + 2 s slack |
| `timeout: touchwake after 5000 ms (waits=N)` | idle wake (5 s in the balanced profile, 1 s/10 s in the others) could not read the GT911 | the wake threshold |
| `timeout: flashwip after N us (waits=N)` | WIP poll after PP/SE in `l.s` (`flashwr.c` logs it, with the command duration) | 400,000 RDSR ≈ 0.5 s |

The pre-existing `epd: timeout no BUSY ...` and `i2c: ... timeout ...`
lines already named their waits and stay as they are.  No `timeout:` line
fired in the QEMU runs (the measured waits are far below every cap); on
the next silicon report, the first `timeout:` line in the UART pins the
stall to that wait.

### Low battery

The field unit rebooted with `rst:0x1 (POWERON)` on a weak pack: the grey
full waveform (1.22 s of high voltage) is the current spike that collapses
the rail.  `BATGUARD=1` (delivery image: `BATLOW=15`) reads the cached
state of charge (`bqpct`, filled by whoever reads `/dev/battery` -- the
Mesa content worker -- never by I2C in the refresh path) and, below the
threshold, keeps the partial instead of the periodic grey cleaning:

```
power: bateria baixa (12%) -> parcial (limpeza adiada)
```

A change that really needs grey (a pixel going to a mid tone) still gets
its full refresh, logged as `-> full inevitavel (cinza)` (rate-limited):
painting it partially would leave the wrong tone on the glass.

Measured in QEMU with `BQTEST=12` (simulated 12 %) against `BQTEST=78`
(normal), same 12-tap card 01/02 sequence:

| | 12 % (`BATGUARD=1`) | 78 % (control) |
|---|---|---|
| `epd: limpando o vidro` | **0** | 1 (at 10 partials) |
| `part=0` refreshes | 2 (boot + 1) | 3 |
| total waveform | 7.59 s | 8.17 s |
| guard lines | 3 (`... -> parcial (limpeza adiada)`) | 0 |

The guard costs one comparison per refresh.  It cannot trigger without a
gauge reading, so a QEMU image (no BQ27220) is bit-for-bit the same as
before.

### Idle

`repN/idle.log` runs the delivery image with no taps for the window.  The
beat lines are the evidence:

* `ref` does not move (`idle_delta_ref = 0`): the idle device does not
  repaint itself.  On silicon the wall clock (PCF8563) is the one exception
  -- one partial per minute for the ruler, by design; QEMU has no RTC and
  shows `--:--`.
* `draw` does not move (`idle_delta_draw = 0`): nothing draws.
* the sensors, `/data` and the battery are read by the Mesa
  `contentproc` (one batch every 10 s with card 01/09 open, 30 s
  otherwise), not by the UI loop; the touch driver keeps polling the GT911
  (that is input, not a data read) and the beat line shows it (`poll`).
* `idle_vm_pct` is the share of the *uptime* the Dis VM was blocked with
  nothing to run (since boot, from `disidleus`); `procs` stays at its boot
  value.

The share is computed from `disidleus` against the SYSTIMER.  Both were
32-bit, and two wraps made the number wrong for exactly the windows this
baseline uses: the tick counter wraps every 2^28 us (~268 s) and
`disidleus*100` overflowed after ~43 s of idle.  `perfnowus()` now extends
the counter into a monotonic 64-bit value, `disidleus` is 64-bit and the
share is computed in 64-bit: a 5-minute idle keeps the real share
(`vm=90 %` at 303 s, across the 268 s boundary; the same 2-minute window
read 22 % before the fix).

## Efficiency A/B

Each candidate was built with its flag and compared with the reference
run through `--compare`.  A win is committed only with its numbers here.

Both flags were built from the same tree minutes apart, same options; the
reference is `20261213-2005-ref2`.

| metric | A: before | B: after | delta |
|---|---|---|---|
| **`IDLEGC=1`** | | | |
| `idle_delta_gcsweeps` (15 s idle) | 936 | **0** | -100 % |
| `idle_delta_gcepochs` | 312 | **0** | -100 % |
| `idle_delta_gcidle` | 126 | **0** | -100 % |
| `idle_vm_pct` | 85 % | 87 % | +2 |
| `frame_ok` / `bench_instr_total` | 1 / 53852222 | 1 / 53852222 | identical |
| **`HOTDEC=1`** | | | |
| `bench_arith_ms` | 1960 | **1815** | -7.4 % |
| `bench_call_ms` | 1670 | **1530** | -8.4 % |
| `bench_index_ms` | 3125 | **2890** | -7.5 % |
| `bench_str_ms` | 2345 | **2000** | -14.7 % |
| `bench_obj_ms` (allocation-bound) | 1220 | 1230 | +0.8 % (noise) |
| `bench_instr_total` | 53852222 | 53852222 | identical |
| `frame_ok` | 1 | 1 | identical |

The QEMU clock is the host wall clock and the rates move with the host
load -- the reference run above is 10-40 % faster per test than these A/B
runs, taken earlier on a busier machine -- so the *counts* are the
deterministic signal: the Dis
instruction total is byte-identical (HOTDEC does not change semantics) and
the documented frame is identical in both.  The per-test guest milliseconds
are the interpreter win: `HOTDEC` removes one indirect call plus its
prologue/epilogue from ~83-96 % of the executed instructions, and the
string test (many `lenc`/`indc` decodes) gains the most.  `bench_obj` is
allocation-bound, which is why it does not move -- the next candidate is
the allocator (P5), not the decoder.

`IDLEGC` is the idle/battery win: the GC stops re-sweeping an unchanged
heap.  The boot still gets one round (the gate allows the first one
immediately), and the CPU-path gate is untouched.

### Empty-diff reporting and the zero-pixel guard (20261213)

A = `1320605` (the reference build), B = the same tree after the truthful
diff counters, the `nchg == 0` guard and the timeout lines.  Both runs are
`./scripts/baseline.sh` (3 reps, 120 s idle, two 45 s bench runs) on the
same host, back to back.

| metric | A: before | B: after | delta |
|---|---|---|---|
| `epd_refresh_seq` (after the boot frame) | 10 | 10 | 0 |
| `epd_per_tap` | 1.25 | 1.25 | 0 |
| `epd_part_seq` / `epd_full_seq` | 9 / 1 | 9 / 1 | 0 |
| `epd_wave_seq_ms` (median) | 305.63 | 306.44 | +0.3 % |
| `epd_total_seq_ms` (median) | 530.36 | 461.95 | -12.9 % (1) |
| `epd_nchg_seq` (median) | 7,372.5 | 9,094 | +23.4 % (2) |
| `tap_total_ms` (median) | 645 | 580 | -10.1 % (1) |
| `tap_total_max_ms` | 1,100 | 930 | -15.5 % (1) |
| `frame_ok` / `frame_sha256` | 1 / `5b1a4a...` | 1 / same | identical |
| `bench_instr_total` | 53,852,222 | 53,852,222 | identical |
| non-boot `part=0 nchg=0` lines | 1 per sequence | **0** | -100 % |
| card 07 full reported as | `nchg=0` (bug) | `nchg=28447 grey=23479 why=grey` | truthful |

(1) The host was faster during B: `bench_instr_per_s_median` rose 8.5 %
(4.49M -> 4.87M instr/s).  The panel waveform (the signal the change could
touch) is flat, and the paint path (`compose`/`commit`) is unchanged; do
not read the `total`/tap deltas as a win of this session.

(2) The median now includes the real count of the grey full (28,447
pixels instead of 0).  The partial-only median is ~8.8k in both runs; no
partial refresh changed its pixel count.

The panel work is unchanged: 9 partials + 1 grey full for the sequence,
1.25 refreshes per tap, same waveform.  The session's result is that the
log and the metric can be trusted, and that a frame which really is
identical is skipped by an explicit rule (`epd: sem mudanca (nchg=0),
refresh evitado`) instead of falling through to a full; the byte hash
already caught it, the rule makes it intentional and covers a no-hash
diff path.  **No empty full existed to remove**: card 07 (and the return
to the mesa) changes pixels to grey, and the SSD1677 mono LUT cannot
render grey.

Targeted reproducer (open card 06, toggle "som", tap the palm to close):

```sh
CLICKS="295,228;200,52;16,16" TAPGAP=4 CLICKAT=10 POSTCLICK=8 \
  HEADLESS=1 SHOT=/tmp/foco06.png LOGF=/tmp/foco06.log \
  ./scripts/run-qemu-display.sh out/flash-inferno-rootfs.bin
```

Measured: open 06 `part=1 nchg=19515`; som `part=1 nchg=571`; close
`mesa: mesa (foco 06)` -> `part=0 nchg=18232 grey=10394 why=grey`
(the first run measured 18,516 changed pixels; the grey count is the
same, only the clock/ambient batch moves).
No non-boot `part=0 nchg=0` and no `timeout:` line.  `datafs: config
som=ligado` arrives after the refresh with the flash markers
(`w<12364>Wp<12364>P...`), so the cfgproc/flash path still works with the
new WIP counter.

### Idle GC (G3, `IDLEGC=1`)

`execatidle()` used to run up to three GC epochs every time the VM had
nothing to do, even with an unchanged heap.  With the gate the round only
runs when the pool activity changed (`poolactivity()` = nalloc+nfree) and
at most once a minute (~the InferNode rule); the boot gets one round
immediately, and the end of a process group brings the next one forward to
2 s after the last (what a closed program had may hold its window).  The CPU-path gate (1/256 VM slices) is untouched, and so is
the explicit collector in `devbench`.

### Hot decode (P3, `HOTDEC=1`)

The eight address modes that cover ~83 % of Mesa and ~96 % of the bench
each paid an indirect call through `dec[]`.  `HOTDEC` inlines their bodies
in a `switch` (same code as `libinterp/dec.c`, including the `R.t` copy of
the AXIMM mode) and falls back to `dec[]` for the rest.  The Dis
instruction count must not change.

### Code and metadata in DRAM (P4): not done

`Module.prog` is a `malloc` from the Dis pool, which is PSRAM; the
documented candidate is to copy it to DRAM at load.  QEMU has no cache
model, so the A/B is 0 % by construction -- this one needs the silicon and
is left in *Open*, with the plan (the DRAM bank is only 144 KB free and
the Mesa `prog` alone is ~134 KB, so it needs a real arena, not a
one-line move).

### Silicon roteiro (what only the board can answer)

Image: `out/flash-inferno-rootfs.bin` (16 MB, flash at 0x0; this erases
`/data`) -- built by the final `baseline.sh` run and left in the tree -- or,
keeping the data partition, only the two pieces:

```sh
esptool --chip esp32s3 --port /dev/cu.usbmodemXXXX --baud 921600 write_flash \
    0x10000  inferno-os/os/esp32s3/kernel.bin \
    0x410000 inferno-os/os/esp32s3/rootfs.img
```

Capture the UART at 115200 while doing this (`screen`/`picocom` to a file):

1. boot: note `perf: boot/3 ... ink1= ref1= late0=`, the `sensors:` line and
   the first `beat:` (`vm=`, `free=`, `gc=`);
2. the palm and cards 01..08 in sequence (tab centres at
   `x = 105 + 38*n`, `y = 228`, palm at `16,16`); each step should print one
   `mesa: toque ... total=` and one `epd: r#N ... total=`;
3. card 06, the "som" row at `200,52`: the `/data` write must come 3 s
   later, after the refresh, never before it;
4. card 08, the field at `100,52`, type `o` `i` and return: the partial of
   the field and the `sh` output;
5. leave it idle 5 minutes: `ref` and `draw` must not move (`vm` settles
   at 90-95 %);
6. run the pack below 15 % and tap: when the 10th partial of a run is
   reached, `power: bateria baixa (N%) -> parcial (limpeza adiada)` must
   appear instead of `epd: limpando o vidro` (no `part=0` grey full from the
   periodic cleaning);
7. send the log back.  A weak-battery reboot is still diagnosed by the
   bootloader line (`rst:0x1 (POWERON)`) at the top of the same log.

Nothing in this roteiro needs a rebuild: the image is the one the baseline
measured.

## Open

* **Silicon**: confirm the boot/tap numbers and the `IDLEGC`/`HOTDEC`
  deltas on the board -- flash the image and follow the *Silicon roteiro*
  above.  The QEMU clock is the host's, so the rates are relative, not
  predictive; the counts (`53,852,222` instructions, frame hash) are the
  invariants that must match anywhere.
* **Low battery in the field**: the guard was measured with `BQTEST`; the
  real BQ27220 path (and a brownout reboot with a weak pack) needs the
  device.  `docs/port-plan.md` has the flashing/script recipe.
* **QEMU host-main-loop stall**: rare, but it can waste a long run.  The
  baseline retries; the proper fix is in the GT911/panel device model
  (`qemu/patches/`), where the main loop stops processing the monitor
  after a synthetic touch while the vCPU keeps running.  Not diagnosed to
  the line yet.
* **Grey fulls, not empty fulls**: after the fix the only fulls in a
  sequence are the boot frame, card 07's L1 header and the periodic
  cleaning.  A truly identical frame is skipped by the byte-level hash
  (`skip=1`) and, as an explicit rule, by the `nchg=0` guard in
  `dorefresh()`; a no-change repaint no longer becomes a full.  Card 07
  and the return to the mesa still pay a grey full because the mono
  partial cannot write L1: the SSD1677 vendor LUT has no partial grey
  mode, so removing that one needs the panel (a new LUT experiment), not a
  policy change.  Measured on the targeted test: returning to the mesa
  with focus 06 changes ~18.2k-18.5k pixels, 10,394 of them to grey.
* **Idle heap growth**: with the delivery image idle, the live Dis block
  count keeps growing -- 3277 after 2 min, 3524 after 5 min, PSRAM free
  6431 -> 6367 KB -- while `ref` and `draw` stay flat and the idle GC runs
  its two rounds per 100 s.  It is not a failure in the windows measured,
  but a long overnight run is needed to tell a plateau from a leak.
* **Compose chrome** (~1.5 s on silicon for a full card) remains the
  largest single latency after the panel; caching each card's chrome is
  the next structural win (out of scope here).
