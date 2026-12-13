# Bare-metal ESP32-S3 hello, built outside ESP-IDF.
#
#   make            -> hello.elf
#   make image      -> hello.bin (ESP-IDF app image, flash at 0x10000)
#
# The Xtensa toolchain comes from ESP-IDF's tools directory.

IDF_TOOLS ?= $(CURDIR)/../.espressif
XTENSA    ?= $(firstword $(wildcard $(IDF_TOOLS)/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin))/
CC         = $(XTENSA)xtensa-esp32s3-elf-gcc
OBJDUMP    = $(XTENSA)xtensa-esp32s3-elf-objdump
PYTHON    ?= python3
ESPTOOL   ?= $(firstword $(wildcard $(IDF_TOOLS)/python_env/*/bin/python)) -m esptool

CFLAGS  = -mabi=call0 -mlongcalls -mtext-section-literals -Os \
	  -ffreestanding -fno-builtin -fno-common -Wall -Wextra \
	  -nostdlib -nostartfiles
LDFLAGS = -nostdlib -nostartfiles -T linker.ld -Wl,--gc-sections

all: hello.elf

hello.elf: start.S main.c linker.ld
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ start.S main.c

image: hello.bin

hello.bin: hello.elf
	$(ESPTOOL) --chip esp32s3 elf2image --flash_mode dio --flash_size 4MB -o $@ $<

dis: hello.elf
	$(OBJDUMP) -d $< | head -60

clean:
	rm -f hello.elf hello.bin

.PHONY: all image dis clean
