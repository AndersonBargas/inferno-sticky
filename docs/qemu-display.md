# QEMU com display para o Inferno no Sticky

> **English summary — the body of this document is in Portuguese.** It is the
> research note and proof-of-concept record of 2026-12-13; this summary is the
> reference, and the body keeps the measurements and the rejected alternatives.
>
> **What it is.** Why and how the ESP32-S3 QEMU was extended with the Sticky's
> SSD1677 e-ink panel and GT911 touch controller, so Mesa runs in a host window
> from the **same `kernel.bin`** that boots on the device. The panel is a real
> device on the GPSPI2 MMIO block; the touch controller is an I²C slave modelled
> at the GPIO level, reconstructing the kernel's bit-banged transactions.
>
> **What it decides.** Patch the pinned Espressif QEMU (`esp-develop-9.2.2`,
> commit `40edcca`) instead of using `esp_rgb` or a host-side display; keep the
> firmware untouched; drive both devices through their real register protocols;
> build with [`qemu/build.sh`](../qemu/build.sh) and launch with
> [`scripts/run-qemu-display.sh`](../scripts/run-qemu-display.sh), including
> scripted taps (`CLICK=x,y`), headless screenshots (`SHOT=`) and a log.
>
> **What works.** The Mesa renders at 800×480 in four tones; refresh timings are
> in the same range as the glass; a synthetic click opens ficha 01; a QMP/monitor
> mouse becomes a GT911 touch report.
>
> **What remains open / limits.** The waveform LUT is not simulated, so partial
> updates are approximate and there is no ghosting; RST is not observed; one CS
> and no DMA; `esp_rgb` is disabled so there is a single graphical console; no
> zoom. Suggested next steps: model the GT911 INT/green mode, split GPSPI2 and
> SSD1677 into a proper SSI bus, simulate the LUT, and add a `make qemu` target.

Sessão de pesquisa + prova de conceito (2026-12-13). Objetivo: ver a Mesa do
Sticky numa janela do QEMU, sem gravar no hardware, com o **mesmo binário**
que roda no Sticky.

**Resultado:** o painel SSD1677 é emulado dentro do QEMU da Espressif e a Mesa
aparece em 800x480 com os 4 tons, dirigida pelos comandos SPI reais do
`epd.c` — sem nenhuma alteração no kernel. O **touch GT911** também: um
escravo I2C no nível dos GPIOs SCL/SDA reconstrói as transações do bit-bang do
`i2c.c` e o mouse da janela vira report de toque, então o **mesmo binário**
abre uma ficha com um clique.

![Mesa no QEMU](img/qemu-mesa-800x480.png)

---

## 1. Como rodar

```sh
./qemu/build.sh                       # clona o QEMU pinado, aplica os patches, compila
./scripts/run-qemu-display.sh         # janela + shell na UART do terminal

HEADLESS=1 SHOT=/tmp/mesa.png ./scripts/run-qemu-display.sh   # sem janela, PNG

# tap sintetico no canto da ficha 01 (coordenadas da Mesa, 400x240) + dump
CLICK=234,47 HEADLESS=1 SHOT=/tmp/ficha.png ./scripts/run-qemu-display.sh
```

O `run-qemu-display.sh` monta a imagem de flash se preciso
(`scripts/mkflash.sh`) e usa `-M esp32s3` com os devices `ssd1677` (painel) e
`gt911` (touch).

Na janela: a Mesa desenha no painel e o **mouse do host é o dedo** (o device
declara ponteiro absoluto, então o QEMU não agarra o cursor); a UART/shell
fica no terminal (`Ctrl-A c` = monitor, `Ctrl-A x` = sair).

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
Desde o patch 0006 ele também aceita os bytes pelo **bit-bang** (SCK, MOSI, DC
e CS nos GPIOs), que é por onde o driver segue depois de uma falha do SPI2.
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
| `0x22` | UPDATE_2 | `0xfc` = parcial mono, `0xd7` = grey, `0xf7` = full preto e branco (só o plano `0x24`), `0xcc`/`0x0c` = um pulso da waveform carregada com `0x32`, `0x80` = liga o clock, `0x03` = power off |
| `0x20` | ACTIVATE | sobe BUSY e agenda a waveform |
| `0x01`/`0x0c`/`0x18`/`0x1a`/`0x3c` | power/booster/temp/border | aceitos, sem efeito visual |

