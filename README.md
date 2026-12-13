# ESP32-S3: ambiente + primeira fatia do port do Inferno

Este repositório é o workspace de um experimento: **rodar o Inferno OS num
ESP32-S3** (o SoC do Seeed reTerminal Sticky e do M5Stack PaperMono — 512 KB
de SRAM + 8 MB de PSRAM octal, display e-ink).

O que já está pronto e verificado:

1. Toolchain Xtensa + QEMU da Espressif rodando nativamente em macOS arm64.
2. Build da ESP-IDF (só para pegar o bootloader de 2º estágio).
3. **Um kernel bare-metal próprio**, linkado à mão, empacotado como imagem de
   app da IDF e bootando no QEMU com saída em UART — sem ESP-IDF, sem
   FreeRTOS, sem libc.
4. **O shell do Inferno rodando**: o `sh` carrega, lê do console e executa
   comandos (`echo oi` → `oi`), com Dis, `Sys`, namespace e `root` embutido.
5. **O kernel do Inferno** (`os/port` + `libkern` compilados com GCC Xtensa)
   bootando e imprimindo pelo formatador do próprio Inferno:

   ```
   Inferno
   esp32s3: 476 KB livres, 119 paginas
   hello mundo 42 x
   ```

   Ainda sem devices, scheduler nem interrupções — ver
   [`docs/port-plan.md`](docs/port-plan.md) §10.

```
I (29) esp_image: segment 0: paddr=00010020 vaddr=3c010020 size=00150h ( 336) map
I (37) esp_image: segment 2: paddr=00020020 vaddr=42000020 size=00078h ( 120) map
I (38) boot: Loaded app from partition at offset 0x10000
inferno-esp32s3: hello from bare metal
inferno-esp32s3: uart0 ok, stopping
```

## Layout

| caminho | o que é |
|---|---|
| `hello/` | kernel bare-metal mínimo (startup em GNU as, linker script, UART) |
| `inferno-os/os/esp32s3/` | o port do Inferno: startup, UART, linker, Makefile |
| `scripts/env.sh` | põe IDF, esptool, QEMU e GCC no PATH (tudo dentro do workspace) |
| `scripts/mkflash.sh` | bootloader + partition table + seu app → imagem de flash |
| `scripts/runqemu.sh` | roda a imagem no QEMU |
| `inferno-os/` | upstream do Inferno (sem port para Xtensa) |
| `esp-idf/` | ESP-IDF v5.5.6 (usado como "BIOS": bootloader + toolchain) |
| `.espressif/` | toolchains, QEMU e venv (≈4 GB, descartável) |

## Como reproduzir

```sh
. ./scripts/env.sh

# 1) o "hello" bare-metal
make -C hello image

# 2) imagem de flash completa (precisa do bootloader já compilado)
./scripts/mkflash.sh hello/hello.bin /tmp/flash.bin

# 3) roda 10 s no QEMU
./scripts/runqemu.sh /tmp/flash.bin 10
```

O bootloader vem de uma app IDF de exemplo já compilada:

```sh
cd esp-idf/examples/get-started/hello_world
idf.py set-target esp32s3 && idf.py build
```

## O que aprendemos na marra (importante para o port)

1. **Dois segmentos mapeados, sempre.** O ESP32-S3 compartilha o espaço de
   endereços D/I (`SOC_MMU_DI_VADDR_SHARED`); o bootloader dá `assert(rom_index
   == 2)`. A imagem precisa de exatamente um segmento DROM (`.rodata`) e um
   IROM (`.text`).
2. **Endereços flash terminam em `0x20`.** `esptool elf2image` alinha cada
   segmento mapeado a 64 KB e soma o cabeçalho de 32 bytes; por isso a IDF usa
   `0x3C010020` (DROM) e `0x42000020` (IROM). Fora disso o esptool insere
   blocos de padding e a imagem quebra.
3. **`esp_app_desc_t` no offset 0 do segmento 0** (256 bytes, magic
   `0xABCD5432`), senão o bootloader diz "not bootable".
4. **PSRAM não é executável** e a imagem não tem como ser maior que a partição;
   código tem que morar em IROM (flash) e dados em DRAM/PSRAM.
5. **A imagem de flash precisa ser preenchida até 4 MB** (`--fill-flash-size`);
   o QEMU só aceita 2/4/8/16 MB.

## Próximos passos do port

Ver [`docs/port-plan.md`](docs/port-plan.md). Em resumo: escrever
`inferno-os/os/esp32s3` (startup, UART, timer, pools em PSRAM) compilando o
kernel `os/port` com o GCC Xtensa, e ir do `main()` até o `sh` do Inferno no
console — antes de qualquer display.
