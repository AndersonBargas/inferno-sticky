# Inferno for QEMU's `virt' machine, RV32: the test bed of ../riscv.
#
#   make rootfs && make
#   qemu-system-riscv32 -M virt -m 256M -bios none -nographic \
#	-kernel kernel.elf -device loader,file=rootfs.img,addr=0x88000000,force-raw=on

# no display: no window system, so sysinit runs the shell
ROOTEXCLUDE = dis/acme dis/acme.dis dis/wm fonts icons \
	dis/charon dis/charon.dis services
MACH_CFLAGS = -DHEAPLO=0x80000000 -DHEAPHI=0x82000000
MACH_OBJ = machine.o conf.o rootfs-console.o rootfs-full.o

# make POOLKB=n: leave only n KB to the allocator (352 is about what the
# ESP32-S31 has with its SRAM alone)
ifdef POOLKB
MACH_CFLAGS += -DPOOLKB=$(POOLKB) -DSMALLMEM=1
endif

include ../riscv/riscv.mk
