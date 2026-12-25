# Memory-system performance on the Sticky

> **Resumo em português.** O silício roda ordens de grandeza mais devagar que
> o QEMU (fontes: ~30 ms no QEMU, 21,5 s no aparelho, §82.5 do
> `port-plan.md`), e o QEMU não modela cache, flash nem PSRAM. Esta rodada
> ataca o sistema de memória com quatro mudanças, cada uma com uma flag para
> desligar e comparar no vidro: `DRAMSTACK` (pilhas de kernel na DRAM
> interna), `CACHEBIG` (I-cache 32 KB e D-cache 64 KB com linha de 64 B),
> `IRAMHOT` (laço do Dis, decode, heap/GC, alocador e memdraw na IRAM) e o
> bootloader em QIO (`scripts/mkbootloader.sh qio` + `FLASHMODE=qio`). No
> QEMU o quadro e a contagem de instruções do Dis são idênticos ao master;
> o ganho de tempo só o silício mede (roteiro no fim).

## Why the memory system

- `xalloc` is first fit over holes sorted by address. The PSRAM (bank 1,
  `0x3C800000`) sits below the DRAM (bank 0, `0x3FC88000`), so the PSRAM
  always won: the delivery baseline reports **DRAM used 0 KB of 144 KB**.
  Kernel stacks, `Proc`, the Dis heap and Tk all lived in PSRAM at 40 MHz.
- `l.s` configured the caches at their minimum (I 16 KB, D 32 KB, 32 B
  lines) although the SRAM for I 32 KB / D 64 KB was already outside the
  image (IRAM starts at `0x40378000`, the pool stops at `0x3FCF0000`).
- All code executed in place from flash; the only IRAM was the 4 KB boot
  trampoline. The Dis loop, the 256 decode functions, `poolalloc` and
  memdraw competed for a 16 KB I-cache refilled over a DIO bus.
- The flash ran in DIO although the W25Q256 supports QIO.

## What changed

| flag (default) | where | what |
|---|---|---|
| `DRAMSTACK=1` | `port/xalloc.c` (`xallocbank0`), `port/proc.c`, `mem.h` | kernel stacks (8 KB, never freed) come from bank 0 first, keeping `KSTACKDRAMRES` (16 KB) of DRAM free; then the old `smalloc` path |
| `CACHEBIG=1` | `l.s`, `Makefile` (`--defsym`), `psram.c` | I-cache 32 KB/8 ways/32 B, D-cache 64 KB/8 ways/64 B. `cacheinvalidate()` now counts items of `DCACHELINE` bytes (the ROM counts lines, not 32-byte units) |
| `IRAMHOT=1` | `linker.ld` (`.iram.hot`), `iramhot.in` | ~43 KB of hot objects in IRAM: `xec`, `dec`, `heap`, `gc`, `string`, `alloc`, `taslock`, `qlock`, `libmemdraw/draw`, `memmove`, `memset`, `memcmp`. `.dramro` now starts after the D alias of the last IRAM byte, so DRAM and IRAM never overlap |
| `FLASHMODE=qio` (mkflash) | `scripts/mkbootloader.sh`, `scripts/mkflash.sh` | IDF bootloader built with `CONFIG_ESPTOOLPY_FLASHMODE_QIO=y`: it sets the QE bit and puts SPI0 in QIO before jumping to the app. Image headers stay `dio`, as IDF writes them |

Each `=0` restores the previous behaviour, so the A/B is one rebuild.

