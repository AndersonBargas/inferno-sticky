# Build reprodutível e CI

Tudo o que vai para a flash sai do fonte com um comando, no mesmo ambiente
que o CI usa: a imagem Docker `espressif/idf:v5.5.6` (Ubuntu 24.04 com o
toolchain Xtensa `esp-14.2.0_20260121`, esptool 4.12.0, cmake, ninja, gcc,
bison e o QEMU da Espressif `esp_develop_9.2.2_20260417`). A imagem existe
para x86-64 e arm64, então roda igual no Linux e no Mac (Docker Desktop).

```sh
./scripts/docker-build.sh                 # tudo, nas duas placas (~2 min)
./scripts/check-tree.sh                   # o que foi regenerado bate com o git?
./qemu/build.sh                           # QEMU com os patches (uma vez)
./scripts/smoke-qemu.sh esp32s3-devkitc
./scripts/smoke-qemu.sh reterminal-sticky
./scripts/faulttest-qemu.sh               # imagem com FAULTTEST=1: falta de memória provocada
python3 scripts/healthtest-qemu.py        # a mesma imagem: travamentos e quedas do kernel
python3 scripts/stickyctl-qemu.py         # toques e capturas da tela pela serial
python3 scripts/keytest-qemu.py           # a mesma imagem: teclas que nenhum programa lê
python3 scripts/fonttest-qemu.py          # letras cuja fonte não está na imagem
python3 scripts/faultio-qemu.py           # I2C e flash que falham dentro do kernel (imagens: topo do script)
python3 scripts/sleeptest-qemu.py         # dormir e acordar, com erro ou kill em cada etapa (imagem: topo do script)
python3 scripts/clocktest-qemu.py         # relógios no fim da faixa (o topo do script diz como fazer as imagens)
```

## O que o build faz

`scripts/build-all.sh` roda os passos em ordem (`STEPS="limbo headers dis
bootloader kernel"` escolhe quais; `BOARDS=` escolhe as placas):

| passo | script | saída |
|---|---|---|
| limbo | `hostbuild/build-limbo.sh` | `out/host/limbo`, nativo, do fonte em `inferno-os/limbo` |
| headers | `hostbuild/gen-headers.sh` | `inferno-os/libinterp/{runt,sysmod,...}.h` (não versionados) |
| dis | `scripts/build-dis.sh` | todo `.dis` de `rootimg/` e `rootimg-console/` (versionados) |
| bootloader | `scripts/mkbootloader.sh dio` | `out/bootloader/bootloader/bootloader.bin` (IDF, DIO 80 MHz) |
| kernel | `make rootfs`, `make image`, `scripts/mkflash.sh` | `out/<placa>/{kernel.bin,kernel.elf,rootfs.img,flash.bin}` |

O `limbo` versionado em `hostbuild/limbo` (Mac arm64) continua servindo para
o build nativo no Mac, mas o build reprodutível não depende dele: o
compilador é sempre recompilado do fonte e os headers e os `.dis` saem desse
compilador. Assim o kernel e os `.dis` nunca vêm de compiladores diferentes
(o erro `link typecheck` no boot).

## O que é conferido

- **`.dis` e tabelas do root FS** (`scripts/check-tree.sh`): depois do build,
  `rootimg*/dis/**/*.dis` e `inferno-os/os/<placa>/rootfs-*.[ch]` têm de sair
  idênticos aos versionados. Uma diferença quer dizer que alguém versionou um
  `.dis` de outro compilador, de um fonte antigo, ou esqueceu de versionar.
  A correção é rodar `./scripts/docker-build.sh` e versionar o resultado.
- **Kernel reprodutível**: o CI compila o kernel duas vezes e compara o
  sha256 de `kernel.bin` e `rootfs.img`. Não há data, hora nem caminho
  absoluto dentro deles.
- **Smoke test no QEMU** (`scripts/smoke-qemu.sh`), sempre no QEMU com os
  patches de `qemu/patches` (`qemu/build.sh`). O QEMU de fábrica da imagem
  não serve mais: o layout de OTA depende dos patches 0003 e 0004, e a tela
  do Sticky dos patches 0001 e 0002.
  - `esp32s3-devkitc`: o boot chega à VM Dis, e o shell da UART responde a
    `echo` e a um `ls | wc`.
  - `reterminal-sticky`: o boot cai direto no `wm` com o tema Paradiso;
    um toque no menu abre um shell, os comandos de ajuste digitados na UART
    chegam a ele, o teclado na tela acopla e sai, e o menu abre o About;
    sai um screendump em `out/smoke/`.
  - Os dois falham com `panic`, `link typecheck`, `Broken:`, `exception`
    ou `fatal` no log da UART.
