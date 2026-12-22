# Inferno for a bare ESP32-S31: console on USB-C (USB Serial/JTAG) and
# UART0, no display.  A board with more has its own directory, as
# ../metalio-plus.  Not yet run on a chip, only on an emulator; see
# docs/riscv.md.
#
#   make rootfs && make image     -> kernel.bin (IDF application image)
#   make flash [BOOTLOADER=file]  -> flash.bin (the whole flash)

ROOTEXCLUDE = dis/acme dis/acme.dis dis/wm fonts icons \
	dis/charon dis/charon.dis services

include esp32s31.mk