A RAM são dois planos de 800x480 1bpp (100 bytes por linha, 48.000 por
plano).

### 4.3 Os 4 tons

O `epd.c` codifica o nível em dois planos (`buildrow`), e a relação é:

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
| full preto e branco (`0xf7`) | 1700 ms (medido no Sticky) |
| parcial mono (`0xfc`) | 300 ms |
| pulso (`0xcc`, `0x0c`), 5 por parcial | 89 ms |
| power off (`0x03`) | 50 ms |
| fill (`0x46`/`0x47`) | 16 ms |

## 5. Patch no QEMU

São dois patches, aplicados nesta ordem pelo `build.sh`.

### 5.1 `0001-esp32s3-ssd1677-panel.patch` — 5 arquivos, 711 linhas

| arquivo | mudança |
|---|---|
| `hw/display/ssd1677.c` | **novo**: painel + GPSPI2 |
| `hw/gpio/esp32_gpio.c` | `GPIO_OUT`, `W1TS/W1TC`, `OUT1*`, `GPIO_IN/IN1` de verdade + `esp32_gpio_get_output_level()` / `set_input_level()` |
| `include/hw/gpio/esp32_gpio.h` | os registradores e a API acima |
| `hw/xtensa/esp32s3.c` | instancia o painel em `DR_REG_SPI2_BASE`; desliga o `esp_rgb` |
| `hw/display/meson.build` | compila o novo arquivo |

### 5.2 `0002-esp32s3-gt911-touch.patch` — 5 arquivos, 1035 linhas

| arquivo | mudança |
|---|---|
| `hw/input/gt911.c` | **novo**: escravo I2C no nível do GPIO + modelo do GT911 + handler de input do QEMU |
| `hw/gpio/esp32_gpio.c` | `GPIO_ENABLE(_W1TS/_W1TC)`, pull-ups, wired-AND no `GPIO_IN` e `esp32_gpio_set_line_handler()` |
| `include/hw/gpio/esp32_gpio.h` | os registradores, os campos e a API acima |
| `hw/xtensa/esp32s3.c` | instancia o `gt911` (link para o GPIO, pull-ups em GPIO2/3) |
| `hw/input/meson.build` | compila o novo arquivo |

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

Os números do toque (e a captura de um clique) estão na §7.6.

## 7. Toque: GT911 emulado no nível do GPIO

O toque do Sticky é um **GT911 em I2C bit-bang** (`i2c.c`: SCL=GPIO2,
SDA=GPIO3, endereço `0x5D`, status `0x814E`, ponto `0x814F`), e o `touch.c`
fala o protocolo de 16 bits do chip. O QEMU não instancia
`hw/i2c/esp32_i2c.c` no machine `esp32s3` — e nem adiantaria: o kernel não usa
o periférico I2C, ele alterna os GPIOs em dreno aberto (`i2cpinconf(1,1)`
solta o pad, `i2cpinconf(0,0)` liga a saída).

A emulação é **no nível do GPIO**: o device observa as transições que o guest
impõe a SCL/SDA, reconstrói START/STOP, endereço, registrador e dados, e
responde como escravo em `0x5D`. **Nenhuma linha do firmware mudou** — o
comentário do `touch.c` que ainda diz "o QEMU nao emula o GT911" ficou
desatualizado e foi deixado como está, porque a regra é não tocar no kernel.

```
i2c.c (bit-bang)                            gt911.c (escravo)
  START/STOP/bits  --GPIO_OUT/W1TS/W1TC/ENABLE-->  FSM por flanco
  lê o ACK         <--GPIO_IN (wired-AND + pull-up)--  puxa SDA
```

### 7.1 O modelo de linha (`esp32_gpio.c`)

O patch 1 já tinha `GPIO_OUT/W1TS/W1TC/OUT1*/GPIO_IN`; faltava o que o dreno
aberto do I2C usa de verdade. O patch 2 acrescenta:

- `GPIO_ENABLE`/`_W1TS`/`_W1TC` (0x20/0x24/0x28, e o banco 1 em
  0x2c/0x30/0x34): 1 = o pad dirige a linha, 0 = solto — é o que o
  `i2cpinconf(ie=...)` do driver escreve a cada flanco;
- `pull_up` (property; `0x0c` = GPIO2/GPIO3): linha solta lê 1, o pull-up
  R73/R74 da placa;