- **Falta de memória provocada** (`scripts/faulttest-qemu.sh`): uma terceira
  imagem da `esp32s3-devkitc`, compilada com `FAULTTEST=1`, tem pontos de
  falha que uma release nunca leva. No boot, o `pooltest` nega aos três pools
  as arenas que eles pedem (pelo ponto de falha e com o `xalloc` de fato
  esgotado) e confere que `arenasize` e `nbrk` não mudam e que o pool volta a
  crescer quando a memória é devolvida. No shell, o `jitfault` faz o JIT
  falhar em cada uma das suas alocações, uma por vez
  (`echo fail N > /dev/jit`), e confere que o módulo responde certo,
  compilado ou interpretado, e que nada fica alocado depois de 200 cargas.
  Depois roda o `jitcheck` compilado e interpretado. A mesma imagem quebra
  de propósito o escalonador, as pilhas e o heap (`kerntest`) e põe pares 9P
  defeituosos dos dois lados de uma conexão (`styxfault`). O `procfull`
  bloqueia mais processos do que a máquina tem, e o `memfault` nega, uma por
  vez, cada alocação que o kernel faz numa montagem 9P e na criação de
  processos e canais: [`stability.md`](stability.md).
- **Queda de rede** (`scripts/netdrop/build.sh` e `scripts/netdrop/run.py`,
  uns 5 minutos): corta e devolve a conexão de montagens 9P, também com o
  kernel sem memória na hora da volta:
  [`9p-resilient.md`](9p-resilient.md#tested-in-qemu). Na mesma imagem,
  `scripts/netdrop/hold.py` (uns 2 minutos) abre conexões que ninguém lê e
  confere que a rede continua:
  [`stability.md`](stability.md#connections-nobody-reads-149). E
  `scripts/netdrop/kill.py` (uns 3 minutos) mata dezenas de programas com a
  rede muda e confere que o shell responde e que tudo volta ao que era,
  e `scripts/netdrop/late.py` (uns 2 minutos) atrasa, troca de ordem e repete
  as respostas 9P: [`stability.md`](stability.md#9p-149).
- **ChaCha20-Poly1305** (`scripts/test-ccpoly.sh`): os vetores da RFC 8439,
  todos os tamanhos até 256 bytes em todos os alinhamentos e etiquetas
  forjadas, no host. O cliente TLS inteiro é testado no QEMU por
  `scripts/tlstest/` ([`tls.md`](tls.md)), fora da CI.
- **Toques lidos tarde** (`scripts/test-pointer.sh`): a fila entre o touch e o
  sistema de janelas (`devpointer.c`) no host, com um leitor atrasado:
  [`stability.md`](stability.md#taps-read-late).
- **I2C, touch e microSD com falhas** (`scripts/test-bus.sh`): os drivers no
  host contra escravos e um cartão simulados, que somem, travam o barramento
  e voltam. Também a decisão de desligar com a bateria vazia
  (`test-batcrit.c`).

- **Queda de energia no `/data`** ([`datafs.md`](datafs.md)):
  `scripts/test-datafs.sh` roda o `ramfs.c` no host sobre uma flash simulada
  e corta a energia em cada comando dela; `scripts/powerloss-qemu.py data` mata o
  QEMU no meio de um `compact` e confere os arquivos no boot seguinte.
- **Queda de energia numa atualização** ([`ota.md`](ota.md)):
  `scripts/test-ota.sh` e `scripts/powerloss-qemu.py ota` fazem o mesmo com a
  troca de slot, do download ao `confirm`.
- **Queda de energia ao reinstalar um app** ([`datafs.md`](datafs.md)):
  `scripts/powerloss-qemu.py app` confere que sobra a versão antiga ou a nova,
  inteira.
- **Travamentos e quedas do kernel** ([`health.md`](health.md)):
  `scripts/healthtest-qemu.py` trava e derruba a imagem com `FAULTTEST=1` de
  19 jeitos e confere o watchdog, o registro da falha, o boot seguro e o aviso
  de processos presos um no outro.
- **Relógios no fim da faixa** ([`stability.md`](stability.md#clocks-151)):
  `scripts/clocktest-qemu.py` começa os contadores a um minuto do estouro.
- **Teclas que ninguém lê** ([`stability.md`](stability.md#keys-nobody-reads-142)):
  `scripts/keytest-qemu.py` digita até 3000 teclas para um programa que não lê o
  teclado e confere que o console continua e o aparelho não reinicia.
- **Letras sem fonte na imagem** ([`stability.md`](stability.md#letters-with-no-font)):
  `scripts/fonttest-qemu.py` abre no Acme, a partir do shell, um texto com
  cirílico, setas e kanji, e confere que as outras janelas continuam.
- **I2C e flash que falham** ([`stability.md`](stability.md#failing-i2c-and-flash-151)):
  `scripts/faultio-qemu.py` usa o `/dev/faultctl`, que só existe com
  `FAULTTEST=1`, para fazer falhar transações do I2C e comandos da flash
  enquanto o `/data` é escrito e compactado, numa atualização e com o touch
  em uso. O `mkrelease.py` recusa um kernel que tenha esse dispositivo.

## Caminho do fonte dentro do `.dis`

O compilador grava no fim de cada `.dis` o caminho do fonte `.b`. Antes ele
era absoluto (`/Users/anderson/...`, `/tmp/ext/sticky/...`), então o mesmo
fonte gerava bytes diferentes em cada máquina. O `build-dis.sh` agora passa
`ROOT=<repo>/inferno-os` ao limbo, que grava o caminho relativo à raiz do
Inferno (`/appl/cmd/cat.b`), como no Inferno original. Fora esse caminho, o
limbo compilado no Linux x86-64 gerou os mesmos bytes que os `.dis`
versionados (feitos com o limbo do Mac).

## O CI (`.github/workflows/ci.yml`)

Roda em todo pull request, em push no `master` e manualmente. O CI não puxa
a imagem Docker (o Docker Hub limita os downloads anônimos e a imagem tem
5 GB): ele instala a mesma IDF v5.5.6 no workspace, como na seção abaixo, e
guarda `esp-idf/` e `.espressif/` em cache. As versões do toolchain, do
esptool e do Python saem do mesmo `tools.json` da IDF que a imagem usa.

| job | o que faz |
|---|---|
| `build` | `build-all.sh` com a IDF do cache, `check-tree.sh`, segunda compilação do kernel com comparação de sha256; publica `images` (kernels, rootfs, flash, bootloader, limbo, logs) |
| `qemu` | compila o QEMU da Espressif com `qemu/patches`; fica em cache pelo hash dos patches e do `qemu/build.sh` (a primeira vez leva uns 15 min) |
| `smoke` | QEMU do cache + imagens do `build`: smoke das duas placas e os testes de falta de memória (`faulttest-qemu.sh run`), de travamento (`healthtest-qemu.py`) e de queda de energia (`powerloss-qemu.py`); publica os logs e o screendump |
| `clocks` | `clocktest-qemu.py`: os contadores de tempo passam do limite com o sistema em uso |
| `faultio` | `faultio-qemu.py`: transações do I2C e comandos da flash que falham dentro do kernel; `sleeptest-qemu.py`: o sono que falha, ou perde quem o pediu, em cada etapa |

O teste de resistência (`scripts/soak-qemu.py`, horas no QEMU abrindo e
fechando programas e medindo a memória em repouso) fica fora do `ci`, para
não atrasar os pull requests: roda à mão, em qualquer branch, pelo workflow `soak`
(a execução noturna está escrita e desligada). Ver [`soak.md`](soak.md).

## Montar o mesmo ambiente sem Docker

O build nativo do Mac (`scripts/env.sh`, README) continua igual. No Linux sem
Docker, o mesmo ambiente sai assim:

```sh
sudo apt-get install -y build-essential bison git python3 python3-venv cmake ninja-build
git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git esp-idf
IDF_TOOLS_PATH=$PWD/.espressif ./esp-idf/install.sh esp32s3
. ./scripts/env.sh
./scripts/build-all.sh && ./scripts/check-tree.sh
```

Os scripts procuram o toolchain, o Python do esptool e o QEMU em
`$IDF_TOOLS_PATH` (o `.espressif/` do workspace, ou `/opt/esp` na imagem).

O QEMU com a tela e o toque (`qemu/build.sh`) precisa, no Ubuntu:

```sh
sudo apt-get install -y libglib2.0-dev libpixman-1-dev libsdl2-dev \
    libgcrypt20-dev libslirp-dev ninja-build meson pkg-config
./qemu/build.sh
```

## Observações

- No Linux, o Docker grava `out/` e os arquivos regenerados como root.
  `DOCKER_USER=1 ./scripts/docker-build.sh` roda com o seu usuário.
- `hostbuild/hostinc/{Linux,MacOSX}/386/include/lib9.h` é a cópia do
  `lib9.h` do Inferno upstream (commit `36616fe5`) que o `build-limbo.sh` usa
  quando `inferno-os/<host>/` não existe, o caso normal num clone.
- O bootloader sai de `scripts/mkbootloader.sh` (IDF v5.5.6, DIO a 80 MHz,
  rollback de OTA). Ele grava a hora da compilação, então não entra na
  comparação de sha256; o kernel e o root FS entram.
