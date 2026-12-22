# RISC-V (RV32)

> **Resumo em português.** O kernel também roda em RISC-V de 32 bits.
> `os/riscv/` é a arquitetura, `os/qemu-rv32/` é a máquina de teste no QEMU
> e `os/esp32s31/` é o ESP32-S31 (o chip do Metalio E-Ink4 Plus). No QEMU o
> shell, a rede local e os testes funcionam. O código do ESP32-S31 compila e
> gera a imagem, mas **ainda não rodou num chip**: nenhum emulador o simula.

| Directory | What it is |
|---|---|
| `inferno-os/Inferno/riscv/include/` | `u.h`, `lib9.h`, `ureg.h` |
| `inferno-os/os/riscv/` | the architecture: entry, traps, context switch (`l.S`, `trap.c`), tick, console, boot, and `riscv.mk`, the whole build |
| `inferno-os/os/qemu-rv32/` | QEMU's `virt`: 16550, CLINT, everything in RAM |
| `inferno-os/os/esp32s31/` | ESP32-S31: USB Serial/JTAG and UART0, SYSTIMER, CLIC, flash window |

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

`make POOLKB=n` builds the QEMU kernel with only n KB for the allocator and
without the IP stack, to try what the chip has without PSRAM.

## What a machine provides

`machine.c`, declared in `os/riscv/fns.h`: `machearly`, `machmem`,
`machputc`/`machflush`/`machgetc`, `machus`, `machtimerinit`, `machintr`,
`machrandom`, `machreboot`, `machrootfs`.  With them, `mem.h`, `linker.ld` and
a `Makefile` that sets `MACH_OBJ` and the bounds of the Dis heap
(`HEAPLO`/`HEAPHI`, `include/interp.h`).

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

- **A first boot.**  The register addresses come from ESP-IDF v6.1's headers;
  `esptool image-info` accepts the image and its segments follow the rules of
  the second stage bootloader.  Nothing beyond that is checked.
- The second stage bootloader, built with ESP-IDF 6.1 or later, goes at
  0x2000; the partition table is `os/esp32s31/partitions.csv`.  There is no
  script for the flash image yet.
- PSRAM.  The SRAM alone leaves about 375 KB.  In QEMU, with that much, the
  shell, `ps`, `date` and `ls` run, but a pipeline such as `ls | wc` runs out
  of memory.
- Flash writes, so `/data` is empty and nothing persists.
- Everything on the board: panel, touch, front light, 4G, camera, battery.
