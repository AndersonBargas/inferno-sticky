# MERGE — imagem final: performance + terminal + FS gravável (Sticky)

Sessão de **consolidação** do projeto Inferno no ESP32-S3.  As três cópias
isoladas foram integradas na árvore principal e a imagem final foi
validada no QEMU.  **Nada foi gravado no Sticky** — o pai grava.

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-final.bin` (**gravar em 0x0**, 16 MB dio) | 16.777.216 | `1dcd66626617357fa5deed82f1eab9c152cd7e14033b0c581ee27b4c87ab65e7` |
| `inferno-os/os/esp32s3/kernel.bin` | 754.032 | `f8e3e2b26fcc832530c0d8b3a5536d76e141a355c6f6cb7827eeaa166c8c70f0` |
| `inferno-os/os/esp32s3/rootfs.img` | 576.896 | `39ab2192406bf000e8e05d1c721da511bcd28f57677868fda4ef626739f3ed6e` |
| `rootimg/dis/mesa.dis` | 51.961 | `4acfab6c21bdba4d60db3d59f87ba6c01619d9bf2813f95b228166bb7ecf96b6` |

O `flash-final.bin` foi gerado **depois** de todas as validações e **não**
foi bootado (a `data` está 0xFF em 0xe10000 — primeiro boot cria a
árvore).  Aviso: rodar essa imagem no QEMU **escreve no arquivo**
(`-drive if=mtd`); depois de um boot o sha256 vira
`878139ff8bea1c5d410c74ddcdf03ba9cadf086deeb1f90814a880f312165180`
(é o `/data` criado, 6 nós — dois boots seguidos dão exatamente esse
hash).  Grave sempre o de cima, pristine.

**entry `0x40378004`**, `.imgconf` =
`/dis/mesa.dis||||||||||1|||1|1|1||||||1||` (EPDPARTIAL=1, CPUMHZ=1,
BEAT=1, LATEINIT=1, WIFI=1; sem MESATEST/BUTTONSTEST).
`ckimage.py`: 5 segmentos, entry 0x40378004, checksum `0xd9`, `.iram.text`
e `.irom` iguais ao ELF, FS com soma conferida.  O log do build está em
`out/mkflash-final.txt` (mesmo padrão do `mkflash-touchfix.txt`).

FS: **174 qids / 151 arquivos / 575.807 B** de dados na partição
`rootfs` (imagem 576.896 B, soma `0xe2eefe18`).

## O que entrou, de onde

| origem | o que | onde |
|---|---|---|
| `esp32-perf` (§77/§78 de lá) | portão do GC (`dis.c` 1 a cada 256 + `memlow()`), `flushimage` fora do `loadchar`/`fontresize`, `subfontname` com o nome exato primeiro (`libinterp/draw.c`), `LOG2NFCACHE 7`, `fontpack` (5 `.pack`, 125.908 B) **sem preload no kernel**, `setupio` depois do 1º frame, `diff` fora do `commit`, compose por bandas (`redrawband`), `epd` decide o parcial (`monoable`+40%+`EPDPARTMAX`), instrumentação `perf:`/`beat procs=` | ver tabela de arquivos |
| `esp32-shell` | ficha **08 terminal** (`Ntab` 8, `TabW` 38, campo 304x32, saída rolável, histórico 16, `file2chan /mnt/mesa/term`, `sh -c`), `#|` no `devtab`, `dumpquiet` do fbdump (`screen.c`/`devcons.c`), teto do `uartputc` | `appl/mesa/mesa.b`, `conf.c`, `screen.c`, `uart.c`, `devcons.c`, `rootimg/dis/*` |
| `esp32-fs` | `/tmp` (`#R`, `ramfs.c`), `/data` (`#P` + `flashwr.c` + partição `data`), attrdb em `/data/lib/ndb/local`, `ls/mkdir/rm` | `ramfs.c`, `flashwr.c`, `flash.c`, `conf.c`, `main.c`, `fns.h`, `partitions.csv`, `rootimg/{tmp,data}` |

### Arquivos alterados/novos (árvore principal)

