# Roadmap — Inferno no reTerminal Sticky (ESP32-S3)

## Fase 0 — Hardware e `wm`

- [x] **0.0 Boot no silicio**: layout canonico, entry na **IRAM**
  (0x40378004) com init de cache da ROM (`callx8`), pool unico na janela D,
  console no UART0 e no USB-Serial/JTAG, `ckimage.py` no build.  No Sticky:
  `Inferno`, `164 KB livres`, `disinit` carrega o sh (§45–§48).
  - Confirmado no silicio: `echo ok` e `echo segunda` (§49).
- [x] **0.0b Root FS na DRAM**: FS de console (19,6 KB) em `.dramro`;
  o IROM e a IRAM do S3 sao instruction-only (dado byte a byte da'
  LoadStoreError).  FS completo (200 KB) fica para a PSRAM.
- [x] **0.1a PSRAM no kernel** (rounds 53-54, §50-§51)
  - Init octal no proprio kernel (`psram.c`), sem bootloader especial:
    pinos/IO_MUX, CS1, registradores de modo via ROM (ABI windowed,
    `callx8`), fases do cache e MMU.  8 MB mapeados em
    0x3C800000-0x3D000000 (entradas 128-255).
  - **Fase lenta (20 MHz) antes dos comandos de registrador** — e' o que
    a IDF faz em `mspi_timing_enter_low_speed_early()`; o silicio falhava
    a 80 MHz lendo os MRs (todos devolviam 0x2b).  §51.
  - PSRAM a 40 MHz no cache (sem tuning, que a IDF so' exige acima de 40;
    cai para o clock da sonda se o teste falhar); flash intocado (80 MHz).
  - Pool: 268 KB DRAM + 8064 KB PSRAM (2083 paginas); framebuffer em
    0x3C800000.  Fallback: sem PSRAM o kernel sobe com 164 KB.
  - De quebra: a MMU do cache e' compartilhada entre I e D; o DROM saiu
    de 0x3C010020 (entrada 1, colidia com a 2a pagina do IROM) para
    0x3C400020 (entrada 64) e o app_desc passou a ser lido.
  - Falta: confirmar no Sticky (`psram: ok`, "8332 KB livres", `[YI]`).
    O init agora imprime o dump de registradores/efuse/IO_MUX antes de
    cada etapa (§51.3) — o log do console decide o proximo passo.
- [x] **0.1b root FS completo no DROM** (§52): `.dromro` + `mkroot.py`
  parametrizado + escolha das tabelas em runtime (fallback para o FS de
  console).  108 qids / 210.979 B, soma 0x17979579 (§58.6).
- [x] **0.2 Corrigir o `spawn command` do wm** (§53.1): era o GC varrendo
  o pool errado (`heapmem == mainmem`); com tres pools o filho do
  `spawn` roda.
- [x] **0.3 Print do "About Inferno"** (§55/§56): framebuffer -> PNG
  (`out/fb-wm.png`), e a mesma imagem no painel e-ink.
- [x] **0.4 Toolbar + shell window** (`wm/toolbar`, `/dis/sh.dis` completo).
  (`out/fb-toolbar.png`, QEMU: barra de 32 px com o icone do start e o
  botao "Log"; About do wm inteiro).  De quebra: `/dis/sh.dis` virou o
  shell **completo** (41.262 B) -- o pequeno nao implementa a interface
  `Sh` que a toolbar usa (`stringlist2list`, `Context.*`), e o loader
  transformava o import faltante em frame nil (`mframe`), nao em erro de
  link.  Entraram `/dis/lib/arg.dis` (recompilado: o do tree tem
  assinaturas reais e o limbo do host usa 0), `/icons/tk/vitasmall.bit`
  e `/fonts/misc/latin1.6x13[.font]`; o `wmstart` passou a lancar a
  toolbar; o `layout()` da barra foi fixado em 32 px (o icone e' 32x32;
  antes a barra tinha 18 px e cortava); o `delete` de camada agora
  redesenha o About do root (`drawabout`) e o marcador 7x7 do touch
  saiu.  Falta gravar/fotografar no Sticky e fazer o menu ter comandos
  uteis (`/lib/wmsetup`, `wm/sh`): hoje ele tem so' 1 item ("shell") que
  ainda nao roda.  §59.
- [x] **0.5 Eventos de ponteiro / touch**: GT911 no I2C dos GPIO2/3 por
  bit-bang (`os/esp32s3/touch.c`), probe com reset por INT (0x5D/0x14,
  product ID "911"), polling de 20 ms e injecao por `mousetrack` no
  `#m`; o `wm` loga down/up (o marcador 7x7 era instrumentacao e saiu
  no §59).  Mapeamento
  retrato -> paisagem -> tela 400x240 (`swap180`).  Validado no QEMU
  (init falha limpo + `TOUCHTEST` prova o caminho ate' o refresh do
  e-ink); **no silicio o probe passa** (`911` em 0x5D, config 480x800,
  npts=5, canais 13 Tx/8 Rx, ganhos 1/2, checksum ok, chip acorda, clear
  e wake ok) e **com dedo de verdade o touch FUNCIONA**: 9 toques com
  coordenadas variaveis, `wm: touch down/up`, marcador 7x7 desenhado e
  refresh do e-ink com hash diferente; os cantos confirmaram o mapa
  swap180 (raw (431,767) -> tela (16,24) no canto sup. esquerdo; raw
  (437,19) -> (390,21) no sup. direito).  O caminho
  GT911 -> touch.c -> `mousetrack` -> `devpointer` -> `wm` -> marcador
  -> refresh esta' provado ponta a ponta (§57.9.1).  De quebra:
  `conf.nproc` 8 -> 16 com PSRAM (o touch estourava a tabela), a regra
  de que kproc nunca pode `return`, a nota de que `delay(1)` e' ~3-10 ms
  (nao 1 ms) neste port, e o `touch.o` dependendo do `.imgconf` no
  Makefile (senao a imagem sai misturada entre builds com/sem
  TOUCHDIAG).  O clique no X da titlebar fecha a janela do cliente Tk
  (confirmado pelo usuario no silicio).
