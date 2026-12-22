# Inferno for the ESP32-S31: console on USB-C (USB Serial/JTAG) and UART0,
# no display yet.  Not yet run on a chip, only on an emulator; see
# docs/riscv.md.
#
#   make rootfs && make image     -> kernel.bin (IDF application image)
#   make flash [BOOTLOADER=file]  -> flash.bin (the whole flash)

ROOTEXCLUDE = dis/acme dis/acme.dis dis/wm fonts icons \
	dis/charon dis/charon.dis services
ROOTFSMAX = 0xA00000
MACH_CFLAGS = -DHEAPLO=0x2f000000 -DHEAPHI=0x54000000
MACH_OBJ = machine.o psram.o conf.o rootfs-console.o rootfs-full.o

include ../riscv/riscv.mk

# esptool 5 or later knows the chip
ESPTOOL ?= esptool
image: kernel.bin
kernel.bin: kernel.elf
	$(ESPTOOL) --chip esp32s31 elf2image --flash-mode dio --flash-freq 80m \
		--flash-size 16MB -o $@ $<

# Without BOOTLOADER (built with ESP-IDF 6.1 or later) the image only boots
# on the emulator, told to skip it.
PART = python3 $(WS)/hostbuild/genparts.py partitions.csv
flash: kernel.bin
	$(PART) --bin partitions.bin
	$(ESPTOOL) --chip esp32s31 merge-bin -o flash.bin --pad-to-size 16MB \
		$(if $(BOOTLOADER),0x2000 $(BOOTLOADER)) 0x8000 partitions.bin \
		$$($(PART) --get factory --field offset) kernel.bin \
		$$($(PART) --get rootfs0 --field offset) rootfs.img
.PHONY: image flash