| arquivo | mudança |
|---|---|
| `os/port/dis.c` | portão do GC (`gccounter` 1/256 + `memlow()`); saiu o `print("up->iprog not nil")` |
| `os/port/alloc.c` | `memlow()` (= emu/port/alloc.c) |
| `os/port/devdraw.c` | perfil `perfdraw()` em volta do `memdraw`/`dstflush` (`'d'` e `'s'`) |
| `os/port/devcons.c` | `dumpquiet` (fbdump do shell) + `kprintmute` (console adiado do perf) |
| `os/port/portdat.h`, `portfns.h`, `proc.c` | `kprintmute`; `memlow()`, `nprocs()` |
| `libdraw/font.c` | sem `flushimage` no `loadchar` e no `fontresize` |
| `libdraw/fontpack.c` | **novo**: formato MFP1, `openfontpack`/`memcreadimage` |
| `libdraw/openfont.c` | reconhece MFP1 e monta da RAM (preload opcional, desligado) |
| `include/draw.h` | `LOG2NFCACHE 7`; protótipos do fontpack |
| `libinterp/draw.c` | `subfontname`: nome exato primeiro |
| `os/esp32s3/perf.c` | **novo**: `perfmark`/`perfnowus`/`perfdraw`/`perfdump` (3 linhas atômicas) |
| `os/esp32s3/klog.c` | `klogconsole(on)` (despejo do console adiado) |
| `os/esp32s3/beat.c` | `perfdump`/`klogconsole` de segurança; `procs=N/32` |
| `os/esp32s3/trap.c` | `klogconsole(1)` antes de imprimir exceção |
| `os/esp32s3/uart.c` | lock do console e teto do `uartputc` 2000 → 1.000.000 |
| `os/esp32s3/screen.c` | `dumpquiet`, `tok[32]`, `delay(30)` antes do FBSTART |
| `os/esp32s3/epd.c` | `EPDPARTMAX` (full de limpeza a cada 10 parciais); regra de área de 90% **removida**; `perfmark`/`klogconsole`/`perfdump` no r#1 |
| `os/esp32s3/main.c` | perfmarks, `flashwrinit`/`ramfsinit`/`datafsinit`/`kbind(#R,#P)`, `MESATEST` 5/6/7/8, **sem** a pre-carga do fontpack |
| `os/esp32s3/conf.c` | `#|`, `#R`, `#P` no `devtab` |
| `os/esp32s3/fns.h`, `Makefile` | protótipos e objetos (`perf.o`, `flashwr.o`, `ramfs.o`), `LATEINIT`, `FLASHWRTEST`, `mkfontpack.py` no `make rootfs` |
| `os/esp32s3/flashwr.c`, `ramfs.c` | **novos** (FS gravável) |
| `os/esp32s3/flash.c` | `partfind` → `flashpart` (não-static) |
| `os/esp32s3/linker.ld` | comentário: não pôr código em `.iram.text` (entry) |
| `appl/mesa/mesa.b` | merge perf+terminal (ver abaixo) + prints de init consolidados |
| `appl/test/termtest.b` | bancada do `sh`+`file2chan` (roda sem a Mesa) |
| `hostbuild/mkfontpack.py` | **novo**: gera/verifica os `.pack` |
| `scripts/pgm2png.py` | **novo**: PGM (P5, 1 byte/px) -> PNG com zlib puro (o host não tem Pillow; o `fbdumps.py` cai em PGM) |
| `rootimg/fonts/mesa/*.pack` | 5 packs (125.908 B) |
| `rootimg/dis/{mesa,ls,wc,date,mkdir,rm,termtest}.dis`, `lib/daytime.dis` | recompilados nesta árvore |
| `rootimg/{tmp,data}/` | pontos de montagem |
| `partitions.csv` | `data` nova em `0xE10000` (1984 KB); `rootfs` 12 → **10 MB** (offset `0x410000` igual) |
| `docs/port-plan.md` | §77 (esta consolidação) |

## O merge delicado: `mesa.b`