- `GPIO_IN` = `(pad dirigindo ? latch : 1) & nível externo`: o wired-AND que
  o kernel lê para ver o ACK do escravo;
- `esp32_gpio_set_line_handler()`: notifica **só** a transição do nível que o
  guest impõe. O nível que o próprio escravo puxa não gera evento, então o
  ACK/dado do GT911 nunca é confundido com START ou STOP.

### 7.2 O escravo I2C (`hw/input/gt911.c`)

Máquina de estados dirigida por flanco:

| evento | ação |
|---|---|
| SDA cai com SCL alto | START: estado = endereço, zera os bits |
| SDA sobe com SCL alto | STOP: volta ao idle, solta o SDA |
| SCL sobe | amostra o SDA (endereço/dados) ou põe o ACK no 9º clock |
| SCL desce | fim do ACK: processa o byte; na leitura, põe o próximo bit |

O ACK é puxado **dentro** do handler do flanco de SCL, antes de o guest ler o
`GPIO_IN` — que é exatamente a janela em que o bit-bang amostra o ACK. O
endereço `0x5D` recebe ACK; qualquer outro (o probe de `0x14`) recebe NACK. A
leitura e a escrita compartilham o front pointer de 16 bits com
auto-incremento, como no chip.

### 7.3 O mapa do GT911

| endereço | conteúdo |
|---|---|
| `0x8140` | product id `"911"` + NUL |
| `0x8048` | `xmax=480`, `ymax=800` (LE) — é o que faz o driver escolher `TMSWAP180` |
| `0x8047..0x8100` | config de 186 B: thresholds 80/60, low power 3, checksum e `fresh=1`; são os valores que o `touchrestorecfg()` espera, então ele não reescreve o chip |
| `0x814E` | status: bit7 = pronto, bits3:0 = nº de pontos; escrever 0 libera o buffer |
| `0x814F..` | ponto 0: id, x lo/hi, y lo/hi, size lo/hi, reservado |

O resto do espaço de 64 KB é RAM: escritas de config ficam guardadas e voltam
na leitura.

### 7.4 Do ponteiro ao report

O device registra um handler de input do QEMU (o mesmo caminho do SDL) com
`BTN|ABS|REL`. O `abs` do SDL chega em 0..0x7fff e é convertido para o pixel
do painel; `rel` (monitor `mouse_move`) acumula a partir do centro. O botão
esquerdo apertado gera um report de 1 ponto; o release gera `0x80` com 0
pontos.

A conversão para o **mapa bruto** é o inverso do `touchmap()` do driver. Como
`ymax > xmax`, o `touch.c` usa `TMSWAP180`:

```
px = 799 - rawy        py = 479 - rawx      (px,py no painel 800x480)
rawx = 479 - py        rawy = 799 - px
```

Enquanto o dedo está apertado o device **re-arma** o report depois que o guest
libera o buffer (é o que faz um arrasto virar uma sequência de pontos). Para
um tap rápido não perder o release, o clear só apaga o report que o guest
**leu**: um contador de geração marca cada report e, se um release chegou
depois da leitura do status, o `0` do clear não o apaga. Sem isso o up podia
cair entre a leitura e o clear, a Mesa ficava presa no down e o watchdog do
`touch.c` sintetizava o release 2 s depois — o tap virava long-press.

### 7.5 Entrada: janela, QMP e monitor

- **Janela**: o mouse do host é o dedo. Como o handler aceita `ABS` o QEMU
  entra em modo absoluto (o cursor aponta direto na coordenada, sem grab).
- **QMP**: `input-send-event` com `abs`/`btn` funciona headless e foi o que
  validou o caminho absoluto.
- **Monitor**: `mouse_move dx dy` + `mouse_button 1/0`, usado pelo
  `run-qemu-display.sh` no modo `CLICK=x,y` (coordenadas da Mesa 400x240;
  o device converte para o painel).

Para depurar o barramento, `-global driver=gt911,property=debug,value=true`
imprime cada START/STOP/registrador e cada report no stderr.

O tap do roteiro é curto (0,3 s) de propósito: a Mesa trata pressão
>= 700 ms (`TapMs`) como long-press, que não abre ficha. Não é limite do
device.

### 7.6 Resultados medidos

