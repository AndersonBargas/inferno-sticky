# Inferno for the Metalio E-Ink4 Plus (ESP32-S31, 4.7" e-paper): console,
# as in ../esp32s31, and the panel.  See docs/metalio-plus.md.
#
#   make rootfs && make image     -> kernel.bin (IDF application image)
#   make flash [BOOTLOADER=file]  -> flash.bin (the whole flash)

BOARDOBJ = board.o i2c.o gpio.o epd.o epdimg.o screen.o touch.o keys.o light.o \
	battery.o power.o idle.o
BOARD_CFLAGS = -DDISPLAY -DBOARDDEV=plusdevtab
MACHPORT = devdraw devpointer

include ../esp32s31/esp32s31.mk
