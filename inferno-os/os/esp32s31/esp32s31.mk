# The ESP32-S31 part of the build, included by a board's Makefile (this
# directory's is the bare chip).  The board sets BOARDOBJ, its objects, and
# may set BOARD_CFLAGS and what ../riscv/riscv.mk takes.

S31 := $(abspath ../esp32s31)
ROOTFSMAX = 0xA00000
LDSCRIPT = $(S31)/linker.ld
MACH_CFLAGS = -DHEAPLO=0x2f000000 -DHEAPHI=0x54000000 $(BOARD_CFLAGS)
MACHDIR = $(S31)
MACH_OBJ = machine.o psram.o conf.o rootfs-console.o rootfs-full.o $(BOARDOBJ)

include ../riscv/riscv.mk

%.o: $(S31)/%.c
	$(CC) $(CFLAGS) -c $< -o $@

# esptool 5 or later knows the chip
ESPTOOL ?= esptool
image: kernel.bin
kernel.bin: kernel.elf
	$(ESPTOOL) --chip esp32s31 elf2image --flash-mode dio --flash-freq 80m \
		--flash-size 16MB -o $@ $<

# Without BOOTLOADER (built with ESP-IDF 6.1 or later) the image only boots
# on the emulator, told to skip it.
PART = python3 $(WS)/hostbuild/genparts.py $(S31)/partitions.csv
flash: kernel.bin
	$(PART) --bin partitions.bin
	$(ESPTOOL) --chip esp32s31 merge-bin -o flash.bin --pad-to-size 16MB \
		$(if $(BOOTLOADER),0x2000 $(BOOTLOADER)) 0x8000 partitions.bin \
		$$($(PART) --get factory --field offset) kernel.bin \
		$$($(PART) --get rootfs0 --field offset) rootfs.img
.PHONY: image flash