Base = o `mesa.b` da árvore principal (a mesma de onde as duas cópias
saíram); `git merge-file` com as duas pontas.  **Um** conflito: o bloco
de campos do `State` (perf: `scany0/1`; terminal: `tin/tlines/termio/...`)
— resolvido mantendo os dois.  O resto encaixou porque as mudanças são
em regiões distintas:

- perf: `setupio()` depois do 1º frame, `commit` = **um** `draw`
  (`readframe`/`diff` fora do caminho), `redrawband` do ack, cobertura
  hash/ASCII-por-construção, `openfont2(pack, plain)`;
- terminal: `Ntab 8`/`TabW 38`, estado e desenho da ficha 08, `term*`,
  `sh -c` por `file2chan`, `TgtTerm*` no `hittarget`.

O `readframe`/`diff`/`swapbuf`/`scany` ficaram como código morto (o
`commit` novo não os chama); remover mexeria no `status` — anotado no
§77.10 do port-plan.

## Fora do merge (de propósito)

- **Preload do fontpack no kernel: NÃO.**  O silício mediu pior:
  `dis0` 4,76 → **6,58 s** e `mesa: init fonts` 11,58 → **16,22 s**
  (log `out/boot-fontpack.log`).  Fica o `openfont` **sob demanda**: 1
  abertura do `.pack` por família e as 65 subfontes saem da RAM do pack
  (zero aberturas no compose).  `fontpackpreload()`/`fontpackdata()`
  continuam no `fontpack.c`, não chamados.
- **`touch.c` do perf: NÃO.**  A cópia de performance estava no round 76;
  a árvore principal já tinha o round 77 (status relido antes do clear,
  ponto+clear numa transação).  Ficou a versão principal.
- **Console adiado (`klogconsole(0)`):** desligado (uma linha comentada
  no `main`), com todo o mecanismo pronto.
- **`out/`, bootloader e `partitions.csv` das cópias** não se juntam;
  o bootloader continua vindo do `esp-idf` (via `mkflash.sh`).

## Dois consertos que só apareceram na consolidação

1. **`conf.nproc` 16 → 32.**  Com a Mesa, o boot já gasta 13 slots (VM
   da Mesa, uart, power, epd, beat, lateinit, touch, máquinas do Dis do
   `release()`).  Cada comando da ficha 08 pede 1-2 máquinas: medido no
   QEMU, `procs=13/16` → 15/16 → **16/16 no 3º comando**, com o `newproc`
   dormindo em "no procs" (sh e Mesa congelam).  Com 32 o mesmo teste
   estabiliza em **18/32** e passa de 10 comandos.  O `beat` agora
   imprime `procs=N/32` (`nprocs()` em `os/port/proc.c`).
2. **Prints do init da Mesa.**  Cada `sys->print` de um prog Dis é um
   handoff (~325 ms no silício).  Eram ~18 linhas (fontes + fases +
   config) ≈ 6 s; agora sai **1** linha de init (fontes/image/yaml/setup/
   frame1/setupio) + 1 de config + 1 de dica + a de cobertura + o
   `loop start`.  O detalhe por fase (papel/régua/body/compose/commit)
   foi para a constante `Verbose` (`con 0` na entrega; `con 1` e
   recompilar traz de volta).  Os `mesa: redraw(...) #N compose=..commit=..`
   continuam nos 8 primeiros commits.

## O primeiro frame: idêntico onde importa

O A/B foi feito **nesta árvore**, com o mesmo kernel, trocando só o
`mesa.b`:

| build | `epd: r#1` | runes |
|---|---|---|
| perf puro | **`hi=058ce0ad lo=9741e1a5`** | 198 |
| consolidado (perf + ficha 08) | `hi=5b107669 lo=95390b01` | 200 |

O frame do **perf puro é pixel-idêntico** ao pristino (os dois hashes da
especificação).  A diferença do consolidado é a **lombada**: 8 pestanas
de 38 px em vez de 7 de 40 px.  Dump do framebuffer nos dois builds
(`Ctrl-P` → `scripts/fbdumps.py`, PGM 400x240):

