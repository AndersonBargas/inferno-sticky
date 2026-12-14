# Baseline: the measured system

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
| memory | `dram_free/used/total_kb`, `psram_free/used/total_kb` | `beat`: `free=DRAM/PSRAM`, from `xbankfree()` (`xalloc.c`); totals from the boot line |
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

<!-- BEGIN REFERENCE TABLE -->
<!-- generated from out/baseline/REFERENCE/metrics.tsv; see the run id -->
<!-- END REFERENCE TABLE -->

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
each card switch completes in **0.4-0.8 s of QEMU time** (see
`tap_*_ms`), one partial refresh each; the only full refresh is card 07
(the four-tone card).  The 4-minute stall did **not** reproduce in ~30
runs.  What the session found instead, and fixed, is a class of silent
wedge:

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
   taps served**, `total` 360-830 ms -- the same range as the normal run.
   The rearm does not drop a touch in QEMU; on silicon its 1.4 s of
   `delay()` is the cost the user feels (docs/port-plan.md §82.4).
2. **cfgproc** (the `/data` write 3 s after a config change): tap card 06
   and its "som" row inside the sequence.  Measured: the toggle tap does
   its refresh (`part=1 nchg=174` in the field), `buttons: som ligado` and
   3 s later `datafs: config som=ligado` with the flash markers
   (`Pw<...>Wp<...>P`); the following taps are 660-830 ms.  The write does
   not block the UI (it runs in `cfgproc`, never in the paint path).
3. **`epdrefdone`** (the `lateinit` wait for the first refresh): in QEMU
   `df_ref1_late0_ms` is 0.3-0.4 ms, so the 45 s cap is never reached; the
   knob to force it would be an artificial delay, and the cap is already
   the safety net.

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

The QEMU clock is the host wall clock and the rates vary ±20 % with the
host load, so the *counts* are the deterministic signal: the Dis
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

### Idle GC (G3, `IDLEGC=1`)

`execatidle()` used to run up to three GC epochs every time the VM had
nothing to do, even with an unchanged heap.  With the gate the round only
runs when the pool activity changed (`poolactivity()` = nalloc+nfree) and
at most once a minute (~the InferNode rule); the boot gets one round
immediately.  The CPU-path gate (1/256 VM slices) is untouched, and so is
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
5. leave it idle 5 minutes: `ref` and `draw` must not move (`vm` may settle
   at 85-90 %);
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
* **Compose chrome** (~1.5 s on silicon for a full card) remains the
  largest single latency after the panel; caching each card's chrome is
  the next structural win (out of scope here).
