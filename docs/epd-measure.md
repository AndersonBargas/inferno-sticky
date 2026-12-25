# Measuring the e-ink refresh

Two tools: `scripts/epdstats.py` reads the `epd: r#N` lines of a UART log,
and `scripts/epdbench.sh` builds an image that draws the same scenes at the
same times on every run, so two kernels can be compared.

## Reading a log

```
python3 scripts/epdstats.py uart.log              # summary
python3 scripts/epdstats.py --table uart.log      # and one line per refresh
python3 scripts/epdstats.py --compare before.log after.log
python3 scripts/epdstats.py --strict uart.log     # exit 1 on a bad record
```

P50, P95, P99 and the number of samples come for each phase, with partial and
full refreshes apart:

| Phase | From | What it is |
|---|---|---|
| `draw` | `draw=` | first to last flush of the image: the program drawing |
| `coalesce` | `wait=` | last flush to the start of the refresh: the quiet window |
| `prep` | `prep=` (`hash=` in old logs) | copy of the frame, in 2-bit levels, and compare |
| `init` | `init=` | reset and fills of the controller |
| `build` | `p0`/`p1` `b=` | the rows of the two planes |
| `spi` | `p0`/`p1` `s=` | sending them; the hash of each row is inside |
| `wave` | `wave=` | BUSY high: the waveform, the physical part |
| `off` | `off=` | high voltage off, when the refresh does it |
| `sync` | `sync=` | second plane rewritten; only in logs older than 63.9 |
| `total` | `total=` | the refresh, from `prep` to `sync` |
| `latency` | sum | first flush to the image on the glass |

`total` does not include `draw` and `coalesce`: a longer quiet window shows in
`coalesce` and `latency`, never in `wave`. A refresh nobody drew for (the clean
of a quiet screen, `dirty=0`) has none of the three.

Percentiles are nearest-rank, always one of the samples; with fewer than 100
of them P99 is the maximum.

The summary also has the reasons (`why=`), changed pixels, cleans and
reinforcing partials, and the refreshes skipped. The kernel prints the first
three skips of a boot and then one in 100, so that count is a minimum.

A record that is cut, garbled or missing one of its lines is counted and
shown, never dropped in silence. The fields are read by name, so logs of older
kernels work, and so will a new field. `scripts/test-epd.sh` runs the driver's
own output through `--strict`, so a change of format that the parser cannot
read fails in CI.

Refreshes in different conditions are never averaged together: the target,
the screen scale, the CPU clock and the workload each make a separate block,
and `--compare` only puts equal blocks side by side.

## The workload

`inferno-os/appl/bench/epdbench.b` is the init of its own image: no window
system, clock or network draws anything else. Each round (about 80 s) has
pages of text, single letters, a menu that opens and closes, a burst of 40
lines, grey bars, an unchanged page, a quiet pause and a clean. The steps
follow the clock, not the panel, so a slower kernel gets the same drawings at
the same moments.

```
LABEL=before ./scripts/epdbench.sh image    # out/epdbench/before.bin
LABEL=after  ./scripts/epdbench.sh image    # the same, with the change
```

Flash each one at 0x0, save its UART log up to `epdbench: end`, and compare.
**The image covers the whole flash: it erases `/data`.** Back it up first, and
flash the normal image afterwards.

`SCALE=1|2`, `POWER=saver|balanced|performance`, `ROUNDS=n` and `FLAGS="..."`
choose the conditions; one run is one scale and one profile. The log records
them:

```
epdbench: conf v=1 rounds=3 label=before rev=be3ed30b30c7 flags=EPDPARTIAL=1 ...
epdbench: run v=1 scale=2 screen=400x240 profile=balanced cpu=160 ...
epdbench: panel scale 2; dither on; reinforce 4; maxwait 500;
epdbench: battery ...
```

The default flags are those of the release without the radios. The low
battery guard postpones cleans, so run with the battery charged.

## QEMU

`./scripts/epdbench.sh qemu` runs the same image in the patched QEMU and
prints the summary. It answers whether the refreshes are the right ones: how
many, of which kind, why, and how many pixels. Its times are not a measure:
the waveform is a fixed delay (300 ms partial, 1200 ms full; the glass takes
about 480 and 1220) and the rest is the speed of the host. `epdstats.py`
labels every block `panel`, `qemu` or `model` (the host test
`scripts/test-epd.sh`) and refuses to compare one with another.
