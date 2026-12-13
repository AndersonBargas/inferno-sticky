# QEMU com display para o Inferno no Sticky

Sessão de pesquisa + prova de conceito (2026-12-13). Objetivo: ver a Mesa do
Sticky numa janela do QEMU, sem gravar no hardware, com o **mesmo binário**
que roda no Sticky.

**Resultado:** o painel SSD1677 é emulado dentro do QEMU da Espressif e a Mesa
aparece em 800x480 com os 4 tons, dirigida pelos comandos SPI reais do
`epd.c` — sem nenhuma alteração no kernel.

![Mesa no QEMU](img/qemu-mesa-800x480.png)

---

## 1. Como rodar

```sh
./qemu/build.sh                       # clona o QEMU pinado, aplica o patch, compila
./scripts/run-qemu-display.sh         # janela + shell na UART do terminal

HEADLESS=1 SHOT=/tmp/mesa.png ./scripts/run-qemu-display.sh   # sem janela, PNG
```

O `run-qemu-display.sh` monta a imagem de flash se preciso
(`scripts/mkflash.sh`) e usa `-M esp32s3` com o device `ssd1677`.

Na janela: a Mesa desenha no painel; a UART/shell fica no terminal
(`Ctrl-A c` = monitor, `Ctrl-A x` = sair).

## 2. O que existe hoje (pesquisa)

### 2.1 O `esp_rgb` já é upstream — não é do SolarOS

O QEMU da Espressif traz `hw/display/esp_rgb.c` (mesmo arquivo, mesmo
sha256, nas tags `esp-develop-9.2.2-20260417` e `esp-develop-9.2.2-20261109`):

| item | valor |
|---|---|
| MMIO | `0x21000000` (0x1c bytes) |
| VRAM | `0x20000000`, 800x600x4 = 1,92 MB |
| registradores | `VERSION 0x00`, `WIN_SIZE 0x04`, `UPDATE_FROM 0x08`, `UPDATE_TO 0x0c`, `UPDATE_CONTENT 0x10`, `UPDATE_STATUS 0x14`, `BPP_VALUE 0x18` |
| formatos | `BPP_16` = RGB565, `BPP_32` = x8r8g8b8 |
| tamanho | até 800x600 |

O guest escreve os pixels na VRAM e dispara um blit com
`UPDATE_FROM/TO/CONTENT/STATUS`. É o que o SolarOS usa como "display".

### 2.2 O que o SolarOS realmente adiciona

`nilseuropa/solar_os`, `tools/qemu-xtensa/`:

- `solar-input.patch` (áudio, `ui/input.c`, `ui/sdl2.c`, `esp32s3.c`, QAPI);
- `overlay/hw/input/solar_os_input.c` — teclado/toque/mouse em `0x600ff000`;
- `overlay/hw/misc/solar_os_hostfs.c` — diretório do host em `0x600f8000`;
- `overlay/hw/audio/solar_os_audio.c` — áudio em `0x600fa000`;
- build em `scripts/solaros_qemu_build.py`, empacotado como
  `tool-solaros-qemu`; base pinada em **`esp-develop-9.2.2-20261109`**
  (`7411393a2f61e6f0b05af00276d30780769e0839`).

Ou seja: **o SolarOS não adiciona display**; ele usa o `esp_rgb` que já
existe e acrescenta input/storage/áudio. O `mono` 300x400 é só um perfil de
compilação do firmware deles sobre o mesmo `esp_rgb`.

### 2.3 Por que o caminho (b) não servia

O kernel do Sticky não fala com o `esp_rgb`: o `epd.c` fala SSD1677 por
**SPI2 + GPIO** (CS 15, DC 16, RST 17, BUSY 18, SCK 13, MOSI 14). E no
machine `esp32s3` do QEMU:

- **SPI2 não existe** (só o SPI1 do flash);
- o **GPIO é um stub de 49 linhas** (`hw/gpio/esp32_gpio.c`): só lê
  `GPIO_STRAP`; `GPIO_OUT`, `W1TS/W1TC` e `GPIO_IN` são ignorados.

Então o driver cairia no bit-bang e nada chegaria a painel nenhum. Fazer o
caminho (b) exigiria um `#ifdef QEMUDISP` no `epd.c` escrevendo no `esp_rgb`
— um segundo caminho de display no kernel, exatamente o que o protocolo
proíbe ("o mesmo binário no Sticky e no QEMU").

## 3. Decisão: SSD1677 emulado (caminho a)

O device recebe **os comandos SPI que o `epd.c` já manda** e pinta os 4 tons.
Nenhuma linha do kernel mudou; o build de hardware continua idêntico.

Como o QEMU não tem nem SPI2 nem GPIO utilizável, o device entrega as duas
metades:

