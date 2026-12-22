# Inferno for the ESP32-S31: console on USB-C (USB Serial/JTAG) and UART0,
# no display yet.  Not yet run on a chip; see docs/riscv.md.
#
#   make rootfs && make image     -> kernel.bin (IDF application image)

# With the SRAM alone, sysinit does not leave the shell room to run
# anything: the shell is the init until there is PSRAM.
INITMOD ?= /dis/sh.dis

ROOTEXCLUDE = dis/acme dis/acme.dis dis/wm fonts icons \
	dis/charon dis/charon.dis services
ROOTFSMAX = 0xA00000
MACH_CFLAGS = -DHEAPLO=0x2f000000 -DHEAPHI=0x54000000 -DSMALLMEM=1
MACH_OBJ = machine.o conf.o rootfs-console.o rootfs-full.o

include ../riscv/riscv.mk

# esptool 5 or later knows the chip
ESPTOOL ?= esptool
image: kernel.bin
kernel.bin: kernel.elf
	$(ESPTOOL) --chip esp32s31 elf2image --flash-mode dio --flash-freq 80m \
		--flash-size 16MB -o $@ $<
.PHONY: image
