# RISC-V (RV32)

> **Resumo em português.** O kernel também roda em RISC-V de 32 bits.
> `os/riscv/` é a arquitetura, `os/qemu-rv32/` é a máquina de teste no QEMU
> e `os/esp32s31/` é o ESP32-S31 (o chip do Metalio E-Ink4 Plus). No QEMU o
> shell, a rede local e os testes funcionam. O código do ESP32-S31 compila e
> roda no emulador da Espressif (esp-emu), com a PSRAM, mas **ainda não rodou
> num chip**.

| Directory | What it is |
|---|---|
| `inferno-os/Inferno/riscv/include/` | `u.h`, `lib9.h`, `ureg.h` |
| `inferno-os/os/riscv/` | the architecture: entry, traps, context switch (`l.S`, `trap.c`), tick, console, boot, and `riscv.mk`, the whole build |
| `inferno-os/os/qemu-rv32/` | QEMU's `virt`: 16550, CLINT, everything in RAM |
| `inferno-os/os/esp32s31/` | ESP32-S31: USB Serial/JTAG and UART0, SYSTIMER, CLIC, flash window (`machine.c`), PSRAM (`psram.c`), GPIO and I²C for the boards, and `esp32s31.mk`, their build |
| `inferno-os/os/metalio-plus/` | Metalio E-Ink4 Plus, a board with that chip: [`metalio-plus.md`](metalio-plus.md) |

`ramfs.c`, `klog.c`, `rootsel.c`, `modtab.c` and the libmath glue are the ones
in `os/esp32s3/`: the build links them into `shared/`, where they find the
headers of the machine being built.  Nothing in `os/esp32s3/` changes for it.

## Build and test

The toolchain is Espressif's `riscv32-esp-elf`; `RISCV` is the prefix of its
commands, if it is not in the `PATH` or under `IDF_TOOLS_PATH`.

```sh
STEPS="limbo headers" ./scripts/build-all.sh
export RISCV=/path/to/riscv32-esp-elf/bin/riscv32-esp-elf-
./scripts/smoke-riscv.sh              # needs qemu-system-riscv32

cd inferno-os/os/qemu-rv32            # or by hand
make rootfs && make -j8
qemu-system-riscv32 -M virt -m 256M -bios none -nographic -kernel kernel.elf \
	-device loader,file=rootfs.img,addr=0x88000000,force-raw=on
```

`make POOLKB=n` builds the QEMU kernel with only n KB for the allocator, to
try what the chip has without PSRAM.  A kernel that finds less than 4 MB makes
the shell its init and leaves `/net` empty.

The ESP32-S31 runs on Espressif's
[esp-emu](https://github.com/espressif/esp-emulator) (1.6.0 here):

```sh
./scripts/smoke-s31.sh                # needs esp-emu and esptool 5.7

cd inferno-os/os/esp32s31             # or by hand
make rootfs && make -j8 image && make flash
esp-emu --chip esp32s31 --firmware flash.bin --skip-rom --skip-bootloader
```

With `BOOTLOADER=bootloader.bin` (both commands take it) the flash image has
the second stage bootloader at 0x2000, as a board needs, and the emulator
boots through the mask ROM without the two `--skip` options.  Any ESP-IDF
6.1 or later project for the esp32s31 builds one (`idf.py bootloader`; flash
DIO, 80 MHz, 16 MB).

## What a machine provides

`machine.c`, declared in `os/riscv/fns.h`: `machearly`, `machmem`,
`machputc`/`machflush`/`machgetc`, `machus`, `machtimerinit`, `machintr`,
`machrandom`, `machreboot`, `machrootfs`.  With them, `mem.h`, `linker.ld` and
a `Makefile` that sets `MACH_OBJ` and the bounds of the Dis heap
(`HEAPLO`/`HEAPHI`, `include/interp.h`).  A board of the ESP32-S31 is a
directory that sets `BOARDOBJ` and includes `../esp32s31/esp32s31.mk`; its
`boardinit()` runs in the first process.

## Notes on the architecture

- Machine mode, one hart, no MMU.  A trap saves its frame on the stack of the
  interrupted process.
- `trapdrop()` in `l.S`: a CLIC core keeps its interrupt level until `mret`, so
  before the clock tick switches process it does an `mret` to level 0.
  Otherwise the next process would never see a tick.  QEMU's `virt` has no
  CLIC: there the code runs, but the effect is not tested.
- A nil reference in Limbo is a load or store near address 0.  `trap.c` turns
  it into the Dis exception.  That needs precise bus errors, which on the S31
  have to be asked for (`MHINT.SBE`).
- The FPU is off.  Dis reals are doubles, which it does not do: they are
  libgcc's soft-float.
- No JIT: `nojit.c` leaves every module to the interpreter.

## ESP32-S31: what is missing

- **A first boot on a chip.**  On the emulator the image goes through the mask
  ROM, ESP-IDF's bootloader and up to the shell, and restarts.
- PSRAM on a chip.  `psram.c` follows ESP-IDF's driver, and on the emulator
  it leaves the controller, pad and clock registers as an ESP-IDF program
  does (it uses no interrupt of theirs).  What an emulator cannot show is the signal: whether the 1.8 V
  regulator, the 400 MHz PLL and the DQS tuning work on the board.  The boot
  says `psram: 16 MB, ok`, or why not; a word per cache line is tested.
  Without it the SRAM leaves about 370 KB: the shell, `ps` and `date` run,
  but a pipeline such as `ls | wc` runs out of memory.
- Flash writes, so `/data` is empty and nothing persists.
- On the Metalio E-Ink4 Plus, everything but the panel and touch: keys,
  front light, 4G, camera, battery.