```
epd.c  --(MMIO)-->  GPSPI2 (0x60024000)  --(bytes + DC/CS)-->  SSD1677  --> console 800x480
                          ^                                        |
                          |                                        v
                    GPIO OUT/W1TS/W1TC  <---- BUSY ----  GPIO_IN
```

## 4. O device (`hw/display/ssd1677.c`)

### 4.1 Transporte GPSPI2

O `epd.c` usa a FIFO da CPU: escreve `W0..W15`, `MS_DLEN`, `CMD=UPDATE`,
espera o bit limpar, `CMD=USR`, espera limpar. O modelo reproduz os dois
bits auto-limpantes (é o que o `spiwait()` do driver observa) e, no `USR`,
drena `ceil(MS_DLEN/8)` bytes na ordem em que o periférico desloca
(byte 0 = `W0[7:0]`).

CS/DC vêm do GPIO do guest, amostrados **no início de cada transferência** —
é o que separa comando de dado, exatamente como no hardware.

### 4.2 Comandos decodificados

| cmd | sentido | tratamento |
|---|---|---|
| `0x12` | SW reset | zera janela/ponteiro/entry mode |
| `0x11` | data entry | bit0 = X inc, bit1 = Y inc (usamos `0x01` = X sobe, Y desce) |
| `0x44`/`0x45` | janela X/Y (4 bytes) | guarda x0,x1,y0,y1 |
| `0x4e`/`0x4f` | endereço X/Y (2 bytes) | ponteiro da RAM |
| `0x24`/`0x26` | write RAM B/W e RED | stream de bytes, auto-incremento |
| `0x46`/`0x47` | fill | preenche o plano, BUSY 16 ms |
| `0x21` | UPDATE_1 | guarda |
| `0x22` | UPDATE_2 | `0xfc` = parcial mono, `0xd7` = grey, `0x03` = power off |
| `0x20` | ACTIVATE | sobe BUSY e agenda a waveform |
| `0x01`/`0x0c`/`0x18`/`0x1a`/`0x3c` | power/booster/temp/border | aceitos, sem efeito visual |

A RAM são dois planos de 800x480 1bpp (100 bytes por linha, 48.000 por
plano).

### 4.3 Os 4 tons

O `epd.c` codifica o nível em dois planos (`buildtabs`), e a relação é:

```
level = ((!plane0_bit) << 1) | (!plane1_bit)     plane0 = 0x24, plane1 = 0x26
```

| nível | cor |
|---|---|
| 0 | preto `#141414` |
| 1 | cinza `#5a5a5a` |
| 2 | cinza claro `#aaaaaa` |
| 3 | papel `#ececec` |

No parcial mono (`0x22=0xfc`) os dois planos são iguais para pixel que não
deve se mover; quando diferem, o pixel vira preto (`0/1`) ou branco (`1/0`).
O emulador aplica essa regra sobre o frame anterior — é uma aproximação da
LUT, não a LUT.

**Y espelhado** (`yflip`, default ligado): o driver escreve a linha 0 da tela
na linha 479 da RAM (home Y=479, decremento). Renderizar RAM 479 no topo é o
que deixa a imagem em pé. Property `-global driver=ssd1677,property=yflip=false`
desliga.

### 4.4 BUSY

O driver confere que o BUSY subiu em <20 ms depois do `0x20`
(`riseus >= 20000` ⇒ considera o SPI2 quebrado e cai no bit-bang). O device
sobe o BUSY **dentro** do handler do `0x20` e agenda o fim com um timer de
clock virtual:

| evento | tempo emulado |
|---|---|
| grey full (`0xd7`) | 1200 ms |
| parcial mono (`0xfc`) | 300 ms |
| power off (`0x03`) | 50 ms |
| fill (`0x46`/`0x47`) | 16 ms |

## 5. Patch no QEMU

`qemu/patches/0001-esp32s3-ssd1677-panel.patch` — 5 arquivos, 711 linhas:

| arquivo | mudança |
|---|---|
| `hw/display/ssd1677.c` | **novo**: painel + GPSPI2 |
| `hw/gpio/esp32_gpio.c` | `GPIO_OUT`, `W1TS/W1TC`, `OUT1*`, `GPIO_IN/IN1` de verdade + `esp32_gpio_get_output_level()` / `set_input_level()` |
| `include/hw/gpio/esp32_gpio.h` | os registradores e a API acima |
| `hw/xtensa/esp32s3.c` | instancia o painel em `DR_REG_SPI2_BASE`; desliga o `esp_rgb` |
| `hw/display/meson.build` | compila o novo arquivo |

O `esp_rgb` é desligado porque o QEMU mostra **uma** console 2D por janela e
o frontend escolhe a primeira: com as duas, a janela abria no `esp_rgb`
(preto, 800x600) e o `screendump` capturava a console errada. O kernel nunca
tocou no `esp_rgb`; o bloco está sob `#if 0` com comentário, fácil de
religar.

