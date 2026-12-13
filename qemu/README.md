# QEMU com o painel SSD1677 e o touch GT911 do Sticky

Este diretório guarda **só os patches** e o script de build. O binário e a árvore
de trabalho ficam em `qemu/build/` e `qemu/build-src/`, ambos no `.gitignore`.

## Proveniência

| item | valor |
|---|---|
| fonte | `https://github.com/espressif/qemu` |
| tag | `esp-develop-9.2.2-20260417` |
| commit | `40edccac415693c5130f91c01d84176ae6008566` |
| patch 1 | `patches/0001-esp32s3-ssd1677-panel.patch` |
| sha256 do patch 1 | `2ce8e1f2f746a89997a8bb18026fe372f97c8835fe5abb311e0fcbe19897ac3c` |
| patch 2 | `patches/0002-esp32s3-gt911-touch.patch` |
| sha256 do patch 2 | `f80717572e6ded87f4e223831a764314f47ab5615a6aab61f11ec72fda06f64d` |

É o mesmo pin do QEMU já instalado em
`.espressif/tools/qemu-xtensa/esp_develop_9.2.2_20260417` — mas aquele
binário **não** tem os devices `ssd1677`/`gt911`, por isso o build local.

## O que os patches fazem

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

O patch 2 acrescenta o toque, no nível do GPIO:

5. `hw/input/gt911.c` (novo) — escravo I2C que segue SCL=GPIO2/SDA=GPIO3
   (START/STOP, endereço, ACK, dados), o mapa de registradores do GT911
   (0x814E status, 0x814F ponto, config 0x8047) e o handler de input do
   QEMU; o ponteiro da janela vira report de toque.
6. `hw/gpio/esp32_gpio.c` / `include/hw/gpio/esp32_gpio.h` — modela
   `GPIO_ENABLE(_W1TS/_W1TC)` e os pull-ups, faz o `GPIO_IN` ser o
   wired-AND do dreno aberto e expõe
   `esp32_gpio_set_line_handler()` (só transições do guest).
7. `hw/xtensa/esp32s3.c` — instancia o `gt911` com o link para o GPIO e
   `pull_up=0x0c` (GPIO2/GPIO3).
8. `hw/input/meson.build` — compila o novo arquivo.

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
# tap sintetico em (234,47) da Mesa + screenshot (headless)
CLICK=234,47 HEADLESS=1 SHOT=/tmp/ficha.png ./scripts/run-qemu-display.sh
```

Detalhes de uso, resultados e limites: `docs/qemu-display.md`.