- [x] **0.6 Clientes Tk no boot** (§58): o `wm/about` sobe como cliente,
  o `wm` aceita o `!reshape` e mapeia, e os widgets aparecem no e-ink
  (titlebar do `tkclient` + label).  A causa do `cachechars` era o
  `L""` (wchar_t de 2 bytes neste alvo) lido como `Rune` de 4: o laco
  passava do NUL e andava para fora da string.  De quebra: desenho de
  janela de cliente (camada) agora marca o painel
  (`devdraw.c:addflush` com `softscreen==0`), `/dis/wm/wmstart.dis`
  sobe wm+about sem argv, e `pelm/fffd.9` fechou o ultimo
  "getsubfont: can't open".  Validado no QEMU e **no silicio**
  (`out/panel-tk.jpg`: janela About do wm + janela do cliente Tk com
  titlebar e label no painel).  Falta so' recapturar o log (o dessa
  rodada saiu corrompido).  Os 3 quadradinhos pretos que nao estao no
  framebuffer sao ghosting dos marcadores da sessao anterior (as
  coordenadas batem, §58.8.1); o marcador 7x7 saiu no §59 e o passe de
  clear no primeiro refresh do boot continua pendente (opcional).
- [x] **0.7 I2C e sensores** (§60): o motor de bit-bang do touch
  (`touch.c`) virou `os/esp32s3/i2c.c` com dois barramentos e QLock por
  barramento, e entraram os drivers dos sensores reais do Sticky --
  RTC **PCF8563** (0x51, GPIO0/1), T/H **SHT40** (0x44), IMU
  **LSM6DS3TR-C** (0x6a/0x6b) -- mais o buzzer passivo do GPIO48 e o
  device `#S`, que expoe `/dev/{rtc,th,imu,buzzer,scan}` como texto.
  Entrou `rootimg/dis/cat.dis` (749 B) porque o FS nao tinha nenhum
  programa que lesse arquivo.  E' o merge, na arvore principal e sobre a
  toolbar do §59, do patch de uma sessao paralela (copia isolada); o
  patch aplicou limpo e nenhum arquivo da toolbar mudou.  FS completo
  114 qids / 251.371 B no DROM (251.644 B de 262.144 B, ~10,3 KB
  livres); app 696.608 B, entry 0x40378004, `ckimage.py` ok.  Validado
  no QEMU nas duas imagens (shell: `cat /dev/scan`, `cat /dev/th`,
  `echo 440 200 > /dev/buzzer`; wm+toolbar: 5 refreshes do e-ink, sem
  excecao).  Falta o silicio (gravar e fotografar), o PDM, o gauge
  BQ27220 e o LEDC.

## Fase 1 — InferNode + awesome-inferno (pesquisa e importacao)

- [ ] 1.1 Ler o InferNode (estrutura de build, limbo moderno, 9P, drivers).
- [ ] 1.2 Varrer o awesome-inferno (drivers, draw, rede, dispositivos).
- [ ] 1.3 Importar o que for barato e util (build, limbo, correcoes de modulo).

## Fase 2 — Memoria e tela reais

- [x] 2.1 PSRAM no kernel (ver 0.1): pool do Dis + framebuffer (§50/§51).
- [x] 2.2 Framebuffer 800x480 2bpp + driver e-ink do Sticky (§56):
      SSD1677, 4 tons, init + refresh grey no silicio; About Inferno no vidro.
- [x] 2.3 Pool do Dis na PSRAM (wiring do `conf.base1`).

## Fase 3 — Rede

- [ ] 3.1 9P sobre UART/USB-serial (rede "de verdade" mais barata).
- [ ] 3.2 WiFi: avaliar (a) blob Espressif em imagem separada exposta por 9P,
      (b) coprocessador ESP32 companion, (c) driver nativo (inviavel a curto prazo).
- [ ] 3.3 Bluetooth: mesma decisao da 3.2.

## Fase 4 — Modernizacao (outros kernels)

- [ ] 4.1 Estudar o que vale do FreeBSD (VFS/namespace, drivers de rede, TCP/IP).
- [ ] 4.2 Decidir o que portar: pilha TCP/IP isolada, drivers, ferramentas.
- [ ] 4.3 Integrar sem quebrar o modelo de namespaces do Inferno.

## Principios

1. Validar sempre no QEMU esp32s3 antes do hardware.
2. Um bloqueio por vez; documentar em `docs/port-plan.md`.
3. Preferir 9P/coprocessador a portar blobs fechados.
4. **Nunca** confiar no QEMU para o mapa de memoria do S3: ele nao modela o
   D/IRAM aliasado nem os caches (ver §45.2).  Conferir com `soc.h` e
   `esp_system/ld/esp32s3/memory.ld.in`.
