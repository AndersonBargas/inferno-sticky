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
python3 scripts/soak-qemu.py --minutes 120      # what the CI run does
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
| Charon and Chess, started as the menu's Apps > entries start them (`app <name>`), left 12 s, killed | an app's own Dis tree joined after `/dis`; Charon lays out its start page; Chess loads its 955 KB of weights |
| Close, 20 s of rest, then `ps`, `/dev/memory`, `/dev/memtags` and `/dev/memarenas` | the reading |

Virgil takes `go <page>`, `back`, `up`, `down`, `close` and `wall <n>|none`
on `/chan/virgil` for this, so the test does not depend on where the tiles
are. The pages that need the network (Wi-Fi scan, Updates, Get apps) are
left out: QEMU has no radio.

Before the first round the script writes 300 lines to the console. The Log
window keeps the last 256 lines of the kernel console, the script itself
writes there, and a line costs about 250 bytes of `main`: without the fill
the Log would still be filling up during the judged rounds.

### Charon and Chess

The two come from Virgil's catalog (`apps/`), not from the system image, and
QEMU has no microSD card and no network to install them from. Neither `/tmp`
(1 MB in all) nor `/data` (256 KB a file) takes Chess's weights. So
`scripts/mksoakimage.sh` builds the same system with the two apps in the
root FS, where a card would hold them (`/n/sd/apps/<name>`), and the kernel
that goes with that root FS (a kernel mounts only the image it was built
with):

```sh
. ./scripts/env.sh
./scripts/mksoakimage.sh                 # after build-all.sh: out/soak-image/flash.bin
./scripts/soak-qemu.py --img out/soak-image/flash.bin
```

In any other image the two steps say `soak: skip <name>`, do nothing, and
the report says they were not run. With `--need-apps`, which the
workflow passes when it builds this image, a missing app fails the run. The sources of the kernel are the same;
the root FS is 1.3 MB larger, and the tables of the root FS in RAM with it.

### A round without the JIT

Every fourth round (`--plain N`, 0 for none) runs with `echo 0 > /dev/jit`:
the modules loaded in it are interpreted, and compiled again from the next
round on (docs/dis-jit.md). The modules that never unload (the shell, `wm`,
the toolbar) stay compiled. It is the same round, so its reading counts in
the verdict like any other; `samples.csv` says which rounds they were
(`jit` 0).

## What is read

From the kernel's `beat:` line (every 5 s on the UART; the lowest of the
rest period) and from `/dev/memory` and `ps` at the end of the round:

| reading | meaning |
|---|---|
| in use | bytes in use in the `main`, `heap` and `image` pools |
| handed out | what the allocator has handed to the pools and the kernel, SRAM + PSRAM. A pool gives back only an arena that is wholly free, so fragmentation shows here and not in "in use" |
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
- **in use** climbs more than `--max-growth` (256 KB) over the run (that
  slope times the number of rounds);
- **handed out** climbs more than `--max-handed` (1024 KB) over the run.
  The limit is wider because the `main` pool fragments at first: in a run
  of 16 rounds its arenas went from 1.7 to 2.3 MB over the first eight
  rounds, with 1.3 MB in use all along, and stayed there;
- there are more **processes** at rest in the last round than in the first
  judged one (the report names the modules that are new);
- a program **exited on its own** before the script killed it;
- the log has a panic, a Dis exception, `out of memory`, or the console
  loop stalled (`beat: ALERT the console loop ...`);
- the script says nothing for `--stall` seconds (120): the system hung;
- fewer than three rounds were judged.

The slope is used, and not last minus first, because the collector leaves
the heap a few KB up or down from round to round.

## What holds the arenas

After `/dev/memtags` each reading has `/dev/memarenas` (in `uart.log`, after
the line `soak: arenas`): one line per arena of the `main` and `small`
pools, with its address, size, bytes and blocks in use and its largest free
block. An arena less than half in use also lists the callers with most
bytes there, as `pc:bytes:blocks`. That is what tells a pool that grows
because something leaks from one that grows because a few long-lived
blocks are spread over arenas it cannot give back.

The kernel's `malloc` keeps blocks of up to 256 bytes in the `small` pool,
gives each block of 4 KB or more an arena of its own (returned when the
block is freed), and leaves the rest in `main`; `/dev/memory` shows `main`
and `small` as one line.

## Who allocated what grew

`/dev/memtags` lists the blocks of `main` by the caller of `malloc`. The
report compares the first judged round with the last and lists the callers
whose blocks grew, largest first, with the function when
`xtensa-esp32s3-elf-addr2line` is on the PATH and `kernel.elf` is next to
the image (`--elf` otherwise; in CI the table has the addresses only, and
`kernel.elf` is in the `images` artifact of the `ci` run):

```
| pc | bytes | blocks | a round | function |
| 0x42063e7e | +55936 | +874 | +9323 | tktnewitem (libtk/textu.c:27) |
| 0x42063ed6 | +27968 | +437 | +4661 | tktnewline (libtk/textu.c:44) |
| 0x4206501e | +19584 | +204 | +3264 | tktsplititem (libtk/textu.c:505) |
```

That table is from the first use of the test, 22 December 2026: 35 KB a
round in `main` with no process left over. Text items and lines of a Tk
text widget, one line more for every line the kernel printed: the Log
window, which kept 1024 lines. It was not a leak, it would have stopped at
about 260 KB, but it took hours to get there. The Log now keeps 256 lines.

The tag is the function that called `malloc`, one level up. A wrapper that
everything goes through hides who asked, so `tkmkname` tags its block with
its own caller. That is how the second find of that day came out, 13 blocks
of 64 bytes a round under `tkparse`: Tk's `focus` command parsed the window
name into a list and never freed it (`libtk/ebind.c`, as in the stock
Inferno), one block lost for every `focus .w`.

The third find was the test itself. Two hours in CI, 29 rounds, passed
with 1.2 KB a round still climbing in the same three callers: the shell
window the script runs in, where every round left five lines (`sh: 2118
"WmAbout":killed`, acme's complaint about the plumber). `wm/sh` kept 2000
lines, up to 500 KB a window; it keeps 600 now, and the script's output
goes to the console.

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
requests. For now it runs only by hand, on any branch: Actions, soak, Run
workflow, with the minutes (120 by default), the growth limit and whether
Charon and Chess take part (yes by default). It tests the commit of the
newest green `ci` run of the branch, with the QEMU from the cache. With the
apps it builds the image of `scripts/mksoakimage.sh` from that commit (about
five minutes, with the toolchain `ci` caches); without them it builds
nothing and takes the `images` artifact of that `ci` run.
While the `ci` of the newest commit of the branch is
still running, the workflow stops at once and says so: run it again when
that `ci` is green.

The nightly run is written and switched off (the `schedule` lines of the
workflow are comments). With it on, the test runs on master at 02:23 in
Brasília, but only when master has a commit that an earlier nightly run did
not test, and GitHub mails a failed run to whoever last changed the
workflow.

## Limits

- QEMU has no radio, no battery gauge and no real panel timing: leaks in the
  Wi-Fi path, in sleep and in the drivers of the sensors do not show here.
- Programs are killed, not closed with their own button (Virgil is the
  exception: `close` is its Close button). [`closetest.md`](closetest.md)
  covers the buttons.
- The apps of the catalog (Charon, chess, ...) are not in the image and are
  not opened.
