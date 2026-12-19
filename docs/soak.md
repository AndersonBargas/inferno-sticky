# Soak test

The smoke test boots the image, taps a few things and stops after a minute
and a half. The crashes of December 2026 were all memory that went away a
little at a time: a kernel leak on every file lookup that fails, Virgil's
Board page rebuilding its widgets every second, the wallpaper decoder. None
of that shows in ninety seconds. The soak test keeps the same image running
in QEMU for hours, repeats one round of use over and over, reads the memory
with everything closed at the end of each round, and fails when the readings
climb.

```sh
python3 scripts/soak-qemu.py --minutes 120      # what the nightly run does
python3 scripts/soak-qemu.py --rounds 6         # about 25 minutes
python3 scripts/soak-qemu.py --rounds 8 --steps board   # one step only
```

It needs `out/reterminal-sticky/flash.bin` (`scripts/build-all.sh`) and the
patched QEMU (`qemu/build.sh`), like the smoke test. It works on a copy of
the image, because the round writes to `/data`.

## One round

About four minutes. The harness opens a shell window from the start menu,
types `scripts/soak-cycle.sh` (Inferno `sh`) into `/tmp/soak` through it and
runs it there. The script says where it is on the kernel console, in lines
that start with `soak:`, and the harness follows them on the UART.

| step | what it exercises |
|---|---|
| `wm/memory`, `wm/todo`, `wm/about-orig`, `wm/sh`, `acme`: opened, left 12 s, killed by process group | loading and unloading Dis modules, windows and images created and freed, the path the menu's "kill" takes |
| keyboard button, then its hide key (taps) | `wm/keyboard`, docking |
| tray tap opens Virgil; the script walks Theme, Scale, Power, Charger, Sound, Time zone and Apps through `/chan/virgil` | page rendering |
| Board page for 30 s | the page that rereads `/dev` every second |
| Wallpaper page: first picture, second picture, none | the decoder and the cache |
| Close, 20 s of rest, then `ps` and `/dev/memory` | the reading |

Virgil takes `go <page>`, `back`, `up`, `down`, `close` and `wall <n>|none`
on `/chan/virgil` for this, so the test does not depend on where the tiles
are. The pages that need the network (Wi-Fi scan, Updates, Get apps) are
left out: QEMU has no radio.

## What is read

From the kernel's `beat:` line (every 5 s on the UART; the lowest of the
rest period) and from `/dev/memory` and `ps` at the end of the round:

| reading | meaning |
|---|---|
| in use | bytes in use in the `main`, `heap` and `image` pools |
| handed out | what the allocator has handed to the pools and the kernel, SRAM + PSRAM. Pools never give chunks back, so this only goes up: fragmentation shows here before it shows in "in use" |
| live blocks | blocks allocated in the pools |
| processes | lines of `ps` |
| vm idle, cpu | the `vm=` and `cpu=` figures of the beat (share of time the Dis VM was idle; CPU in use, in kernels that print it), recorded in `samples.csv` only |

## The verdict

The first rounds (`--warmup`, 2) are left out: modules load for the first
time, the wallpaper cache is written, pools take their first chunks. Over
the rest, the test fails when:

- **in use** climbs more than `--max-slope` (8 KB) a round, the least-squares
  slope over at least four judged rounds: a steady leak fails a short run
  too;
- **in use** or **handed out** climbs more than `--max-growth` (256 KB) over
  the run (that slope times the number of rounds);
- there are more **processes** at rest in the last round than in the first
  judged one (the report names the modules that are new);
- a program **exited on its own** before the script killed it;
- the log has a panic, a Dis exception, `out of memory`, or the console
  loop stalled (`beat: ALERT the console loop ...`);
- the script says nothing for `--stall` seconds (120): the system hung;
- fewer than three rounds were judged.

The slope is used, and not last minus first, because the collector leaves
the heap a few KB up or down from round to round.

## Files

In `out/soak/` (the `soak` artifact in CI):

| file | |
|---|---|
| `report.md` | the verdict and the table (also the run's summary page) |
| `samples.csv` | one line per round: pools, allocator, blocks, processes, vm idle |
| `ps-first.txt`, `ps-last.txt` | the processes at rest in the first and last round |
| `uart.log` | everything the kernel printed |
| `final.png` | the screen when it stopped |

To find a cause, start from the pool that climbs (`main`: kernel structures
and Dis code; `heap`: Limbo objects; `image`: windows and pictures), then
narrow the round with `--steps`: the default is `memory todo about shell
editor keyboard virgil`, and `pages`, `board` and `wallpaper` are the three
parts of `virgil`, each with its own open and close (`nothing` is a pause).
`--hold`, `--board` and `--settle` change the times.

## In CI

`.github/workflows/soak.yml`, not part of `ci`: it does not run on pull
requests. It runs every night on master (02:23 in Brasília, 120 minutes),
but only when master has a commit that an earlier nightly run did not
test: otherwise the run ends in seconds, skipped. It also runs by hand on any branch: Actions, soak, Run workflow, with the minutes
and the growth limit. It builds nothing: it takes the `images` artifact of
the newest green `ci` run of the branch and the QEMU from the cache.
GitHub mails a failed nightly run to whoever last changed the workflow.

## Limits

- QEMU has no radio, no battery gauge and no real panel timing: leaks in the
  Wi-Fi path, in sleep and in the drivers of the sensors do not show here.
- Programs are killed, not closed with their own button (Virgil is the
  exception: `close` is its Close button).
- The apps of the catalog (Charon, chess, ...) are not in the image and are
  not opened.