Versões:

- tag **`esp-develop-9.2.2-20260417`**, commit
  `40edccac415693c5130f91c01d84176ae6008566`;
- é o mesmo pin do QEMU já presente em
  `.espressif/tools/qemu-xtensa/esp_develop_9.2.2_20260417`.

## 6. Resultados medidos

Log do kernel no QEMU (tempos **emulados**, medidos pelo SYSTIMER do guest):

```
epd: probe REV(0x70)=00 busy_idle=0
epd: SSD1677 800x480 4 tons, init ok (perf 63.2)
epd: spi2 ok: 9600 B em 1388us -> frame de 96000 B em ~13880us (~55.3 MHz)
epd: SPI2 ligado nos refreshes (10 MHz, FIFO da CPU, sem DMA)
epd: r#1 ... rise=0 wave=1204308us total=1637386us lev=32812/41208/0/309980
```

- `rise=0`: o BUSY subiu antes da primeira leitura — o caminho de hardware
  SPI2 é aceito e **não** cai no bit-bang;
- `wave=1,204 s` e `total=1,637 s` — a mesma ordem do vidro real (~1,2-1,5 s);
- fills medidos em ~21 ms e ~58 ms (timer de 16 ms + custo do laço do guest);
- 32812 pixels pretos, 41208 cinza, 0 cinza claro, 309980 papel na primeira
  imagem da Mesa;
- boot até a Mesa na janela: ~15 s de tempo de host (TCG).

## 7. Limites e o que falta

### 7.1 Toque — não implementado

O toque do Sticky é um **GT911 em I2C bit-bang** (`i2c.c`: SCL=GPIO2,
SDA=GPIO3, endereço `0x5D`, registrador de status `0x814E`). No QEMU o log
mostra o driver desistindo com elegância:

```
touch: endereco 0x5d sem ACK
i2c: touch: timeout addr=0x14 fase=endereco espera=200us total=224us
```

O QEMU até tem `hw/i2c/esp32_i2c.c`, mas o machine `esp32s3` **não o
instancia** — e, pior, o kernel não usa o periférico I2C: ele faz bit-bang
em GPIO. Para toque fiel há dois caminhos:

1. **Slave I2C no nível do GPIO** (~400 linhas): o device observa
   SCL/SDA, detecta START/STOP, responde ACK no `0x5D`, implementa o mapa de
   registradores do GT911 e converte o ponteiro do SDL em coordenadas. Exige
   modelar wired-AND no `GPIO_IN` (o kernel lê o SDA de volta para o ACK).
2. **Device de input MMIO no estilo SolarOS** (`0x600ff000`, fila de
   registradores) — muito mais barato, mas exige um backend de toque
   `#ifdef` no kernel, ou seja, abre mão do "mesmo binário".

O caminho 1 é o único compatível com a regra atual. Fica como próximo passo;
o resto da infraestrutura (GPIO com entrada configurável) já está no patch.

### 7.2 Outros limites

- **LUT não simulada**: o parcial mono é aproximado (pixel que muda vira
  preto/branco; o que não muda fica). Não há ghosting nem resíduo.
- **RST** não é observado: o estado reseta no `0x12`, que o driver manda em
  todo `softinit`. Funciona, mas não é o pino.
- **Um device no barramento**: não há arbitragem de CS.
- **Sem DMA**: o driver também não usa.
- **Uma console gráfica**: `esp_rgb` desligado (ver §5).
- **Zoom**: o `-display sdl,zoom=N` é extensão do SolarOS (patch em
  `ui/sdl2.c`); aqui a janela abre 1:1 em 800x480.

### 7.3 Próximos passos sugeridos

1. Toque por I2C no nível do GPIO (§7.1) — maior ganho de usabilidade.
2. Separar o device em `esp32s3_gpspi2` + `ssd1677` num barramento SSI, para
   ficar mais próximo do hardware e permitir outros periféricos SPI.
3. Simular a LUT (tabela velho/novo) para reproduzir ghosting.
4. Um alvo `make qemu` no `inferno-os/os/esp32s3` que chame o launcher.

## 8. Arquivos desta entrega

| arquivo | o que é |
|---|---|
| `qemu/patches/0001-esp32s3-ssd1677-panel.patch` | o patch do QEMU (5 arquivos) |
| `qemu/build.sh` | clona no pin, aplica o patch, compila e instala em `qemu/build/` |
| `qemu/README.md` | notas de build e proveniência |
| `scripts/run-qemu-display.sh` | launcher (janela ou headless + screenshot) |
| `scripts/ppm2png.py` | `screendump` PPM → PNG sem dependências |
| `docs/img/qemu-mesa-800x480.png` | a Mesa renderizada pelo device |
| `docs/qemu-display.md` | este documento |

Nada foi gravado no hardware; o build do firmware não mudou.