`memmove`, `memset` and `memcmp` (`libkern`) work a word at a time (issue
#157); `memcmp` only when both sides have the same alignment. CPU cycles on
the Sticky (2026-12-24, one boot, each figure the least of 5 runs):

| case | bytes at a time | words | change |
|---|---|---|---|
| PSRAM, 98304 bytes: move | 1,424,025 | 962,485 | -32% |
| move, different alignments | 1,429,370 | 972,755 | -32% |
| move down, overlapping | 1,405,891 | 619,041 | -56% |
| set | 722,765 | 618,329 | -14% |
| cmp | 1,391,174 | 664,142 | -52% |
| PSRAM, 4 bytes: move | 63 | 82 | +19 cycles |
| DRAM, 4 bytes: move | 77 | 79 | +2 cycles |
| set, 4 bytes | 52 | 57 | +5 cycles |

At 1024 aligned bytes the three are 8 to 13 times faster, in DRAM and in
PSRAM; `memcmp` of 98304 bytes with different alignments is 0.4% slower.
A 4-byte move with different alignments now takes 90 cycles in PSRAM and 95
in DRAM.

To measure again, build with `MEMTEST=1`: at boot the kernel checks the
three against the byte loops and prints the cycles of both (`memtest:`
lines, `os/esp32s3/memtest.c`). In QEMU those times mean nothing.

What `memimagedraw` spends (issue #153), counted in QEMU on 2026-12-24 with
the deterministic clock (`ICOUNT=2`, so these compare instructions, not
time; the caches and the PSRAM are not in them). Opening the shell, the
keyboard, About and Virgil once, with an `ls` or two, made 5,600 drawings:

| drawing | how many | relative cost of one |
|---|---|---|
| letter on the screen, 7x11 | 2,526 | 310 |
| fill, 57x14 | 2,250 | 358 |
| letter to the font's cache, 7x11 | 441 | 3,052, now 275 |
| the same, 14x20 | | 6,430, now 422 |

Fills and copies between equal formats were already `memset` and `memmove`.
The letter on its way to the cache (1 bit to 1 bit, at different bit
offsets) went through `alphadraw`, pixel by pixel, and by these figures cost
more than all the letters drawn on the screen; now `memoptdraw` copies it a byte at a
time. Left as they were: the letters on the screen (a loop that skips the
zero bits gained 3% at 14x20 and lost 2% at 7x11), and icons, pictures and
masks of 8 bits, which cost more per pixel but are few.

To measure on the chip, build with `DRAWTEST=1`: at boot the kernel prints
the cycles of each (`drawtest:` lines, `os/esp32s3/drawtest.c`), the letter
to the cache also the way it was done before ("pixel by pixel").

DRAM budget with everything on (delivery image, QEMU): DRAM bank 104 KB
(the 40 KB difference is the IRAM code), 81 KB used by ten kernel stacks,
23 KB free.

## QEMU A/B (functional gate only)

`./scripts/baseline.sh --quick`, master `1e3366f` vs this branch, same host:

| | master | branch |
|---|---|---|
| frame hash (`click.png`) | `5b1a4a2c…` ok | `5b1a4a2c…` ok |
| `bench_instr_total` | 53,852,222 | 53,852,222 |
| first refresh hash `epd: r#1` | `05cdb2cd/13b03ec5` | same |
| DRAM used | 0 KB | 81 KB |
| PSRAM used | 1634 KB | 1569 KB |

QEMU does not model the caches, flash or PSRAM latency, so its timings say
nothing about this change. The QIO bootloader also boots in QEMU
(`Enabling QIO for flash chip`), but QEMU's SPI0 model does not switch
mode, so only silicon tests the read path.

## Silicon roteiro

1. Baseline: flash master and save the console log of boot + a few taps
   (`perf: boot`, `mesa: toque`, `epd:`), plus `bench.dis` (`DISPROF=1`).
2. Flash this branch with the same flags (DIO bootloader) and repeat.
3. If it does not boot, rebuild with `CACHEBIG=0`, then `IRAMHOT=0`, then
   `DRAMSTACK=0`, one at a time, to find the culprit.
4. QIO: `./scripts/mkbootloader.sh qio && FLASHMODE=qio ./scripts/mkflash.sh`.
   The bootloader line `SPI Mode : QIO` confirms it. Then check that `/data`
   writes still work (`flashwr.c` drives SPI1 with user commands; the QIO
   switch also touches SPI1's read mode).

## Risks to watch on the glass

- **D-cache 64 B lines**: any code that assumed 32-byte lines when
  invalidating or writing back PSRAM. `cacheinvalidate()` is the only such
  path found (`psram.c`, used by `flash.c`).
- **IRAM is 32-bit access only**: code is fine and literals are read with
  `l32r`; a byte load from an IRAM address would fault (`LoadStoreError`).
  `.rodata` stays in `.dramro`.
- **QIO + PSRAM init**: `psram.c` reconfigures SPI1 for the OPI PSRAM
  commands; SPI0 (the cache path) is not touched.
