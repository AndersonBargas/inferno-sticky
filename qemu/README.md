# QEMU com o painel SSD1677 do Sticky

Este diretório guarda **só o patch** e o script de build. O binário e a árvore
de trabalho ficam em `qemu/build/` e `qemu/build-src/`, ambos no `.gitignore`.

## Proveniência

| item | valor |
|---|---|
| fonte | `https://github.com/espressif/qemu` |
| tag | `esp-develop-9.2.2-20260417` |
| commit | `40edccac415693c5130f91c01d84176ae6008566` |
| patch | `patches/0001-esp32s3-ssd1677-panel.patch` |
| sha256 do patch | `2ce8e1f2f746a89997a8bb18026fe372f97c8835fe5abb311e0fcbe19897ac3c` |

É o mesmo pin do QEMU já instalado em
`.espressif/tools/qemu-xtensa/esp_develop_9.2.2_20260417` — mas aquele
binário **não** tem o device `ssd1677`, por isso o build local.

## O que o patch faz

1. `hw/display/ssd1677.c` (novo) — controlador e-paper SSD1677 800x480 com
   dois planos de 1bpp e 4 tons, **mais** o bloco GPSPI2 (`0x60024000`) que
   o alimenta, porque o machine `esp32s3` não modela SPI2.
2. `hw/gpio/esp32_gpio.c` / `include/hw/gpio/esp32_gpio.h` — o modelo
   original só lia `GPIO_STRAP`; agora `GPIO_OUT`, `W1TS/W1TC`, `OUT1*` e
   `GPIO_IN/IN1` funcionam, com
   `esp32_gpio_get_output_level()` (CS/DC/RST para o painel) e
   `esp32_gpio_set_input_level()` (BUSY de volta para o guest).
3. `hw/xtensa/esp32s3.c` — instancia o painel em `DR_REG_SPI2_BASE` e
   desliga o `esp_rgb` (duas consoles gráficas: o frontend e o `screendump`
   escolhem a errada). O bloco do `esp_rgb` está sob `#if 0` comentado.
4. `hw/display/meson.build` — compila o novo arquivo.

Nada disso toca o firmware: o kernel continua sendo o mesmo binário do
Sticky, e o build de hardware não muda.

## Build

Requisitos (macOS/Homebrew): `glib`, `pixman`, `sdl2`, `libgcrypt`, `ninja`,
`meson`, `pkg-config`.

```sh
brew install glib pixman sdl2 libgcrypt ninja meson pkg-config
./qemu/build.sh                 # ~10 min num Apple Silicon com -j10
```

Saída: `qemu/build/bin/qemu-system-xtensa` + `qemu/build/share/qemu/`
(as ROMs `esp32s3_rev0_rom.bin`/`esp32-v3-rom.bin` são obrigatórias — por
isso o `ninja install`, e não só copiar o binário).

Conferir o device:

```sh
qemu/build/bin/qemu-system-xtensa -machine esp32s3 -display none -S \
    -monitor stdio <<< "info mtree" | grep ssd1677
# 0000000060024000-0000000060024fff (prio 0, i/o): ssd1677
```

## Rodar

```sh
./scripts/run-qemu-display.sh
```

Detalhes de uso, resultados e limites: `docs/qemu-display.md`.