```
pixels diferentes: 774 de 96000 (0.806%)   bbox x=[101,392] y=[216,239]
392 tinta->papel, 382 papel->tinta
```

Acima de y=216 os dois frames são **byte a byte iguais**.  Os 2 runes a
mais são os dígitos da pestana "08" (o `utf8()` conta runes desenhados
por frame, não um conjunto fixo).  Ou seja: o requisito "primeiro frame
idêntico" está cumprido pelo merge de **performance**; a ficha 08 muda a
lombada por desenho (é o que o round 78 do shell entregou).  Se o pai
preferir o vidro idêntico ao de antes, a ficha 08 pode sair (voltar
`Ntab 7`/`TabW 40` e usar o `mesa.b` do perf) — mas aí não há terminal.

## Validação (QEMU)

| o que | log / imagem | resultado |
|---|---|---|
| boot da imagem entregue | `out/final-boot-qemu.log` | `epd: r#1 hi=5b107669 lo=95390b01`; `mesa: init ... frame 1 ok (40 ms)`; `mesa: texto UTF-8: 200 runes, 0 glifos ausentes`; `fs: /tmp=8 /data=9`; `datafs: 6 nos`; `wifi: shim ... ok`; `procs=13/32`; sem `panic`/`Broken` |
| perf puro (A/B) | `out/frame-perfonly-qemu.log` | `epd: r#1 hi=058ce0ad lo=9741e1a5` |
| frames A/B | `out/frame-perfonly-01-dump.png.pgm`, `out/frame-merged-01-dump.png.pgm` | 774 px, só y=216..239 |
| terminal (teclado virtual) | `out/term-kbd-qemu.log` + `out/term-kbd2-0*.png` | `term: exec echo oi` → `oi`; `cat /dev/time`; `ls /dis` (9 linhas); `term: historico 1/3: ls /dis`; 5 dumps |
| terminal (UART + FS) | `out/term-fs2-qemu.log` | 10 comandos (`echo oi`, `cat /dev/time`, `ls /dis`, `ls /`, `echo oi > /tmp/x`, `cat /tmp/x`, `echo oi \| cat`, `ls /tmp`, `echo salvo > /data/notas/n.txt`, `cat ...`); `procs=18/32` |
| FS no shell de console | `out/shelltest-qemu.log` | `/tmp/x` → `oi`, `echo oi \| cat` → `oi`, `ls /` → 11 entradas, `/data/notas/n.txt` → `salvo`, `cat /data/ctl` → `0 registros, 7 nós` |
| persistência | `out/final-persist-qemu.log` | 2º boot da **mesma** imagem (a que o terminal escreveu): `datafs: replay: 8 registros, 7 nos, 338 bytes` |
| ficha 06 (som) | `out/config-qemu.log` + `out/config-0*.png` | boot `som desligado`; tap na linha 0 → `mesa: som ligado`; de novo → `desligado`; `ficha06-off` e `ficha06-off2` com o **mesmo** hash de frame |
| parcial / troca de ficha | `out/term-kbd-qemu.log` | tap na pestana 08 → `epd: r#3 ... part=1 nchg=24460`; ack `part=1 nchg=56`; teclas `part=1`; o 11º parcial → `part=0` (`EPDPARTMAX`) |
| `ckimage.py` | build | 5 segmentos, entry `0x40378004`, checksum `0xd9`, FS soma `0xe2eefe18` |

Screenshots: `out/term-kbd2-02-term-echo.png` (`› echo oi` / `oi`),
`out/term-kbd2-03-term-time.png`, `out/term-kbd2-04-term-ls.png`,
`out/term-kbd2-05-term-hist.png`, `out/config-02-ficha06-on.png`.

