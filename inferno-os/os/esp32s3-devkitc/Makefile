# Kernel do Inferno para a Espressif ESP32-S3-DevKitC-1 (so' o SoC).
#
# Estilo Inferno: este diretorio e' a placa e usa o codigo do SoC em
# ../esp32s3 (o build esta' em ../esp32s3/esp32s3.mk):
#
#   make rootfs     -> tabelas do root FS e rootfs.img
#   make image      -> kernel.bin (imagem de app da IDF)

BOARD := esp32s3-devkitc

# no display: sysinit (the default init) applies /data/config and then
# runs the shell on the console (UART0 / USB), as there is no /dis/wm
# no display either for the wm, acme, charon and the fonts: they stay out
# of the root FS, which has 1.5 MB here (docs/utilitarios.md)
ROOTEXCLUDE = dis/acme dis/acme.dis dis/wm fonts icons \
	dis/charon dis/charon.dis services
# 8 MB module (N8, N8R2, N8R8); see partitions.csv
FLASHSIZE = 8MB

# the board's objects (the SoC's are in esp32s3.mk)
BOARDOBJ = board.o conf.o rootfs-console.o rootfs-full.o

include ../esp32s3/esp32s3.mk
