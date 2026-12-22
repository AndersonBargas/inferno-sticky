# Inferno for the Metalio E-Ink4 Plus (ESP32-S31, 4.7" e-paper): console,
# as in ../esp32s31, and the panel.  See docs/metalio-plus.md.
#
#   make rootfs && make image     -> kernel.bin (IDF application image)
#   make flash [BOOTLOADER=file]  -> flash.bin (the whole flash)

BOARDOBJ = board.o i2c.o gpio.o epd.o epdimg.o screen.o touch.o keys.o light.o \
	battery.o power.o idle.o uart.o modem.o
BOARD_CFLAGS = -DDISPLAY -DBOARDDEV=plusdevtab -DETHER=modemlink
MACHPORT = devdraw devpointer
MACHSHARED = devether

include ../esp32s31/esp32s31.mk

# The emulator has only UART0 and 1: MODEMUART=1 is for its tests.
MODEMUART ?= 2
.modemuart: FORCE
	@echo '$(MODEMUART)' | cmp -s - $@ || echo '$(MODEMUART)' > $@
modem.o: .modemuart
modem.o: CFLAGS += -DBOARD_MODEM_UART=$(MODEMUART)