## Como reconstruir

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
# (ls/wc/date/mkdir/rm/termtest/daytime idem, se o fonte mudar)
cd os/esp32s3 && make rootfs && make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
cd ../../.. && ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-final.bin inferno-os/os/esp32s3/rootfs.img
```

`make rootfs` **antes** de `make image` (o `rootfs-full.h` com o número de
qids entra no `rootsel.o`) e regenera os `.pack` (o `mkfontpack.py`
verifica cada um lendo de volta e comparando com os arquivos originais).

Testes sintéticos (só QEMU; **a imagem de entrega não leva nenhum**):

```
MESATEST=5  ficha 08: abre a pestana, toca o campo, digita echo oi/cat /dev/time/ls /dis, ↑ histórico
MESATEST=6  ficha 08 pelo UART (stdin do QEMU) — é o que exercita /tmp e /data
MESATEST=7  troca de ficha (02, 03, volta) — era o 5 na cópia de performance
MESATEST=8  ficha 06: abre, toca a linha 0 (som liga/desliga)
```

## O que esperar no Sticky

1. Gravar `out/flash-final.bin` em **0x0** (16 MB, dio) e ligar.
2. Boot: `rootfs ... 174 qids, 151 arquivos`, `flashwr: particao 'data'
   em 0xe10000`, `datafs: /data pronto (6 nos)`, `fs: /tmp=8 /data=9`,
   `wifi: shim ... ok`, `procs=13/32` no beat.
3. `epd: r#1 hi=5b107669` no primeiro refresh (a lombada tem 8 pestanas;
   o corpo é o mesmo da imagem anterior).
4. `mesa: init ... frame 1 ok` + `200 runes, 0 glifos ausentes` +
   `mesa: loop start`.  A linha `perf: boot.../2.../3` sai no fim do r#1
   (com `reset->app=NNNms`), seguida de `perf: desenho` e `perf: gc`.
5. Tocar **08** → terminal: `› echo oi` / `oi`; `cat /dev/time`; `ls
   /dis`; ↑/↓ histórico; digitar no UART com a ficha aberta também
   entra (o teclado virtual fecha no retorno).
6. `/tmp` (RAM) e `/data` (flash): `echo oi > /tmp/x` · `cat /tmp/x` ·
   `echo salvo > /data/notas/n.txt` · desligar/religar · `cat
   /data/notas/n.txt` → `salvo` (o boot seguinte imprime `datafs:
   replay: ...`).
7. **06** → som: nasce **desligado** (`buttons: som desligado (padrao)`);
   tocar a linha "som" liga (`mesa: som ligado`) e desliga de novo.
8. Intocados: latch (`power.c`), touch wake, botões, sensores, WiFi shim,
   teclado da ficha 03, e-ink.

## Riscos / como voltar atrás

- **`data`**: a partição nova reduziu o `rootfs` declarado de 12 para
  10 MB (o FS usa 576 KB; o offset não mudou).  Sem a `data` o `/data`
  fica só com a raiz e o resto do sistema segue — para voltar, use o
  `partitions.csv` antigo (`rootfs 0xbf0000`, sem `data`) e recompile
  `conf.c` sem os devices `#R/#P` (ou deixe como está: o `datafs`
  degrada limpo com `datafs: sem a particao 'data'`).
- **Primeiro refresh com `datafsinit` adiantado**: o replay/árvore do
  `/data` empurra o `epdinit`; no QEMU o r#1 fica ~1,5 s (bem abaixo do
  watchdog de 6 s).  No silício a faixa é 1-2 s.
- **Ficha 08 e `conf.nproc`**: o terminal precisa dos 32 slots; se
  voltar para 16, o 3º comando congela (`no procs`) — não é regressão da
  Mesa, é a tabela de procs.
- **Prints**: com `Verbose con 0` o log do compose fica resumido; para
  depurar de novo, `Verbose: con 1` no topo do `mesa.b`.
- **`lo=` do r#1**: `lo` é o FNV do plano antigo (0x26), que depende do
  fallback do SPI2 no meio do refresh; ele varia entre execuções no QEMU
  (§77.7 do perf).  Quem identifica o frame é o `hi`.

## Pendências (documentadas, não feitas)

- Limbo do compose (~6 s no silício para 137 retângulos + 50 textos) — o
  próximo degrau é uma display list em C.
- `yaml` (2,1 s no silício) e o `image` de 96 KB (1 s): parser em C /
  pré-parse no build.