```
touch: barramento ocioso scl=1 sda=1
touch: GT911 em 0x5d, produto "911" (39 31 31 00)
touch: GT911 0x5d pronto, bruto 480x800, mapa 3
touch: raw=(385,331) max=480x800 ident=641,198 swap180=468,94 tela=234,47 b=1
touch: down #1 x=234 y=47
touch: up #1 x=234 y=47
mesa: ficha 01 ambiente
mesa: toque tap #1 tgt=1 dedo=350 hit=0 handler=50 compose=190 commit=40 total=630ms
epd: r#3 ... nchg=17427 [0 0 400 240] ... wave=310519us total=459905us
```

- o probe acha o chip na primeira passada (nem tenta o `0x14`);
- o clique sintético em `(234,47)` da Mesa — o canto da ficha 01 — abre a
  ficha; `raw=(385,331)` é o inverso exato do `TMSWAP180`;
- o `epd` fez um parcial de 17427 pixels: é a ficha na imagem de prova;
- `dedo=350 ms` é a duração do tap como a Mesa a viu (0,3 s + folga do poll);
- três execuções seguidas do roteiro abriram a ficha (o release não se perdeu
  depois do ajuste da §7.4);
- **sem clique** o `screendump` em 15 s sai idêntico byte a byte à imagem da
  rodada anterior (sha256 `f59873ec…`, o mesmo de
  `docs/img/qemu-mesa-800x480.png`): o vídeo não mudou com o patch 2.

![Ficha 01 aberta por um clique no QEMU](img/qemu-toque-ficha01.png)

### 7.7 Limites do toque

- **INT (GPIO21)** não é modelado: o `touchwake` pulsa o pino e o pulso não
  chega ao device. O polling contínuo do `touch.c` resolve; no silício o wake
  serve para sair do green mode.
- **Sem clock stretching**: o escravo nunca segura o SCL (o driver tem teto de
  200 µs por bit e abortaria se segurassem).
- **Um ponto** (sem multi-touch) e **só o endereço `0x5D`** — o `0x14` leva
  NACK, como no strapping desta placa.
- **Config estática**: o mapa de 186 B é o de OTP; as escritas do diagnóstico
  são aceitas e relidas, mas não mudam o comportamento.
- **O refresh manda no tempo**: a ficha só aparece na imagem depois do parcial
  do e-paper (~0,5 s emulados neste caso); a Mesa em si levou ~0,6 s.

## 8. Limites e o que falta

### 8.1 Outros limites

- **LUT não simulada**: o parcial mono é aproximado (pixel que muda vira
  preto/branco; o que não muda fica). Não há ghosting nem resíduo.
- **RST** não é observado: o estado reseta no `0x12`, que o driver manda em
  todo `softinit`. Funciona, mas não é o pino.
- **Um device no barramento**: não há arbitragem de CS.
- **Sem DMA**: o driver também não usa.
- **Uma console gráfica**: `esp_rgb` desligado (ver §5).
- **Zoom**: o `-display sdl,zoom=N` é extensão do SolarOS (patch em
  `ui/sdl2.c`); aqui a janela abre 1:1 em 800x480.

### 8.2 Próximos passos sugeridos

1. Modelar o INT do GT911 (borda + green mode) para o wake ser fiel.
2. Separar o device em `esp32s3_gpspi2` + `ssd1677` num barramento SSI, para
   ficar mais próximo do hardware e permitir outros periféricos SPI.
3. Simular a LUT (tabela velho/novo) para reproduzir ghosting.
4. Um alvo `make qemu` no `inferno-os/os/esp32s3` que chame o launcher.

## 9. Arquivos desta entrega

| arquivo | o que é |
|---|---|
| `qemu/patches/0001-esp32s3-ssd1677-panel.patch` | o patch do painel (5 arquivos) |
| `qemu/patches/0002-esp32s3-gt911-touch.patch` | o patch do touch (5 arquivos) |
| `qemu/build.sh` | clona no pin, aplica os dois patches, compila e instala em `qemu/build/` |
| `qemu/README.md` | notas de build e proveniência |
| `scripts/run-qemu-display.sh` | launcher (janela ou headless + screenshot + `CLICK`) |
| `scripts/ppm2png.py` | `screendump` PPM → PNG sem dependências |
| `docs/img/qemu-mesa-800x480.png` | a Mesa renderizada pelo device |
| `docs/img/qemu-toque-ficha01.png` | a ficha 01 aberta por um clique sintético |
| `docs/qemu-display.md` | este documento |

Nada foi gravado no hardware; o build do firmware não mudou.
