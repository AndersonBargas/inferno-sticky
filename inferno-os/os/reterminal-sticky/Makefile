# Kernel do Inferno para o Seeed reTerminal Sticky (ESP32-S3).
#
# Estilo Inferno: este diretorio e' a placa (board.h, conf.c, tabelas do
# root FS) e usa o codigo do SoC em ../esp32s3.  O build inteiro, com as
# flags documentadas, esta' em ../esp32s3/esp32s3.mk:
#
#   make rootfs     -> tabelas do root FS e rootfs.img
#   make image      -> kernel.bin (imagem de app da IDF)

BOARD := reterminal-sticky

# the board's objects (the SoC's are in esp32s3.mk)
BOARDOBJ = board.o conf.o rootfs-console.o rootfs-full.o \
	screen.o epd.o sleeppic.o touch.o power.o buttons.o buzzer.o sd.o \
	devsensors.o devstreams.o th.o rtc.o imu.o bq27220.o batcrit.o pdm.o
# the panel and the touch screen: /dev/draw and /dev/pointer
BOARDPORT = devdraw devpointer

include ../esp32s3/esp32s3.mk

# scale 1 puts an 800x480 GREY8 framebuffer (375 KB + slack) in PSRAM
CFLAGS += -DPSRAM_FB_RESERVE=0x64000