- `lateinit` com teto de 5 s: com o primeiro frame rápido o teto só
  estoura se o painel não responder; subir para 60 s tira a contenção
  residual (o `ref1` desta imagem no QEMU saiu ~2,4 s).
- Código morto do `diff` no `mesa.b` (~2 KB no `.dis`).
- Console adiado (`klogconsole(0)`) — ligar quando o boot estabilizar.

---

# Consolidação 2026-12-13 — as quatro frentes no repo público

O repositório público estava **incompleto**: o README já descrevia trabalho
que só existia em cópias isoladas.  Esta sessão trouxe três das quatro
frentes; a quarta (rede emulada) ficou de fora de propósito.

## O que entrou

| frente | origem | commit | validação |
|---|---|---|---|
| `/data` configurável (attrdb em `/data/lib/ndb/local`, `config chave=valor` no ctl) e `DATARO=1` | `~/repos/esp32-data` | `fs: import the /data attrdb config layer and DATARO` | QEMU: defaults 6 nós/363 B; `config som=ligado` lê de volta `ligado`; 2º boot `replay: 7 registros ... append em 0x0+1176` |
| benchmark do Dis (`appl/bench/bench.b`, `scripts/bench.sh`), instrumentação `DISPROF`/`DISPAIR` (desligada por default) e `docs/{dis-performance,gc-options,infernode-notes}.md` | `~/repos/esp32-vm` | `dis: add the Dis benchmark and DISPROF instrumentation` | QEMU: 12 testes, 5,8-6,1 M instr/s, top-16 e modos de endereçamento |
| WiFi Fase B/C: PHY/clock, `ppTask`, kproc dos `ets_timer`, bloqueio de semáforos/filas/event groups, autoteste de janela, scan | `~/repos/esp32-wifi` | `wifi: import Phase B/C from esp32-wifi (ppTask, blocking, scan)` | QEMU (`WIFI=3 WIFIPHY=0`): `blocktest ok (wb 0->8->4, tick 4->4)`, ppTask em `_queue_recv`, 27 slots, timer rodando |

O `docs/port-plan.md` ganhou §86-§89 com os rounds importados (Fase B,
Fase C, o traço do `start` e o `kprocpri`); as referências `§NN` no código
foram renumeradas para apontar para lá.  O `docs/README.md` e o
`README.md` foram atualizados (WiFi, flags e novos documentos).

## O que ficou de fora

**Rede emulada no QEMU (9P sobre `open_eth`, `QEMUNET=1`)** — `~/repos/esp32-net`,
round 78.  É uma frente grande e de QEMU-only: driver `openeth.c`, `#l`/`#I`/`#M`,
a pilha `os/ip` inteira compilada no kernel, `devmnt`/`dial`/`netaux`/`nocache`,
`appl/net/netmount.b`, servidor 9P no host e `docs/net-qemu.md`.  A cópia é
anterior aos rounds 79-85 e mexe em `main.c`, `conf.c`, `fns.h`, `stubs.c`,
`devcons.c` e `Makefile` — justamente os arquivos mais alterados depois.  O
merge exigiria reaplicar cada hunk `#ifdef QEMUNET` sobre o master atual e
revalidar o build de hardware; ficou para uma sessão própria, com o roteiro
do `MERGE.md` da cópia (que continua sendo a referência).

## Estado dos artefatos ao fim

- imagem de uso (`INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1`):
  `kernel.bin` 765.344 B, `rootfs.img` 603.152 B (175 qids), `ckimage.py` OK;
- screenshot do toque na ficha 01: `docs/img/qemu-toque-ficha01.png`,
  sha256 `5b1a4a2c5ba209ba9df084acd14ef2614c025b05d9b3323c47a5301c93ceaf38`
  (reproduzido **idêntico** no QEMU nesta árvore);
- `make image` sem `WIFI`: 502.144 B, sobe o shell no QEMU;
- `WIFI=3 WIFIPHY=0`: 800.368 B, Fase C validada; `WIFI=1` continua sem
  puxar o `libphy` e sem `esp_wifi_init_internal` (pull mínimo).
