# Plano do port: Inferno no ESP32-S3

> **English summary — the body of this document is in Portuguese.** The text
> below is the development log kept as it was written, round by round; this
> summary is the reference for what the document contains and decides.
>
> **What it is.** The design plan and running engineering log of porting Inferno
> 4e to the ESP32-S3 / Seeed reTerminal Sticky. It starts with the port plan
> (§1–§9) and then records each bring-up round (§10–§89): what was tried, what
> the hardware measured, which hypotheses failed, and the fix that stayed. The
> "Status" line immediately below was written at the very beginning of the port
> and is kept for history — it no longer describes the project.
>
> **What it decides.** The port contract and ABI (GCC Xtensa `call0` kernel,
> `setlabel`/`gotolabel`, window overflow/underflow handlers); the image and
> memory layout (DROM, IROM, DRAM, 8 MB PSRAM); PSRAM octal init inside the
> kernel; the SSD1677 e-ink driver and its partial-refresh policy; the
> GT911/bit-banged I²C sensor stack; the writable `/data` log FS and `/tmp`;
> Mesa's integration and its one-refresh-per-tap rule; and the WiFi blob shim
> (vtable, trampolines, ISR dispatch).
>
> **What remains open.** The WiFi radio (stalls at the MAC handshake), BLE, the
> SD card, rotation/scale, brownout safety, light sleep, and performance work
> (compose of a full card is still ~1.5 s on hardware). The `§NN` references are
> used by the kernel comments and the other documents.

Status: ambiente pronto e primeira fatia verificada (kernel bare-metal bootando
> no QEMU). O que falta é o port do kernel do Inferno propriamente dito.

## 1. Escopo do MVP

Ordem de valor, do mais barato ao mais caro:

1. **Kernel no console**: `main()` do Inferno → `confinit` → `procinit` → shell
   (`sh`) lendo/escrevendo no UART0. Nada de rede, nada de display.
2. **Armazenamento**: SD (SPI) ou uma partição "root" no flash para os `.dis`.
3. **Display e-ink + touch**: driver SPI do painel (4 tons de cinza) + `draw`
   device; touch por I2C.
4. **Rede**: 9P sobre USB-serial para o Mac (mais realista) ou Wi-Fi (ver §6).

## 2. Contrato do port (o que `l.s` precisa entregar)

O kernel `os/port` é agnóstico; cada port fornece um punhado de símbolos. Olhando
`os/ks32/l.s` (ARM) como referência, o mínimo é:

| símbolo | função |
|---|---|
| `_startup` | entrada: pilha, BSS, chamar `main()` |
| `setlabel` / `gotolabel` | troca de contexto (salvar/restaurar registradores) |
| `splhi` / `spllo` / `splx` / `splxpc` / `islo` | mascarar/restaurar interrupções |
| `_tas` | test-and-set para locks |
| `gotopc` | salto para um PC arbitrário |
| `getcallerpc` | obter PC do chamador |
| vetores de exceção/IRQ | no Xtensa: `exc`/`int` levels, não vetores ARM |

No Xtensa LX7 não há banco de registradores trocável como no ARM; a troca de
contexto é salvar/restaurar a janela de registradores (`a0..a15`) na pilha do
processo e apontar `a1` para a pilha nova. Com a ABI `call0` (a mesma do
`hello/`) não há *register windows* rotativos, o que simplifica muito.

## 3. Layout de memória proposto

```
DROM  0x3C010020   .rodata            (flash mapeado, 4 MB)
IROM  0x42000020   .text              (flash XIP)
DRAM  0x3FC88000   .data/.bss, pilhas (480 KB SRAM)
PSRAM 0x3C000000   heap do kernel e do Dis (8 MB, NÃO executável)
```

- `KTZERO = 0x42000020` (mesma convenção da IDF; ver README §"aprendemos na marra").
- Pools do Inferno (`mainmem`, `heapmem`) em PSRAM; pilhas e caminho quente em SRAM.
- O `poolsizeinit()` do `main.c` do port decide a divisão (ver
  `os/*/main.c` e a doc "memory saving" do projeto inferno-ports).
- PSRAM exige inicialização do controlador (a IDF faz no bootloader; se
  usarmos só o bootloader dela, já vem pronto).

## 4. Toolchain: GCC, não o compilador Plan 9

Não existe `5c` para Xtensa (o Forsyth fez assembler e ~3/4 do loader em 2019,
mas não publicou). Duas rotas:

- **(A) GCC Xtensa** (`xtensa-esp32s3-elf-gcc`, já instalado): compilar
  `os/port` + o port com `-mabi=call0 -mlongcalls`, reescrever só o `l.s` em GNU
  as. É a rota do plano.
- **(B) Terminar o backend Plan 9** (`5c/5a/5l` para Xtensa): meses de trabalho,
  sem ganho prático.

Pontos de atrito conhecidos da rota A, em ordem de risco:

1. **Convenções do compilador Plan 9 no código do kernel**: `#pragma` de
   empacotamento, `vlong`, e a convenção de "static base" (R12/SB no ARM). Com
   GCC isso vira endereçamento absoluto normal — mas qualquer `l.s` que use SB
   precisa ser reescrito, não portado.
2. **`setlabel`/`gotolabel`**: implementar em asm conhecendo o layout de
   `Label` (jmp_buf-like) e a ABI call0.
3. **`-mtext-section-literals`**: o `l32r` só alcança 256 KB para trás. No
   `hello/` os literais ficam antes do texto; num kernel grande é preciso
   ordenar por função (`.literal.foo` antes de `.text.foo`) ou desligar a
   geração automática e usar pools por arquivo.
4. **Exceções/interrupções Xtensa**: níveis 1–7, `EPS`/`EPC`, e a diferença
   entre exceção (síncrona) e interrupção. O timer do sistema (CCOMPARE) entra
   aqui.
5. **Sem FPU double**: o Inferno usa `double`; o S3 só tem FPU single. O caminho
   é emulação por software (o port Cortex-M já faz isso via exceção de
   instrução indefinida — no Xtensa seria via `IllegalInstruction`).

## 5. Ordem de implementação (cada passo é verificável no QEMU)

1. `os/esp32s3/`: `mem.h`, `dat.h`, `fns.h`, `mkfile` (ou Makefile) que compila
   `os/port` com GCC e linka com o `linker.ld` do `hello/`.
2. `l.s`: `_startup` (pilha, BSS, `main`), `setlabel`/`gotolabel`,
   `spl*`, `_tas`, `gotopc`.
3. `main.c`: `confinit` com um "mapa" de memória (SRAM + PSRAM), `poolsizeinit`,
   `poolinit`, `trapinit`, `printinit`, `uartinstall`, `clockinit`, `procinit`.
4. `uart.c` + `clock.c`: UART0 (já sabemos que funciona) e timer CCOMPARE para
   preempção.
5. `links()` + `chandevreset()`: primeiro só `cons`; depois `root`/`sd`.
6. Rodar `init`/`sh` do Inferno (os `.dis` vêm embutidos no kernel via
   `devroot`/`root` ou de uma partição).

Critério de saída do passo 6: prompt `;` no UART do QEMU.

## 6. Riscos e decisões pendentes

- **Wi-Fi**: o stack é blob fechado acoplado ao FreeRTOS/IDF. Duas saídas:
  9P por USB-serial para o host, ou um "co-processador de rede" (o próprio
  ESP32 rodando IDF + servidor 9P) — que é a opção que preserva o resto do
  sistema.
- **JIT**: desligado (PSRAM não é executável). Interpretador a 240 MHz deve
  bastar; medir depois.
- **e-ink**: o QEMU não emula o painel; o `draw` device pode ser validado no
  framebuffer RGB virtual da máquina `esp32s3` antes do hardware.
- **PSRAM e cache**: acesso a PSRAM passa pelo cache; coesão com DMA (SD, SPI)
  exige cuidado.
- **Tamanho da imagem**: a partição factory default é 1 MB; o kernel do Inferno
  com `.dis` embutidos provavelmente passa disso — aumentar a partição no
  `partitions.csv`.

## 7. O que já foi verificado

- QEMU `esp32s3` nativo em arm64, com PSRAM/MMU emuladas.
- Pipeline `ELF próprio → esptool elf2image → merge_bin → boot`: funciona.
- UART0 por MMIO direto, sem IDF: funciona.
- Restrições de layout da imagem (2 segmentos mapeados, offset `0x20`,
  `esp_app_desc_t`): documentadas no README.

## 8. Referências

- Inferno ports em microcontroladores: <https://dboddie.github.io/inferno-ports/>
- Documentação de port (booting, preemption, memória): <https://github.com/dboddie/inferno-ports-doc>
- Paper IWP9 2024: <https://github.com/dboddie/inferno-cortex-m-paper>
- QEMU da Espressif: <https://github.com/espressif/qemu>
- Mapa de memória S3: `esp-idf/components/soc/esp32s3/include/soc/soc.h`

## 9. Build com GCC: receita que funciona (verificado)

O `os/port` **compila** com o GCC Xtensa. A receita:

```sh
xtensa-esp32s3-elf-gcc -mabi=call0 -mlongcalls -mtext-section-literals \
  -Os -ffreestanding -std=gnu89 -fplan9-extensions -fcommon \
  -nostdinc -Iinclude -IInferno/xtensa/include -Ios/esp32s3 -Ios/port -Ilibinterp \
  -c os/port/alloc.c
```

O ponto decisivo é **`-fplan9-extensions`**: o `portdat.h` usa membros
anônimos nomeados pelo tipo (`struct Proc { ... Lock; ... }`), que é extensão
do compilador Plan 9. Sem essa flag o GCC descarta o membro e o kernel não
compila.

Estado em 2026-11-05: **57 de 82** arquivos de `os/port` compilam. Um único
patch em `os/port/portdat.h` foi necessário:

```c
struct Alarms {
	QLock;
	Proc*	first;	/* era head: colide com QLock.head promovido pelo GCC */
};
```

(`Alarms` não é usado em lugar nenhum; o campo foi renomeado só para o GCC
aceitar a promoção do membro anônimo.)

O que ainda não compila:

- **devices opcionais**: `devpci`, `devsd`, `ether*`, `flash*`, `devi2c`,
  `devns16552`, `devaudio`, `devdraw` (precisa de `screen.h`), `cis`.
- **headers gerados pelo `mk`** (`runt.h`, `errstr.h`): `exception.c`,
  `inferno.c`, `devsrv.c`, `devprog.c`, `proc.c`. São gerados a partir de
  `libinterp` e das strings de erro — precisam de uma etapa de geração no
  nosso Makefile.
- **`fpi.c`/`fpimem.c`**: emulação de double. Alternativa: deixar o GCC emitir
  chamadas de soft-float (`__adddf3` etc. do libgcc) e não usar o fpi.
- **`portclock.c`**: falta o global `Active active` (definido no `main.c` de
  cada port).

## 10. Estado em 2026-11-05: kernel boota e imprime

`inferno-os/os/esp32s3` compila e linka com GCC, e a imagem boota no QEMU:

```
I (26) boot: Loaded app from partition at offset 0x10000

Inferno
esp32s3: 476 KB livres, 119 paginas
hello mundo 42 x
```

O que isso prova: startup Xtensa, linker script, imagem de app da IDF,
`print`/`vseprint` do libkern e o cálculo de memória do `confinit`.

### Três incompatibilidades de ABI (as que realmente travavam)

1. **`USED(x)` é builtin do compilador Plan 9**, não macro. Com GCC vira
   `undefined reference to 'USED'`. Solução: `-D'USED(...)=((void)0)'` e a
   mesma macro em `os/esp32s3/dat.h`.
2. **`va_list` do Plan 9 é `char*` com todos os argumentos na pilha**; a ABI
   call0 do GCC passa em registradores. O `print("...%s", "mundo")` imprimia
   `<nil>`. Solução: ramo `#ifdef __GNUC__` em `Inferno/xtensa/include/u.h`
   usando `__builtin_va_list`/`__builtin_va_arg`.
3. **O libgcc do toolchain é compilado na ABI windowed**, incompatível com
   `-mabi=call0` (o linker avisa "ABI does not match"). Solução: não linkar
   libgcc e implementar `__udivdi3`, `__umoddi3`, `__lshrdi3`, `__ashldi3`
   em `stubs.c`.

### Como compilar e rodar

```sh
cd inferno-os/os/esp32s3
make            # kernel.elf
make image      # kernel.bin
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin /tmp/flash.bin
./scripts/runqemu.sh /tmp/flash.bin 8
```

### O que falta para o shell

- `devcons`/`dev`/`qio`/`chan`: a camada de devices inteira, com `devtab[]`
  (gerado pelo `mkdevlist` no build original; aqui precisa ser escrito à mão
  ou gerado por script).
- `proc.c` + `taslock.c`: scheduler, `waserror`/`error`, locks — hoje
  substituídos por stubs single-threaded.
- `alloc.c`/`xalloc.c`: pools de memória (hoje o `confinit` calcula, mas
  ninguém aloca).
- `clock.c`/`trap.c`: CCOMPARE, vetores de exceção/interrupção Xtensa e
  preempção.
- PSRAM como segundo banco (`conf.base1`), depois de inicializar o
  controlador.
- `init`/`sh` em Dis: precisa do `libinterp` (runt.h gerado) e do `devroot`
  com os `.dis` embutidos.

## 11. Round 2: pools dentro do kernel, PSRAM ainda nao

O kernel agora linka `alloc.c`/`xalloc.c` e inicializa os pools
(`poolinit`/`poolsize`), continuando a bootar:

```
Inferno
esp32s3: 476 KB livres, 119 paginas
hello mundo 42 x
```

Para isso foi preciso contornar mais dois pontos do kernel:

- `SET(x)` tambem e builtin do compilador Plan 9 (usado no `ARGEND` do
  `libkern`) → macro variadica no `dat.h`.
- `alloc.c` chama `currun()` (do `dis.c`), `ilock`/`iunlock`, `setpanic`,
  `putstrn` e `debugkey` → stubs em `stubs.c` enquanto nao ha Dis nem
  devcons.

### PSRAM: por que ainda nao

A janela `0x3C000000` e compartilhada entre o DROM do flash e a PSRAM. Sem o
controlador inicializado, o acesso gera `LoadStoreError` (EXCCAUSE=3) — foi
exatamente o que aconteceu na primeira tentativa.

Descobrimos que o exemplo `hello_world` da IDF 5.5 liga
`idf_build_set_property(MINIMAL_BUILD ON)` no proprio `CMakeLists.txt`. Com
minimal build, **os componentes nao exigidos nem entram no Kconfig**, e por
isso `CONFIG_SPIRAM` era "unknown kconfig symbol" — o `sdkconfig.defaults`
era descartado silenciosamente. Desligando o minimal build, o `sdkconfig`
passou a ter `CONFIG_SPIRAM=y` / `CONFIG_SPIRAM_MODE_OCT=y`.

Porem o `bootloader.bin` gerado continua sem `CONFIG_SPIRAM` no seu
`sdkconfig.h`, e nao imprime as mensagens de inicializacao da PSRAM. Ou seja:
ou a inicializacao da PSRAM nesta versao e feita pelo app (e um kernel
bare-metal teria que faze-la), ou falta alguma opcao. Isso vira uma tarefa
propria:

1. Confirmar onde a IDF 5.5 inicializa a PSRAM (bootloader vs `esp_system`).
2. Se for no app, portar `esp_psram_init` (config do SPI, modo octal,
   mapeamento MMU) para o nosso `main.c`.
3. So entao `conf.base1 = PSRAM_BASE` / `conf.npage1` e um pool separado.

Enquanto isso, o kernel roda inteiro em SRAM (476 KB livres), o que ja e
suficiente para o console.

### Ambiente

`scripts/env.sh` agora exige ser carregado da raiz do workspace (ele valida a
presenca de `esp-idf/` e `.espressif/`) e poe `$IDF_PATH/tools` no PATH — sem
isso `idf.py` nao existe, porque o IDF nao instala o comando globalmente.

## 12. Round 3: processos e scheduler funcionando

O kernel agora sobe com a camada de devices real (`devcons`, `dev`, `qio`,
`chan`) e roda um processo de kernel:

```
Inferno
esp32s3: 468 KB livres, 117 paginas
hello mundo 42 x
proc: criando processo
proc: schedinit
kproc vivo
kproc vivo
...
```

Isso valida o caminho mais arriscado do scheduler:

- `newproc()`/`ready()`;
- `setlabel`/`gotolabel` (troca de contexto com a ABI call0);
- `kprocchild` + trampolim `kproctramp` no `l.s`: a pilha do processo novo
  recebe `[func, arg]` e o gotolabel cai no trampolim, que carrega `a2` com o
  argumento e faz `callx0`;
- `chandevreset`/`chandevinit` **dentro** do primeiro processo (chamar antes
  de existir `up` faz o `consinit` -> `kproc` derrubar o kernel).

Duas correções de compatibilidade apareceram:

- **`waserror()` e' macro por port** (cada `os/*/fns.h` define). Faltava na
  nossa `fns.h`; sem ela, devcons/qio linkavam contra um simbolo inexistente.
- `SET(x)` tambem e builtin do Plan 9 (ja tratado no round 2).

### O que falta para o shell

O gargalo agora e' o **Dis**, nao mais o kernel:

1. `libinterp` (interpretador Dis) compilado para Xtensa — ~50 arquivos, que
   dependem de `runt.h` (gerado pelo `limbo -a module/runt.m`) e `sysmod.h`,
   `drawmod.h` etc.
2. O `limbo` do repo so tem binario para Linux/PowerPC; para gerar esses
   headers vamos compilar o compilador Limbo para macOS arm64 ou achar uma
   copia dos headers gerados.
3. `init`/`sh` em Dis: **os `.dis` ja existem no repo** (`dis/sh.dis`,
   `dis/tiny/sh.dis`), entao nao precisamos do compilador para os programas,
   so para os headers do interpretador.
4. Um `root` minimo: `devroot` le um `rootdata[]` gerado por `mkroot`; vamos
   precisar embutir `/dis/sh.dis`, `/dev` e `/chan` (ou montar via devindir).
5. `devcons` + teclado: ler UART0 RX e alimentar `kbdq` (o `devuart`/`cons`
   fazem isso via `uartinstall`).

## 13. Round 5: Dis dentro do kernel (e o crash que falta debugar)

O kernel agora linka `libinterp` + `os/port/dis.c` + `os/port/inferno.c`
(177 KB) e tem um root mínimo com `/dis/hello.dis` e `/dis/sh.dis` gerado por
`hostbuild/mkroot.py` (`rootfs.c`, `rootdata[]` do devroot).

Estado: **boota e crasha** antes do primeiro print, em `_tas` chamado por
`lock` com ponteiro `0x10` (EXCVADDR=0x10). O backtrace tem só um frame:

```
PC 0x420000a6 = _tas
A0 0x420069fe = lock
EXCCAUSE=0x1d (StoreProhibited)
```

Hipótese principal: algum `lock(&x->lock)` com `x == nil` no caminho novo
(`disinit` -> `namec("#/")` -> walk do devroot, ou a inicialização dos pools
que o Dis usa). O print de diagnóstico (`disinit...`) não chega a sair, então
o crash é antes/durante o primeiro print do processo.

### O que foi preciso para linkar o Dis

- `os/port/inferno.c` (implementação dos builtins `Sys_*`), `dis.c`,
  `exception.c`, `dynld.c`.
- `os/esp32s3/modtab.c` com `modinit()` chamando `sysmodinit()` (o build
  original gera esse arquivo; só Sys é registrado — Math/Crypt/IPints saíram
  para não arrastar libmath/libsec/libmp inteiros).
- Stubs para o que o Dis referencia e não usamos: JIT (`compile`,
  `newdyncode`, `freedyncode`, `comvec`), rede (`kdial`, `klisten`,
  `kannounce`, `export`, `srvf2c`), `mntauth`/`mntversion`, `fpinit`,
  `modstatus`, `dbgexit`.
- **Soft-float**: o `xec.c` referencia `__adddf3`, `__divdf3`, `__fixdfsi`,
  `__ashrdi3` etc. O libgcc do toolchain é windowed ABI e não pode ser
  linkado com `-mabi=call0`; as rotinas foram implementadas/stubadas em
  `stubs.c` (as de 64 bits corretas; as de `double` devolvem o valor sem
  aritmética — o shell não usa `real`).
- Um ajuste em `include/mathi.h` (strtod) e os headers gerados por
  `hostbuild/gen-headers.sh`.

### Próximo passo

1. Debugar o crash: prints entre `namec("#/")`, `disinit` e o primeiro
   `print` do processo; checar `up->env->pgrp` e os locks do devroot.
2. Se o root/walk for o problema, montar o namespace manualmente
   (`cclone`, `namec`) como o `init0` dos outros ports.
3. Trocar `/dis/hello.dis` por `/dis/sh.dis` e validar o prompt.

## 14. Round 6: o kernel boota ate o Dis

Log atual:

```
Inferno
esp32s3: 412 KB livres, 103 paginas
hello mundo 42 x
proc: criando processo
proc: schedinit
disinit...
Initial Dis: "/dis/hello.dis"
```

Duas correções destravaram isso:

### 1. Leitura do DROM quebrada -> rodata na DRAM

Ler `0x3C010020` (janela DROM) devolvia lixo, enquanto IROM (`0x4200...`)
lia certo. Consequencia: `print()` imprimia memoria em vez de texto (o
`uartputs` recebia ponteiros de string invalidos), embora marcadores via
`uartputc` funcionassem.

Workaround no `linker.ld`: so o `esp_app_desc_t` fica no DROM (o bootloader
exige dois segmentos mapeados); todo o `.rodata` vai para uma secao
`.dramro` na DRAM, carregada pelo bootloader como segmento normal:

```ld
.rodata : { KEEP(*(.app_desc)) } > drom
.dramro : { *(.rodata .rodata.*) } > dram
```

Custo: ~10 KB de RAM (cresce com o kernel). A causa raiz do DROM continua
desconhecida — pode ser limitacao do QEMU da Espressif com a janela
compartilhada DROM/PSRAM no S3; vale reavaliar no hardware.

### 2. `eve` nulo -> panic no `devpermcheck`

`devpermcheck` faz `strcmp(eve, up->env->user)`. O port nunca definia `eve`
(os outros ports fazem `eve = strdup("inferno")` no `init0`).
Agora `main.c` define `char *eve = "inferno";`.

### Estado atual / proximo passo

Depois de `Initial Dis: "/dis/hello.dis"` o VM **nao produz saida e nao
crasha** — `vmachine()` entra em loop sem executar o modulo. Suspeitas, em
ordem:

1. `schedmod()`/`vmachine()` dependem do processo `up` e de `m->proc` que o
   `disinit` acabou de trocar; conferir `Prog`/`R` e o estado do scheduler.
2. O `accountant`/clock (`addclock0link` hoje e' stub) pode ser necessario
   para o VM acordar.
3. `Sys_print` cai em `kwrite(1,...)`; validar que fd 1 aponta para
   `#c/cons` (o `disinit` faz `kopen("#c/cons")` tres vezes).

## 15. Round 7: o VM carrega o modulo, mas o root devolve lixo

Instrumentando `disinit`/`readmod`/`devroot`:

```
Initial Dis: "/dis/hello.dis"
disinit: carregando /dis/hello.dis
readmod: kopen /dis/hello.dis
rootgen: name=nil s=0 nd=2 tab=hello.dis len=1070182296
readmod: fd=0
readmod: len=0
```

Ou seja: o `kopen` funciona, o walk do devroot acha o arquivo, mas
`tab->length` vem com um valor de endereco (0x3FC9....) em vez de 127. O
`readmod` entao le 0 bytes e trava.

Conclusao: o problema esta na tabela gerada em `rootfs.c`, nao no Dis.

Suspeitas (para o proximo round):

1. Layout de `Dirtab` (`name[KNAMELEN]`, `Qid`, `vlong`, `long`) — conferir
   `sizeof(Dirtab)` e `offsetof(length)` no compilador Xtensa contra o que o
   `mkroot.py` emite.
2. `rootdata`/`roottab` estao em `.data` (0x3fc89db0), logo abaixo do `end`;
   a pilha cresce de 0x3fcffff0 para baixo e pode ter invadido essa area se
   o caminho do Dis usar muita pilha (o que explicaria o valor ser um
   endereco de DRAM). Medir uso de pilha ou mover a stack para o topo da
   PSRAM/DRAM com guarda.
3. Alternativa mais simples: ignorar `Dirtab.length` e usar
   `*rootdata[q].sizep` no `rootgen` do devroot (patch pequeno e local).

Tambem vale remover os prints de debug de `dis.c`, `readmod.c` e
`devroot.c` quando o problema for resolvido.

## 16. Round 8: root FS OK; o parser de modulo para no import

Descoberta importante: o "length invalido" do round 7 era **artefato de
impressao** — `print("%lud", vlong)` le so 32 bits e embaralha o valor.
Com `%d` e cast, a tabela esta correta: `len 0=0 1=0 2=127 3=41296`.

O `readmod` entao funciona: `kopen` ok, `mallocz(127)` ok, `kread` devolve
127 bytes. O travamento esta em `parsemod`, e o trace mostra ate onde vai:

```
parsemod: rt=64 ss=480 is=6 ds=16 hs=3 ls=1 ent=0 entt=2
parsemod: instrucoes ok, tipos=3
parsemod: tipo 0 / 1 / 2
parsemod: dados ok
parsemod: nome=Hello links=1
<trava>
```

Ou seja: header, instrucoes, tipos e dados decodificam; o travamento acontece
no laco de imports (`lsize=1`), entre `newlink`/`mlink` e o
`while(*istream++)` que pula o nome.

Suspeitas para o proximo round:

1. `newlink` faz `malloc(strlen(fn)+1)`; se `fn` nao estiver terminado em NUL
   (offset de `istream` errado), `strlen` varre a memoria e o `malloc` pede um
   tamanho absurdo -> o pool entra em laco.
2. O `while(*istream++)` depois de `mlink` pode estar varrendo muito se o
   ponteiro estiver deslocado.
3. Instrumentar `newlink(newlink: fn=%p strnlen=%d)` e o indice do laco antes
   de concluir.

Tambem vale conferir o `operand()` contra o formato gerado pelo nosso
`limbo` (o mesmo compilador, entao em tese casa).

## 17. Round 9: eliminando hipoteses; falta ver a excecao

Correcao do round 8: `readmod` e o root FS estao OK (o "length invalido"
era `%lud` com `vlong`). O parser vai longe:

```
parsemod: rt=64 ss=480 is=6 ds=16 hs=3 ls=1 ent=0 entt=2
parsemod: instrucoes ok, tipos=3
parsemod: tipo 0/1/2
parsemod: dados ok
parsemod: nome=Hello links=1
L0A sp~3fc9b0c8 pc=0 de=2 B<morre>
```

O que foi descartado:

- **nao e' o `disw`**: substituir a chamada por leitura inline (bytes 0,0,0,0)
  nao muda nada;
- **nao e' o `print`**: trocar o print seguinte por `uartputc('C')` tambem
  nao produz o caractere;
- **nao e' stack overflow nesse ponto**: SP = 0x3fc9b0c8 (saudavel). O
  `sp` fora da DRAM (0x3fc7fee8) que o GDB mostra e' estado *depois* do
  fault, nao a causa.

O que o GDB mostra apos o travamento:

```
pc 0x400003c0   (area de ROM, nao do kernel)
a1 0x3fc7fee8   (abaixo de DRAM_BASE)
```

Isso e' consistente com **excecao sem handler**: `trapinit()` e' stub, o
`VECBASE` continua o de reset, e qualquer `LoadStoreError`/`IllegalInstruction`
salta para a ROM e a execucao se perde sem panic.

### Proximo passo (obrigatorio de qualquer forma)

Implementar os vetores de excecao/interrupcao do Xtensa (`trap.c`):

1. Tabela de vetores alinhada a 1 KB, `wsr vecbase`;
2. handler C que leia `EXCCAUSE`, `EPC1`, `EXCVADDR` e `print`e;
3. a partir dai, a causa do fault no parser fica visivel.

Tambem vale medir o consumo de pilha do caminho `parsemod` (o SP usado e'
~230 KB abaixo do topo, o que e' muito para esse codigo — pode haver
recursao em `type()` ou frames grandes de `Fmt`).

O kernel foi recompilado com `-g` para permitir breakpoints por linha.

## 18. Round 10: vetores de excecao instalados; double exception

Implementado `trap.S` + `trap.c`:

- tabela de 16 vetores (0x000..0x3C0), alinhada a 1 KB, cada uma com `j _vec`;
- `trapinit()` faz `wsr vecbase` e confirma a leitura de volta
  (`vecbase=42000400`);
- `_vec` usa uma pilha de emergencia (`_exc_stack`, 4 KB) e chama
  `exchandler(cause, epc, vaddr)`, que imprime e para.

Resultado: o handler e' **reentrado em loop**. Marcadores diretos no UART
mostram o ciclo:

```
X  (entrou no vetor)
A  (l32r da pilha ok)
B  (antes do call0)
?  (EXCCAUSE lido: 63-48 = 15)
```

E o GDB mostrou `pc = 0x420007c0` = `_vecbase+0x3C0`, que e' o vetor de
**DoubleException**. Ou seja: ocorre uma excecao, e o tratamento dela falha,
gerando uma segunda excecao durante o handler.

Pistas para o proximo round:

1. O handler precisa ser a prova de falhas: nao usar `call0` para C antes de
   garantir pilha valida, e talvez escrever a causa direto no UART (sem
   `print`, sem formatador) — ja' fizemos isso e a causa lida foi 15.
2. Causa 15 no LX7 pode ser `DoubleException`/`UnhandledInterrupt`; conferir
   a tabela de EXCCAUSE do ISA.
3. Vale testar se `l32r` a partir do IROM no *contexto de excecao* e' valido
   (o literal da pilha ficou em 0x420007d0, dentro da area da tabela de
   vetores) — mover literais do handler para um local garantido.
4. Alternativa: em vez de vetores, investigar o fault original com GDB
   (`stepi` a partir do ponto conhecido) sem depender do handler.

O kernel tambem passou a desarmar RTC WDT e TIMG0 WDT no inicio (nao resolveu
o loop, mas e' necessario de qualquer forma).

## 19. Round 11: O DIS EXECUTA! (e o sh pede mais memoria)

Bug raiz do travamento: **`__bswapsi2` recursivo**. O stub chamava
`__builtin_bswap32`, e o GCC reconhecia ate' a versao manual
(`(a<<24)|...`) como um byte-swap e reemitia a chamada para
`__bswapsi2` — recursao infinita, stack ate' abaixo da DRAM
(`vaddr=0x3fc7fff4`). Correcao: implementar com union + ponteiros
`volatile`, que o GCC nao reconhece.

Resultado, com `/dis/hello.dis`:

```
Initial Dis: "/dis/hello.dis"
schedmod: Hello entry=... prog=...
ola do Dis no ESP32
```

O interpretador Dis, o linker de modulos e o modulo nativo `Sys` funcionam
no ESP32-S3 emulado.

### `sh.dis`: carrega, mas falta RAM

Trocando para `/dis/sh.dis`:

```
readmod: n=41296
parsemod: rt=96 ss=2240 is=5871 ds=2340 hs=112 ls=31 ent=52 entt=101
disinit: carregou 0
panic: loading "/dis/sh.dis": out of memory: main
```

O modulo do shell tem 5871 instrucoes e 112 tipos; o parse precisa de mais
memoria do que as ~348 KB do pool atual (DRAM livre). Caminhos:

1. **PSRAM** (8 MB) como pool principal — resolve de vez e era o objetivo
   original (`conf.base1`), mas exige inicializar o controlador (ver §11).
2. Reduzir a reserva de pilha (64 KB -> 16 KB) e o `conf.nproc`, ganhando
   ~50 KB — provavelmente insuficiente.
3. Investigar por que o pool esgota: `poolalloc` cresce em chunks pequenos
   para `mainmem` (`ns > 512`); medir `maxsize/ressize/cursize`.

### Debug a limpar depois

`dis.c`, `readmod.c`, `load.c`, `devroot.c` e `main.c` estao cheios de
`print`s de trace (marcadores `L0A`, `XAB`, etc.). Remover quando o shell
subir.

## 20. Depois do round 12: sh compilado por nos, namespace, e a PSRAM

### PSRAM: o bootloader nao e' o lugar

Na IDF 5.5 a PSRAM e' inicializada pelo **app** (`esp_system/port/cpu_start.c`
chama `esp_psram_init()`), nao pelo bootloader. Nao existe opcao de Kconfig
para o bootloader faze-lo. Ou seja: o kernel bare-metal precisa chamar
`esp_psram_init()` (linkando `esp_psram` + `hal`/`mmu`) ou reimplementar a
sequencia octal. O vaddr e' escolhido dinamicamente pelo MMU manager
(`esp_mmu_map_reserve_block_with_caps`), comecando depois do DROM mapeado.

### O "module not loaded" era defasagem dos .dis

Recompilando `sh`, `env`, `filepat`, `string`, `bufio` e `readdir` com o nosso
`limbo` (mesmos fontes do tree), o shell passou a carregar todas as libs.
Antes, os `.dis` pre-compilados do repo nao casavam com os headers gerados.

### Namespace

Adicionados ao kernel: `devprog` (`#p`), `devsrv` (`#s`), `devenv` (`#e`), e
os binds no `kdemoproc`, **depois** de montar a raiz:

```c
o->pgrp->slash = namec("#/", Atodir, 0, 0);
...
kbind("#c", "/dev", MREPL);
kbind("#p", "/prog", MREPL);
kbind("#s", "/chan", MREPL);
kbind("#e", "/env", MREPL);
```

Ordem importa: bind antes da raiz derruba o kernel (`namec` com `dot` nulo).

### Estado atual

O `sh` carrega, monta o namespace e morre num `qlock(nil)` logo apos
`disinit: carregou` (store prohibited em `_tas`, vaddr `0x40` = `q->use` de
um `QLock` nulo). O `ra` impresso pelo handler ainda nao e' confiavel
(parece ter sido sobrescrito pelo proprio codigo de debug do vetor).

Proximo passo: obter o chamador de `qlock` — ou com um backtrace decente no
handler (salvar a0 **antes** de qualquer uso e nao mascara-lo), ou com
watchpoint no GDB; e seguir destravando o shell.

## 21. Round 13: O SHELL FUNCIONA

```
Initial Dis: "/dis/sh.dis"
parsemod: nome=Echo links=1
parsemod: devolvendo 3fca3f18 nome=Echo
vmachine: startup runhd=3fcaf3b8 vmq=0
oi
vmachine: idle
```

E com dois comandos (`echo um` / `echo dois`), ambas as saidas aparecem.
Ou seja: `sh` do Inferno carrega, le do console, faz parse, carrega o modulo
do comando (`/dis/echo.dis`) e executa.

### O que destravou

1. **`kbdq` nulo**: o `devcons` faz `qread(kbdq,...)`; a fila tinha ficado
   nula desde a remocao do `qopen` no `uartinstall` (round 6). Restaurada.
2. **Sem drenagem do RX**: como ainda nao ha interrupcao de UART, o kernel
   drena o FIFO para `kbdq` antes do `disinit` (loop de ~0,5 s). E' um
   paliativo; o certo e' IRQ ou polling no tick do timer.
3. **`/dis/echo.dis` ausente**: o `sh` nao tem `echo` builtin nesse tree.

### Estado

- Shell: **funcionando** (nao-interativo; o prompt `;` depende de stdin ser
  console).
- Falta para o objetivo: `wm/wm` com toque — exige o device `draw`, o modulo
  `Draw`, um driver de video (e-ink) e mais RAM (PSRAM).
- Divida tecnica: prints de trace em `dis.c`/`load.c`/`readmod.c`/`devroot.c`
  e o `qlock`/`qunlock` com checagem de nulo (remover depois).

### Proximos passos

1. UART RX por interrupcao (ou polling no tick) para o shell ser interativo.
2. PSRAM: `esp_psram_init` (a IDF inicializa no app) + `conf.base1`.
3. Device `draw` + driver do painel e-ink do Sticky + touch.
4. `wm/wm` adaptado a toque.

## 22. Round 14: console interativo

Foi criado um processo de kernel `uart` (como nos ports do Inferno) que faz
poll do FIFO do UART0, joga os bytes em `kbdq` e chama `sched()` para ceder
a CPU:

```c
void uartkproc(void *arg) {
	for(;;){ uartpoll(); delay(2); sched(); }
}
...
kproc("uart", uartkproc, nil, 0);
```

Com isso o shell deixa de depender do "drenar antes do disinit". Teste real:
o comando foi enviado **8 segundos depois do boot** e executou:

```
$ (sleep 8; echo 'echo depois do boot') | qemu ...
parsemod: devolvendo 3fcb0f18 nome=Echo
depois do boot
```

O prompt `;` nao aparece porque o `sh` nao esta em modo interativo (stdin
nao e' um console declarado como tal); a execucao de comandos funciona.

### Ainda falta para o wm/wm

1. **Device `draw`** (`memdraw`/`libdraw` no kernel) + um driver de video.
   No QEMU existe o framebuffer RGB virtual do fork da Espressif
   (`esp_lcd_qemu_rgb`); no hardware e' o painel e-ink do Sticky.
2. **PSRAM** para heap do Draw e imagens (8 MB).
3. **Touch**: device de ponteiro (I2C) e adaptacao do `wm/wm` (mouse -> toque).
4. Limpeza dos prints de trace e das checagens `qlock(nil)`.

## 23. Round 15: pilha grafica dentro do kernel

Integrado ao kernel:

- `libdraw` (43 arquivos), `libmemdraw` (30) e `libmemlayer` (13) compilam
  para Xtensa sem alteracoes (so' excluindo `test.c`, `drawtest.c`,
  `iprint.c` e `lalloc-x11.c`);
- `os/port/devdraw.c` + `os/port/discall.c`;
- driver de tela proprio (`os/esp32s3/screen.c`): framebuffer em RAM,
  GREY8, `attachscreen`/`flushmemscreen`/`getcolor`/`setcolor`/`blankscreen`;
- `drawdevtab` (`#i`) no devtab e `drawmodinit()` registrando `$Draw`;
- conflitos resolvidos: `SET` precisa ser macro global (libdraw/window.c usa
  sem incluir `dat.h`), `access()` stub, e `freesubfont`/`subfontcache`/
  `subfontname` do libdraw sao duplicados pelo `libinterp/draw.c`.

### Limite de RAM apareceu na hora

Com framebuffer de 480x800 (o painel do Sticky em 8bpp) o link estoura a
DRAM em **36 KB**: o framebuffer sozinho tem 384 KB. Para caber, a tela de
teste ficou 320x240 (77 KB). Isso confirma que **PSRAM nao e' opcional** para
o display em tamanho real.

### Teste do Draw bloqueado pela API

No Inferno nao existe `Draw->init`: o `Display`/`Context` e' criado pelo
`wm` e passado aos programas. Um programa solto nao consegue abrir a tela
sozinho. Para validar o device sem o wm, os caminhos sao:

1. rodar o `wm` (ele cria o contexto) e ver se ele inicializa;
2. ou abrir `#i/draw` direto do kernel com um teste em C.

### Proximos passos

1. PSRAM (para framebuffer grande e heap do Draw).
2. Subir o `wm` com um contexto de tela e um device de ponteiro (touch).
3. Driver e-ink real no lugar do framebuffer RAM.

## 24. Round 16: 2 bpp muda a conta, mas nao o suficiente

O painel do Sticky e' **2 bpp** (4 tons). Isso reduz o framebuffer de
800x480 de 384 KB (8bpp) para **96 KB** — cabe na SRAM. O driver passou a
usar `GREY2`, que `libmemdraw` suporta.

Porem, medindo o consumo real:

| configuracao | livre no boot | shell |
|---|---|---|
| sem pilha grafica | 364 KB | **funciona** |
| com draw, fb 160x120 | 304 KB | OOM ao carregar o sh |
| com draw, fb 400x240 | 288 KB | OOM |
| com draw, fb 800x480 | ~216 KB | OOM |

O `sh` precisa de ~380 KB para o parse (41 KB de modulo, mas o Dis aloca
heaps grandes). A pilha grafica (libdraw+libmemdraw+libmemlayer+devdraw)
custa ~80-100 KB de BSS, independente do tamanho do framebuffer.

Conclusao: **shell + draw nao convivem na SRAM**. Ou PSRAM, ou reduzir o
consumo do Dis (heaps menores) — a PSRAM e' o caminho.

Estado deixado: `draw` fora do link (codigo e driver preservados em
`Makefile`/`screen.c`/`conf.c`), shell funcionando em 364 KB.

### PSRAM: viabilidade medida

`esp_psram_impl_octal.c` (471 linhas) compila ate' esbarrar em:
- headers de `esp_log` que nao compilam fora do build da IDF;
- includes privados (`esp_private/esp_psram_impl.h`) e `sdkconfig.h`.

Usando `build/config/sdkconfig.h` do exemplo da IDF como config, restam
poucos erros de log. O caminho e' compilar `esp_psram_impl_octal.c` +
`mmu_hal` + shims de log/erro, chamar a init no `main` e mapear o resultado
em `conf.base1` (o vaddr vem do MMU manager, nao e' fixo).

## 25. Round 17: PSRAM nao e' um port pequeno

Investigando a fundo o `esp_psram_impl_enable()` (S3):

```
s_init_psram_pins / s_set_psram_cs_timing / s_configure_psram_ecc
mspi_timing_enter_low_speed_early()
s_init_psram_mode_reg(1, &mode_reg)      -> usa ROM (esp_rom_spi_*)
s_check_psram_connected(1)
mspi_timing_psram_tuning()               -> tuning de timing (complexo)
mspi_timing_enter_high_speed_early()
spi_flash_set_rom_required_regs()
s_config_psram_spi_phases()
```

Duas complicacoes reais:

1. **Depende de funcoes da ROM** (`esp_rom_spi_set_dtr_swap_mode`,
   `spi_flash_set_rom_required_regs`, ...). A ROM e' compilada na ABI
   *windowed*; o nosso kernel inteiro e' `call0`. Chamar ROM direto
   corrompe registradores.
2. **Depende do `mspi_timing_tuning`**, que mexe em delays/clock e e'
   especifico de silicio — portar sem hardware para iterar e' arriscado.

Tambem confirmei que **nenhuma versao da IDF inicializa PSRAM no
bootloader** (4.4, 5.1 e 5.5 chamam `esp_psram_init()` no app). O atalho de
"usar um bootloader antigo" nao existe.

### Opcoes

| caminho | custo | risco |
|---|---|---|
| A. Portar o init em `call0`, reescrevendo as chamadas de ROM e o tuning | alto (dias) | medio-alto sem hardware |
| B. Migrar o kernel para a ABI **windowed**, permitindo linkar ROM/IDF | alto (refactor do `l.s`, `kprocchild`, `setlabel`) | medio, mas destrava todo o ecossistema IDF |
| C. Reduzir o consumo do Dis para caber na SRAM | medio | baixo, mas limita o `wm` |

Enquanto isso, o kernel segue com shell funcional (draw fora do link).

## 26. Round 18: wm carregando (esbarra na RAM)

Descobertas:

1. **Shell minimo** (`appl/tiny/sh.b`, 6 KB) roda com a pilha grafica ligada e
   imprime prompt (`$`) — e' o shell usavel para o `wm`.
2. **Os `.dis` pre-compilados do repo tem assinatura incompativel** com os
   modulos que compilamos (`wm/wm: link typecheck Wm->init()
   4244b354/0`). Recompilando `wm`, `wmsrv` e `wmclient` dos fontes, o link
   passa.
3. O `wm` chega a pedir `/dis/lib/wmsrv.dis` e `/dis/lib/wmclient.dis` —
   ou seja, o caminho de inicializacao do window manager esta funcionando.
4. **Memoria**: com draw + framebuffer 400x240 sobram 320 KB; o `sh` + `wm` +
   libs estouram o pool (`out of memory: heap`). Com 800x480 (96 KB) sobram
   ~252 KB e nem o `sh` carrega.

O limite e' estrutural: SRAM (~480 KB) nao comporta kernel + draw + sh + wm.
**PSRAM deixa de ser "nice to have" e vira o bloqueio do objetivo.**

### Estado do link

`draw` esta ligado (devdraw, `$Draw`, screen GREY2), o root tem os modulos
compilados por nos (sh tiny, echo, wm, wmsrv, wmclient, libs). Basta RAM.

## 27. Round 19: root no flash (+32 KB) e o wm chegando no Display

### Ganho de memoria: root FS no IROM

As leituras do IROM (`0x4200_0000`, flash) funcionam — so' o DROM estava
quebrado. Movendo os arquivos do root para uma secao `.iromdata` no IROM:

```ld
.iromdata : ALIGN(4) { *(.iromdata) } > irom
```

o `rootdata[]` aponta direto para o flash e o `devroot` le de la. Ganho:
**352 KB livres** (antes 320 KB).

### wm

Com isso o `wm` carrega `wmsrv`, `wmclient`, `wmlib`, `titlebar`,
`winplace` (todos recompilados por nos) e chega em:

```
wmlib: can't allocate Display: initdisplay: /dev/draw/new:
```

Ou seja: falta o device `#i` estar em `/dev`.

### Problema aberto: kbind falha

Todos os binds retornam -1 com `errstr = "%q% /dev"`:

```c
kbind("#c","/dev",MREPL) -> -1
kbind("#i","/dev",MAFTER) -> -1
```

`kbind` esta' em `os/port/sysfile.c` e usa `namec(new, Abind)` +
`bindmount`. O `namec("#c/cons")` do `disinit` funciona, entao o device
attach funciona; a falha esta' no `bindmount`/abertura do destino `/dev`.
Investigar `bindmount` (talvez exija o destino com QTDIR "aberto" de forma
especial, ou `up->env->pgrp` sem algo).

Enquanto isso, o shell e o `echo` funcionam porque o `disinit` abre
`#c/cons` direto, sem namespace.

## 28. Round 20: binds funcionando; wm chega na alocacao do Display

Causa dos `kbind` retornando -1: **os diretorios `/dev`, `/prog`, `/env`,
`/chan` nao existiam no root** (foram criados no lugar errado numa rodada
anterior). Com eles no `rootfs.c`:

```
bind c=1 p=2 s=3 e=-1 i=4
```

Quase todos OK; `#e` -> `/env` ainda falha (investigar depois; pode ser
MREPL sobre dir existente).

O `wm` agora passa do bind e chega em:

```
wmlib: can't allocate Display: initdisplay: allocation failed:
```

Ou seja: `#i` esta' em `/dev`, o `devdraw` responde, e a falha agora e' na
alocacao da imagem de tela (ou do heap do Display).

Suspeitas:

1. `memimagemake` com canal **GREY2** (depth 2) nao suportado pelo caminho
   de `newimage` do devdraw (que costuma esperar 8/16/24 bits).
2. Memoria: 352 KB livres, mas o heap do Dis pode nao ter bloco contiguo
   suficiente.
3. Falta de fonte default (`defont`) para o Display.

Proximo: testar a tela em GREY8 400x240 (38 KB) para separar (1) de (2).

## 29. Round 21: pool na IRAM (+92 KB)

Descoberta importante: **a IRAM do S3 e' acessivel por load/store**. Como o
kernel roda direto do flash (XIP), os 448 KB de IRAM estavam parados.

Movendo o pool para la' (base0=0x40371000, topofmem=IRAM_TOP), a RAM livre
subiu de 352 KB para **444 KB**:

```
esp32s3: 444 KB livres, 111 paginas
bind c=1 p=2 s=3 e=-1 i=4
ok          <- echo do shell
```

Detalhe que custou tempo: `xinit()` usa `conf.base0..conf.topofmem` como
arena do `xalloc`; sem atualizar `conf.topofmem` para a IRAM, o `xalloc`
falhava silenciosamente.

### wm: ainda falta memoria

Mesmo com 444 KB, o `wm` para em:

```
wmlib: can't allocate Display: initdisplay: allocation failed:
```

que e' `malloc(sizeof(Display))` em `libdraw/init.c` — ou seja, o pool
acabou depois de carregar wm + libs. O `malloc` do kernel (alloc.c) foi
testado e funciona (aloca 4 KB da IRAM numa boa), entao e' esgotamento real.

Estimativa: o `wm` + libs + Display consome ~450-500 KB. Faltam ~50-100 KB —
PSRAM (8 MB) resolveria com folga.

### Estado

Shell interativo, echo, binds, draw ligado, tela GREY2 400x240, root no
flash, pool na IRAM (444 KB). `#e` -> `/env` ainda falha.

## 30. Round 22: dois bancos (724 KB) e a causa do "allocation failed"

### Pool com dois bancos

`xinit()` aceita varias regioes: chama `xhole(conf.base1,...)` e
`xhole(conf.base0,...)`, e `xhole` insere na lista de buracos livres. Entao
demos os dois bancos ao pool:

```c
conf.base0 = 0x40371000;                    /* IRAM  */
conf.npage0 = (IRAM_TOP - conf.base0)/BY2PG;
base = PGROUND((ulong)end);
conf.base1 = base;                          /* DRAM livre */
conf.npage1 = (DRAM_TOP - KSTACK_RESERVE - base)/BY2PG;
conf.npage = conf.npage0 + conf.npage1;
```

Resultado: **724 KB livres** (antes 444 KB), shell funcionando.

### A causa real do erro do wm

```
arena too large: image size 12 cursize 0 arenasize 0 maxsize 0, alloc = 307264
```

O pool **`imagmem`** (`table.pool[2]`, nome "image") esta' com
`maxsize = 0` — ele nunca era dimensionado. O `Display`/`allocimage` aloca
dele, e por isso falha mesmo com centenas de KB livres.

### Porem: dimensionar o imagmem quebra o boot

- `poolsize(imagmem, 128*1024, 1)` (contiguo) → `panic("poolsize: don't
  have N bytes")`... na pratica: excecao `cause=20` (breakpoint), `epc=0xff`;
- `poolsize(imagmem, 64*1024, 0)` (nao contiguo) → mesma excecao, logo apos
  a linha "KB livres" (antes do segundo print).

Ou seja, o problema nao e' o tamanho: **mexer no `imagmem` derruba o
sistema**. Suspeitas: `Pool.l`/`quanta`/`chunk` de `table.pool[2]` nao
inicializados pelo nosso `poolinit` (que e' so' debugkey), ou
interacao com `RESERVED`/`poolcompact`.

Estado deixado: configuracao que funciona (imagmem 0), shell ok, 724 KB.

### Proximo (ultimos rounds)

1. Descobrir por que o `imagmem` derruba o boot (inicializar `table.pool[2]`
   como o `mainmem`: `l`, `quanta`, `chunk`, `name`).
2. Com o imagmem funcionando, o `wm` deve alocar o `Display`.

## 31. Round 23: isolando o crash dos pools

Teste controlado:

| configuracao | boot | wm |
|---|---|---|
| mainmem = nb, imagmem = 0 | ok | "arena too large: image" |
| mainmem = nb - 64KB, imagmem = 64KB | **crash no boot** | - |
| mainmem = nb, imagmem = 64KB | ok | crash `cause=20`, `pc=0xff` |

Descobertas:

1. **Reduzir o `mainmem` derruba o boot** (nao o `imagmem`). Reduzir
   `maxsize` do pool principal faz o `poolalloc` cair num caminho que
   quebra (provavelmente `poolcompact` ou `xalloc` com `maxsize` menor que
   o `arenasize` ja' comprometido).
2. Com `imagmem = 64KB` e `mainmem` inteiro o boot passa, mas o `wm`
   executa e morre em `cause=20` (breakpoint), `epc=0xff`, `ra=2` — um
   salto para ponteiro invalido dentro do caminho do `draw`, nao mais falta
   de memoria.

Estado final deixado: configuracao estavel (imagmem 0), shell ok, 724 KB,
draw ligado, binds ok, `wm` carregando todas as libs.

### Para continuar (proximo round e/ou hardware)

1. Instrumentar o handler para dump de `a0`/pilha no `cause=20` e achar a
   chamada a `0xff` (provavel funcao nao implementada do `draw`).
2. Depois: touch (I2C) + driver e-ink.
3. PSRAM continua sendo o caminho para o framebuffer de 800x480 real.

## 32. Round 24: instrumentando o crash do draw

O fault (`cause=15`, `epc` em `drawmesg`) acontece na linha da chamada
`memload(dst, r, a+m, n-m, ...)` (devdraw.c:1948). Instrumentando:

```
drawmesg y: n=4341 dst=40381578 data=40381538 chan=31 depth=1
            r=[0 0][2304 15] dst->r=[0 0][2304 15]
```

- imagem 2304x15, 1 bpp (provavelmente fonte/texto do wm);
- 4341 = 21 (cabecalho) + 4320 (2304*15/8) — tamanho consistente;
- `dst->data` no pool (IRAM) e' valido;
- o crash NAO chega ao `iprint` dentro de `memload`: morre na chamada.

Desmontando a chamada, o `l32r` aponta para `0x41ff7754`, **abaixo** do
inicio do segmento IROM (`0x42000020`) — fora do mapeado. Isso sugere
problema de **literal pool / relocacao** com o nosso linker script
(`-mtext-section-literals` + `.dramro` na DRAM), e nao corrupcao de heap.

Proximos passos:

1. Checar se ha literais em enderecos fora das secoes (`readelf -x`/`nm -a`)
   e ajustar o linker script (talvez emitir `.literal` so' no IROM e evitar
   `l32r` para simbolos na DRAM).
2. Se confirmado, o mesmo bug pode afetar outras chamadas — vale um script
   que varra o ELF procurando `l32r` fora de `.text`.

### Correcao (mesmo round): a hipotese do literal pool caiu

O scan de `l32r` acusou 142 alvos "fora de secao" em `0x41fc....`. Mas
decodificando a mao um deles:

```
4200154a:  013811  l32r a1, 41fc1a2c   (objdump)
```

o alvo real e' `0x42001a2c` (dentro do `.text`); o objdump erra por
exatamente `0x40000`. Ou seja: **falso positivo**, o `l32r`/literal pool
nao tem problema.

Ainda assim o linker script foi ajustado (melhoria real):
`*(.literal .literal.*)` e `*(.text .text.*)` eram wildcards separados,
o que empurrava todos os literais para o inicio da secao. Agora e'
`*(.literal .literal.* .text .text.*)` (mais `.literal.start .text.start`),
preservando a ordem por objeto. Build e shell verificados (`ok`).

O crash do `memload` (imagem 2304x15 1bpp, `cause=15`, `vaddr=0x77777ae3`)
continua sem explicacao. Proximo passo real: GDB com breakpoint em
`memload` para inspecionar `dst`, `dst->layer` e os campos do `Memlayer`
no momento do fault.

### GDB em memload (resultado)

```
Breakpoint memload: dst=0x40381578  layer=0x0  data=0x40381538  chan=49  depth=1
                    r=[0 0][2304 15]  width=72 (palavras)  ndata=0
```

- `dst->layer == nil` -> **nao** e' o caminho de layer (memlayer);
- `width=72` esta' correto (2304/8/4 palavras);
- `dst->data` valido, no pool IRAM;
- porem `loadmemimage` foi chamado com **ndata = 0**, o que deveria retornar
  -1 em `if(ndata < l*Dy(r))` (l=288, Dy=15 => 4320).

Ou seja, o breakpoint pegou uma chamada que *nao* e' a que crasha (ou o
`ndata` chega zerado por outro motivo). Proximo experimento: continuar o
GDB a partir dessa chamada e quebrar em `exchandler` para pegar o frame
real do fault, e/ou instrumentar `loadmemimage` com o `ndata` recebido.

### Causa do crash: ponteiro feito de 'w' (0x77777777)

Instrumentando `drawmesg` e `loadmemimage`:

```
drawmesg: n=4341 m=21 n-m=4320
loadmemimage: ndata=4320 width=72 r=[0 0][2304 15] i->r=[0 0][2304 15]
```

Tudo coerente. A instrucao que falha e':

```
l32i a9, a10, 0x36c        ; vaddr = 0x77777ae3  =>  a10 = 0x77777777
```

`a10 = 0x77777777` e' um ponteiro preenchido com bytes `0x77` ('w') — o
mesmo byte dos dados da imagem. Ou seja, **a escrita de 4320 bytes da
imagem sobrepoe uma estrutura adjacente** (cliente do draw), que depois e'
usada com o ponteiro corrompido.

Conclusao: o bug nao esta' no `memload` — esta' no tamanho/alocacao do
buffer de destino (ou em `allocmemimage`/`Memdata` de imagem 1 bpp), que e'
menor que `width*Dy` palavras. Proximo passo: revisar `allocmemimage` para
GREY1 (padding de linha em palavras) e comparar com o que a imagem do wm
espera; testar com `imagmem` maior ajuda a confirmar se e' overflow.

## 33. Roadmap e o bug do spawn

Plano completo em `docs/roadmap.md`. Fase 0 = fechar o wm.

Estado do `spawn`:

- `OP(spawn)` faz `newprog(currun(), R.M)`, `p->R.PC = *(Inst**)R.d`,
  `newstack(p)`.
- `newprog` nao inicializa `R.s`; `newstack` inicializa FP/EX/SP/TS mas nao
  `R.s`; o `Prog` vem de `malloc` (sem zero).
- Adicionado `p->R.s = p->R.FP;` no fim de `newstack` — o crash
  (`movp`, `P(s)`, `s=0xffffffff`) permaneceu identico.
- Suspeita seguinte: `p->R.PC = *(Inst**)R.d` — se o ponteiro `R.d` nao
  aponta para o descritor da funcao como esperado, o filho executa dados
  como codigo (o que explicaria enderecos absurdos dentro do `movp`).
  Comparar com o compilador (`limbo`) e com o `emu` como o `spawn` e'
  emitido/interpretado.

## 34. About Inferno na tela (round 26)

Dois bugs resolvidos:

1. **`memimageinit()` nunca era chamado** no nosso port. Sem ele, `memopaque`,
   `memwhite`, `memblack` etc. ficam nil, e qualquer desenho com mascara
   (texto!) morria em `mask->layer`. Agora e' chamado no `attachscreen`.
2. O `wm` desenha a janela "About Inferno" com fonte real
   (`/fonts/lucidasans/euro.8.font`) e texto via `Image.text`.

Imagem gerada: `wm-about.png` (despejo do framebuffer -> PNG).

O `spawn` do prog filho (para o `about.dis` real) segue pendente
(`movp`, frame do filho). Mas o caminho grafico esta completo e provado.

## 35. Round 27: spawn OK; o bug e' do about

Testes isolados:

1. **`spawn` de thread funciona**: programa minimo imprimiu
   `antes do spawn` / `depois do spawn` / `na thread`.
   A correcao `p->R.s = p->R.FP` no `newstack` foi o suficiente.
2. **Carregar e rodar outro modulo funciona**: `load Command
   "/dis/echo.dis"` + `m->init(nil, "teste"::nil)` imprimiu
   `rodando echo` e `fim`, sem crash.

Logo, o crash do `wm` (`movp`, `s=0xffffffff`) nao esta' no `spawn` nem no
carregamento de modulo: esta' dentro do programa `about` (a janela
propriamente dita). Proximo passo: compilar o `about` com prints e/ou
isolar o trecho que usa `wmclient`.

O "About Inferno" ja' foi entregue visualmente (desenhado pelo `wm`),
imagem `wm-about.png`.

## 36. Round 28: Tk no kernel

O `about` usa `Tk->PATH = "$Tk"` — builtin do kernel. Adicionado:

- `libinterp/tk.c` em `LI` e `tkmodinit()` no `modtab`;
- `libtk/*.c` (implementacao do toolkit) no link (nova regra `libtk/%.o`);
- `dis/lib/tkclient.dis` compilado por nos;
- `/icons/inferno.bit` no root.

O kernel linkou (imagem 599 KB) e o `wm` carrega o `about`, mas o crash
`movp`/`s=0xffffffff` persiste. Falta isolar dentro do `about`/Tk
(provavelmente `tkclient->toplevel` ou o `rf("/dev/sysctl")`, que tambem
nao existe no nosso root).

Prioridade para o proximo round: compilar `about.b` com prints e/ou
adicionar um `/dev/sysctl` minimo.

## 37. Round 29: o about morre antes de rodar

Instrumentei o `about.b` com prints em cada estagio (modulos, tkclient init,
toplevel, sysctl, tkcmds). Resultado: **nenhum print aparece** — o crash
(`movp`, `s=0xffffffff`) acontece na *instanciacao do modulo*, antes da
primeira instrucao do `init`.

Comparacao: `load Command "/dis/echo.dis"` + `init` funcionou. A diferenca
e' que o `about` importa `Tk`, `Tkclient` e `Draw`, e tem dados de modulo
maiores — entao o problema esta' no `newmp`/`initmem` do modulo carregado
(ponteiros de dados do MP), nao no Tk em si.

Proximo passo (ultimo round): instrumentar `newmp`/`load` para o caso do
`about` (tamanho/tipo dos dados, `t->np`, ponteiros) e comparar com o
`echo` que funciona.

## 38. Round 30: onde o about morre (ultimo round do ciclo)

`newmp` (libinterp/heap.c:504) faz `memmove(dst, src, t->size)` e depois,
para cada entrada de `t->map`, dereferencia `wp = *q` se `wp != H`:
`h = D2H(wp); h->t ...`.

Se o dado inicial do modulo contiver um ponteiro nao-nulo invalido (ex.:
0xFFFFFFFF, sentinela de referencia nao remendada), `D2H` cai no
`vaddr=0xffffffff` observado. O modulo `echo` (poucos ponteiros) passa; o
`about` (imports Draw/Tk/Tkclient, mais ponteiros) nao.

Conclusao: o loader nao esta' remendando algum tipo de referencia nos dados
do modulo (provavelmente imports de modulo/adt). Proximo passo: comparar o
`src` (dados do about) apos o `load` com o `echo`, e ver qual entrada de
`t->map` tem 0xFFFFFFFF.

## Estado do projeto ao fim deste ciclo

Funciona:
- kernel Inferno no ESP32-S3 (QEMU), shell interativo no UART;
- Dis VM, Limbo, `$Sys`, `$Draw`, `$Tk`;
- root FS no flash (IROM), pool de 716 KB (IRAM+DRAM);
- devdraw + tela GREY8 + fontes + texto + `memimageinit`;
- `wm` desenhando o "About Inferno" (wm-about.png);
- spawn de threads e load+run de modulos simples.

Pendente:
- `about` real (relocacao de dados do modulo no loader);
- toolbar, shell window, eventos de ponteiro;
- PSRAM, e-ink 800x480, rede (9P/WiFi/BT);
- importacoes do InferNode/awesome-inferno/FreeBSD.

## 39. Round 34: o about entra por mspawn

Cadeia confirmada:

```
about->init(...)  ->  OP(mspawn)  ->  newprog(currun(), ml)  ->  newstack(p)
```

O `schedmod` (que funciona para o modulo raiz) faz, antes do `newstack`:

```c
R.s = &fp;  f.t = m->entryt;  newstack(p);  initmem(m->entryt, p->R.FP);
```

O `OP(mspawn)` **nao faz nada disso**: cria o prog com `ml->MP` e chama
`newstack(p)`, que usa `T(s)` = frame *do chamador*. Para modulos com dados
(`entryt` com `np > 0`), o frame copiado nao e' inicializado pelo
`initmem`, e o primeiro acesso a global (movp) le lixo -> `0xffffffff`.

Proxima tentativa: no `OP(mspawn)`, salvar o `R.s` do chamador, montar o
frame do modulo como o `schedmod` (entryt + initmem), e restaurar o `R.s`.

## 40. Round 36: load do about OK; a chamada e' que quebra

Teste isolado: `load Command "/dis/echo.dis"` e
`load Command "/dis/wm/about.dis"` ambos retornam modulo valido
(`echo ok`, `about ok`, `fim`). Ou seja, o **carregamento esta' correto**.

Logo o crash (`movp`, `s=0xffffffff`) acontece ao **chamar**
`about->init(ctxt, argv)` — uma chamada externa (`call` para
`ml->links[o]`), nao `mspawn` (o print do mspawn nunca aparece).

Hipoteses para o proximo round:

1. `OP(call)` para destino externo usa `T(s)` (frame do chamador) como base;
   o callee espera o frame do **entryt do modulo** — mesma familia do bug
   que corrigimos no `newstack` para `spawn`.
2. O `ml->MP` do about pode estar correto, mas o frame inicial com os
   argumentos (`ctxt`, `argv`) nao foi inicializado com `initmem`.

Proximo experimento: imprimir em `OP(call)` quando `d.imm` aponta para
link externo, mostrando `s`, `d`, `R.MP`, e o frame.

## 41. Handoff (rounds 37-43)

Provado funcionando:
- `load` de modulo (isolado: `about ok`), `spawn` de thread,
  chamada cross-module do modulo raiz E dentro de thread
  (com `ctxt = nil`: "about: no window context").
- wm desenha a janela About (wm-about.png) e a tela via devdraw.

Unico ponto aberto: o `about` real quando o `wm` chama com o `ctxt` real.
Nesse caso o `about` morre ANTES do primeiro print (que fica depois do
`load Draw`), enquanto com `ctxt = nil` ele sai limpo.

Proximos experimentos, em ordem:
1. No `wm.b` / `command()`: imprimir `ctxt`, `ctxt.display`, `ctxt.wm` e o
   resultado de `load Wm file` antes de `c->init(ctxt, args)`.
2. No `about.b`: mover os prints para ANTES de `load Sys` e imprimir o
   `ctxt` recebido.
3. Se o `ctxt` estiver malformado, revisar como o `wm` constroi o
   `Context` (`wmclient->makedrawcontext` + `win.ctxt`).

## 42. Round 45: estado bom restaurado

O "sumico" do render era o modulo inicial ainda apontando para
`/dis/loadtest.dis` (usado nos testes de chamada). Voltando para
`/dis/wm/wm.dis`:

```
wm: draw ok
FBSTART capturado
excecao cause=28 ... (a chamada do about real, problema conhecido)
```

Ou seja: o build volta a desenhar a janela "About Inferno" e o unico crash
restante e' o conhecido (about com Context real do wm).

## 43. Round 47: o crash e' no spawn do command

O wm chega a `wm: file2chan ok` e morre ANTES de `command: chamando`,
ou seja, na linha:

```limbo
spawn command(clientctxt, argv, sync);
```

Testes isolados ja' feitos:
- spawn com 1 arg (modulo) ✅
- spawn com `chan of string` ✅
- call cross-module dentro de thread ✅

Falta testar: spawn com argumento `ref Draw->Context` (o `clientctxt`),
que e' o unico tipo ainda nao exercitado nessa posicao.

## 44. Round 48: spawn com Context + 3 args tambem funciona

Teste isolado com a assinatura do `command` do wm:

```
spawn worker(ctxt, "a"::nil, c)   ->  "worker3 ok nl=1"
```

Logo o crash do wm em `spawn command(clientctxt, argv, sync)` NAO e' do
spawn nem dos tipos dos argumentos. Diferencas restantes:

1. o frame de `command` e' grande (muitos locais) -> possivel estouro de
   `ss`/pilhа na criacao da thread;
2. o estado do wm (memoria/MP) no momento do spawn;
3. o `argv` quando `disinit` chama sem argumentos.

Proximo: imprimir `sizeof`/`t->size` do frame de `command` e o `ss` do
modulo no `newstack`, e comparar com o teste isolado.

## 45. Round 49: layout da imagem e o mapa de memoria real (bring-up no Sticky)

Este round ataca o hardware (Seeed reTerminal Sticky, ESP32-S3 QFN56 v0.2,
8 MB PSRAM, MAC c4:9e:7e:18:f4:dc).  Duas descobertas grandes: a imagem de
app estava inconsistente com o ELF, e o "pool de 688 KB" nao existe no
silicio (contava memoria aliasada e os caches).  Tudo validado no QEMU; a
gravacao no /dev ficou bloqueada pelo sandbox desta sessao (ver 45.6).

### 45.1 Por que o segmento IROM comecava em 0x400

Fatos medidos com `readelf -SW`/`-lW` e o parser da imagem:

- O ELF tinha `.entry` em 0x42000020 (0xa3), `.vecbase` em 0x42000400
  (0x3c3) e `.text` em 0x420007c4 -- **quatro secoes de saida** na mesma
  pagina de 64 KB.  O `elf2image` recusa isso:
  `Segment loaded at 0x42000400 lands in same 64 KB flash mapping...`
  (a imagem de 21:56 no disco, alias, veio de um ELF anterior e tinha
  `entry=0x4200040c`; o PC=0x420007d4 do panic veio de outro build -- os
  bytes naquele endereco na imagem gravada eram **strings** de
  `dev.c`/`devXXX.c`, ou seja, o ELF e a imagem nao batiam).
- A causa do "0x400": o alinhamento de 1 KB do `.vecbase` (`.balign
  1024`) *propaga* para o alinhamento da secao de saida.  Mesmo com
  `ORIGIN = 0x42000020`, o linker sobe o inicio de `.irom` para
  0x42000400.  A solucao e' `SUBALIGN(4)` na secao de saida (o `. = ALIGN
  (1024)` interno continua colocando a vecbase em 0x400).
- Nao existe exigencia de "load_addr % 64K == 0x20" no hardware; o
  bootloader exige `(offset_no_arquivo + 0x10000) % 64K == load_addr %
  64K` (`verify_segment_header`, esp_image_format.c).  O `0x20` vem de o
  header da imagem (24 B) + o header do segmento (8 B) ocuparem 0x20 antes
  dos dados.  A propria IDF documenta isso em `memory.ld.in`:

  > iram0_2_seg (RX) : org = 0x42000020 ... Setting this offset makes it
  > simple to meet the flash cache MMU's constraint that (paddr % 64KB ==
  > vaddr % 64KB).

O que mudou:

1. `linker.ld`: **uma unica secao de saida `.irom`** (startup + vecbase +
   `.literal/.text` + `.iromdata`), comecando em 0x42000020, `SUBALIGN(4)`.
   DROM volta a ter so' o `.app_desc` (0x100 bytes).  DRAM termina em
   0x3FCF0000 (ver 45.2).
2. `l.s`: `_startup` e' **a primeira palavra do segmento**: comeca com um
   `j` que pula o pool de literais.  O entry do ELF/imagem = 0x42000020 =
   primeiro byte do segmento IROM.
3. `scripts/ckimage.py` (novo, roda no `make image`): confere magic/chip
   id, app_desc no segmento 0, **um** DROM e **um** IROM, a congruencia
   de 64 KB de cada segmento mapeado, o entry dentro do IROM (e igual ao
   load), checksum XOR e SHA-256, e compara o segmento IROM com a secao
   `.irom` do ELF.  Se falhar, apaga o `kernel.bin`.
4. `Makefile`: `-Wl,-Map=kernel.map` para inspecao.

Layout resultante (identico ao de um app IDF):

```
seg0 DROM load=0x3c010020 len=0x100  file=0x20    app_desc 0xabcd5432
seg1 RAM  load=0x3fc88000 ...        (dramro/data, o elf2image usa o
                                      proprio .data como padding)
seg2 IROM load=0x42000020 len=0x80c9f file=0x10020 flash=0x20020
seg3 RAM  ...
entry = 0x42000020 = load do segmento IROM
```

O log do bootloader no QEMU confirma o mapeamento:
`segment 3: paddr=00020020 vaddr=42000020 ... map`.

### 45.2 O pool de 688 KB nao existe: D/IRAM aliasado e caches

Mapa real de SRAM do S3 (`soc.h` + `esp_system/ld/esp32s3/memory.ld.in`):

```
0x40370000-0x40378000  cache de instrucoes (32 KB)   NAO USAR
0x40378000-0x403E0000  D/IRAM visto pelo bus I  |
0x3FC88000-0x3FCF0000  D/IRAM visto pelo bus D  | mesmos 416 KB (offset 0x6F0000)
0x3FCF0000-0x3FD00000  cache de dados (64 KB)        NAO USAR
```

O `confinit` antigo somava `base0 = 0x40371000` (IRAM) com `base1` (DRAM
depois do `end`).  Isso (a) duplicava memoria -- as duas janelas sao o
mesmo silicio -- e (b) fazia o pool da IRAM cair em cima do `.data/.bss`
do kernel (0x40371000 + 0x6F0000 = 0x3FC81000) e do cache de dados.  A
pilha em 0x3FCFFFF0 estava **dentro do cache de dados**.  No QEMU isso
passa porque o modelo nao implementa nem o alias nem os caches: uma sonda
no boot (escreve 0x5a5a1234 em 0x3FCE0000 e le 0x40390000) imprime
`[NIa]` -- 'a' = sem alias.  No silicio tem que imprimir 'A'.

Correcao:

- um unico banco, na janela D: `base1 = PGROUND(end)`, topo
  `DRAM_TOP - KSTACK_RESERVE - framebuffer`, com `DRAM_TOP = 0x3FCF0000`;
- pilha nos 16 KB do topo do D/IRAM (`_stack_top = 0x3FCEFFF0`);
- framebuffer (96 KB + 8 KB de folga) sai do `.bss` e vira area fixa logo
  abaixo da pilha (`screenmemsize()`/`screeninit()`, screen.c); o
  `conf.npage1` desconta esse tamanho.  Continua funcionando o `bind #i`
  (o `drawattach` chama `attachscreen`), sem fragmentar o pool;
- `poolsetchunk(mainmem, 16 KB)` e `(imagmem, 16 KB)`: o default (128 KB /
  300 KB) pegava pedacos grandes de xalloc e o `memimageinit` morria com
  ponteiro nulo (cause=28 em `memimageinit`) por falta de bloco contiguo;
- `conf.nproc = 8` (cada proc = KSTACK 8 KB do pool).

Orcamento honesto (sem PSRAM):

```
D/IRAM                     412 KB
  .dramro+.data+.bss     ~ 117 KB
  framebuffer               104 KB
  pilha                      16 KB
  pool (main+image)         180 KB  -> 45 paginas
```

O wm **nao cabe** mais nesse orcamento (a demo do About rodava com os
688 KB irreais): `wm: cannot load /dis/wmclient.dis: out of memory:
main`.  Graficos no silicio exigem PSRAM (fase 2 do roadmap), nao e' um
"nice to have".  O boot de console (sh + echo) cabe e foi validado.

### 45.3 Console no USB nativo (USB-Serial/JTAG)

O bootloader desta placa foi compilado com
`CONFIG_ESP_CONSOLE_UART_DEFAULT=y` **e**
`CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y`: por isso o ROM,
bootloader e panic aparecem no USB nativo, mas o nosso kernel so'
escrevia no UART0 (GPIO43/44).  Agora:

- `uartputc` espelha cada byte no USB-Serial/JTAG (0x60038000, EP1 +
  WR_DONE), com espera limitada (400 iteracoes) e descarte se o FIFO
  encher -- console nunca para o kernel;
- `uartgetc` tambem le' o RX do USB-Serial/JTAG (bit 2 de EP1_CONF), entao
  o shell e' interativo pela USB nativa;
- o marcador de `_startup` (em asm) escreve nos dois consoles, antes de
  qualquer inicializacao -- e' a primeira evidencia no silicio.

### 45.4 Ferramentas

- `scripts/ckimage.py <app.bin> [elf]` -- valida a imagem (ver 45.1).
- `scripts/console.py [-p porta] [-b 115200] [--reset] [-t seg]` -- console
  interativo (pyserial), com pulso de RTS opcional.
- `scripts/flash.sh [imagem] [porta]` -- grava a imagem completa em 0x0.
- `scripts/runqemu.sh` agora usa `exec` em vez de `cmd &`: com `&` o stdin
  vira /dev/null e o shell do guest nao recebe teclas.  Teste:
  `(sleep 8; echo 'echo ok') | ./scripts/runqemu.sh /tmp/flash_inferno.bin 15`.

### 45.5 Estado e evidencias (QEMU)

```
[esp32s3] _startup
[NIa]1            <- N: DROM nao mapeado no QEMU; I: entry ok; a: sem alias
...
Inferno
esp32s3: 180 KB livres, 45 paginas
drom[0x3C010020]=...      <- QEMU nao mapeia DROM (nada em runtime usa)
7
8
proc: criando processo
...
Initial Dis: "/dis/sh.dis"
...
$ ... vmachine: idle
ok                        <- echo ok
segunda                   <- echo segunda
```

No silicio esperamos `[YIA]` (DROM ok, entry ok, alias presente) e o mesmo
console; se o `Y` nao aparecer, o problema e' so' de DROM (nada depende
dele hoje).

### 45.6 Hardware: o que falta

Nesta sessao o sandbox bloqueia abrir `/dev/cu.usbmodem5CBC4437941`
(`EPERM`), entao a gravacao/leitura ficou para o agente pai ou para o
usuario.  Comandos exatos:

```
cd /Users/anderson/repos/esp32 && . ./scripts/env.sh
python3 scripts/ckimage.py inferno-os/os/esp32s3/kernel.bin \
                          inferno-os/os/esp32s3/kernel.elf
./scripts/flash.sh /tmp/flash_inferno.bin /dev/cu.usbmodem5CBC4437941
./scripts/console.py --reset -t 30          # ver o boot; digitar `echo ok`
```

(`/tmp/flash_inferno.bin`, 4 MB, sha256 9a6b2e7b28242e7aaf6a278805479847
7698e1f8251fc193113d0e7667aaccd3; app em 0x10000 sha256
29f6f12f2676eef6db2dba9a9a4fd38d32eabe350f0a5fa6b0781e47cf6db301.)

Proximos passos, em ordem:

1. Gravar e capturar o console (USB nativo **e** UART0).  Criterio:
   `[YIA]`, "Inferno", "180 KB livres", prompt e `echo ok`.
2. Se o `[Y]` falhar, investigar o mapeamento DROM do bootloader (nada
   depende dele, mas e' sintoma).
3. PSRAM: o bootloader **nao** inicializa PSRAM (o `sdkconfig.h` do
   bootloader nao tem `CONFIG_SPIRAM`; o da app tem `CONFIG_SPIRAM=y`,
   modo octal 80 MHz).  Duas rotas:
   (a) rebuild do bootloader com `CONFIG_SPIRAM_BOOT_INIT=y` e usar o
       mapeamento dinamico da IDF 5.5 (`esp_mmu_map_reserve_block_with_caps`);
   (b) inicializar no proprio kernel e mapear as 128 paginas de 64 KB em
       **0x3C800000-0x3D000000** (8 MB) via MMU, fora da pagina de DROM
       em 0x3C010000 -- e' o desenho mais simples para este port.
   E' o que devolve espaco para o wm/Draw e para o painel e-ink.
4. So' depois voltar ao bug do `spawn command`/about (a memoria deixou de
   mascara-lo).

### 45.7 Licoes

- O QEMU da Espressif nao modela D/IRAM aliasado nem os caches: qualquer
  conta de memoria feita nele para o S3 e' suspeita.  Conferir sempre com
  `soc.h`/`memory.ld.in`.
- Elf2image usa **secoes** do ELF, nao program headers: uma secao de
  saida por pagina de 64 KB, e alinhamentos internos vazam para o
  alinhamento da secao.
- Um `entry` de ELF que nao e' o primeiro byte do segmento e' uma fonte
  de confusao; com `ckimage.py` a consistencia ELF/imagem e' verificada a
  cada build.

## 46. Round 50: por que o entry no IROM morria — o cache do S3

O log real do Sticky (imagem do §45, entrada `0x42000020`, primeiro byte
`j` confirmado pelo ckimage) deu:

```
esp_image: segment 3: paddr=00020020 vaddr=42000020 size=80ca0h map
Loaded app from partition at offset 0x10000
Guru Meditation Error: Core 0 panic'ed (IllegalInstruction)
PC=0x42000020  A0=0x803cd058 (retorno do bootloader)  A1=0x3fceb340
EXCCAUSE=0 (IllegalInstruction)  EXCVADDR=0
```

`EXCCAUSE=0` e' a instrucao `ill` (op0=0), ou seja: o fetch de
`0x42000020` devolveu **zero**.  O `A1` ainda era a pilha do bootloader
(0x3fceb340, nao a nossa 0x3fcEEff0), entao a falha e' no **primeiro
fetch**, antes de qualquer instrucao nossa rodar.  Nao era o layout da
imagem (§45 ja' tinha deixado entry == load == primeiro byte).

### A causa

O ESP32-S3 (LX7) nao tem MMU de memoria virtual; o que mapeia flash/PSRAM
e' o **MMU do cache** (`mmu_hal_*`, tabela de 512 entradas de 64 KB em
0x600C5000).  O bootloader da IDF mapeia o IROM do app e liga o bit de
enable do cache, **mas nunca chama `rom_config_instruction_cache_mode`**:
quem aloca a SRAM do cache, ajusta tamanho/vias/linha e invalida e' o
*app*.  E' exatamente o que o `call_start_cpu0` da IDF faz, e por isso
todo app IDF tem o entry na **IRAM** (`call_start_cpu0` e' `IRAM_ATTR`),
nunca no IROM.  O comentario da IDF e' explicito:

> CPU0 can access external memory (cache) now. Please do not access
> external memory before this.

Sem esse init, o primeiro fetch do IROM le' zero e o CPU levanta `ill`.

### A correcao

1. `_startup` mudou para a **IRAM** (0x40378000, secao `.iram.text`), com
   um segmento RAM proprio na imagem; o entry agora e' 0x40378004.
2. Antes de tocar no IROM, o trampoline faz a mesma sequencia do
   `cache_init()` da IDF:

   ```
   rom_config_instruction_cache_mode(16 KB, 8 vias, 32 B)   @0x40001a1c
   rom_Cache_Suspend_DCache()                               @0x400018b4
   rom_config_data_cache_mode(32 KB, 8 vias, 32 B)          @0x40001a28
   Cache_Resume_DCache(0)                                   @0x400018c0
   ```

   (valores de `sdkconfig`: `CONFIG_ESP32S3_INSTRUCTION_CACHE_SIZE=0x4000`,
   `ICACHE_ASSOCIATED_WAYS=8`, `INSTRUCTION_CACHE_LINE_SIZE=32`,
   `DATA_CACHE_SIZE=0x8000`, `DCACHE_ASSOCIATED_WAYS=8`,
   `DATA_CACHE_LINE_SIZE=32`.)
3. **As funcoes da ROM usam a ABI windowed** (`entry a1,32` ... `retw.n`,
   `call8` internos; ver `esp32s3_rev0_rom.elf`).  Chamar com `callx0`
   quebra no `retw.n` (foi o panic 0x4004bb31 no QEMU).  Agora e'
   `mov a9, a2; callx8 a9`.
4. O trampoline imprime `[esp32s3] _startup (iram)` e, depois do init,
   `C`; so' entao `call0 main` (IROM).  Isso separa "IRAM roda" de
   "cache ok" de "main roda" no console.
5. A DRAM comecou a 0x3FC89000 (os 4 KB iniciais da janela D sao o alias
   do trampoline em 0x40378000) e o pool ficou em 176 KB.

Nota de terminologia: neste projeto "MMU" = MMU **do cache** (tabela
flash/PSRAM).  Nao existe MMU de paginacao; todo ponteiro e' fisico.

### Evidencia (QEMU, mesma imagem)

```
[esp32s3] _startup (iram)
C[NIa]1
...
Inferno
esp32s3: 176 KB livres, 44 paginas
Initial Dis: "/dis/sh.dis"
$ ... ok        <- echo ok
```

O `C` so' aparece se o init de cache completou; o QEMU tem a ROM real do
S3 (`esp32s3_rev0_rom.bin`) e as chamadas `callx8` retornam.  No
silicio esperamos `[YIA]` (Y = DROM mapeado; no QEMU e' N) e `C`.

### Estado do hardware

A imagem foi gravada e o panic foi reproduzido no silicio (§45/§46);
com esta correcao falta gravar de novo e capturar o console.  Se
aparecer `C` e depois `[?I?]1...`, o cache esta' resolvido; se parar em
`_startup (iram)` sem `C`, o problema esta' na chamada da ROM (ABI ou
endereco).  O `A1` no panic deve ser ~0x3fcEEff0 se a nossa pilha ja'
tiver sido carregada.

Arquivo: `/tmp/flash_inferno.bin` (4 MB, sha256
d66d56af90b64a99c803f95b13f9ae2259e90f37e8fb13bcb7e517ac31a647a4;
app 0x10000 sha256 cae56ec1d1d63bf48c34aeaa988cfda77e7cd95c637be8555e2e4241ae1c16b9).

Comandos:

```
cd /Users/anderson/repos/esp32 && . ./scripts/env.sh
./scripts/flash.sh /tmp/flash_inferno.bin /dev/cu.usbmodem5CBC4437941
./scripts/console.py --reset -t 30
```

### O entry da imagem e' o da IRAM (evidencia)

Um teste intermediario no hardware deu panic em `PC=0x42000020` e levantou
a duvida de se o bootloader ignoraria o entry do ELF.  Nao ignora: a
imagem gravada naquele teste era a de 22:24 (sha256 9a6b2e7b), gerada
*antes* do trampoline de IRAM -- o campo `entry` do header dela e'
0x42000020 (o ELF correspondente tambem).  O ELF com entry 0x40378004 que
foi inspecionado era um rebuild posterior.  Prova de que o bootloader usa
o entry do header: no QEMU, com a imagem nova, ele salta para 0x40378004
e imprime `[esp32s3] _startup (iram)` -- codigo que so' existe la';
se tivesse saltado para 0x42000020, o QEMU teria dado `ill` como o
silicio.  Conferir sempre com:

```
python3 - <<'X'
import struct
d=open('/tmp/flash_inferno.bin','rb').read()
print(hex(struct.unpack_from('<I', d, 0x10004)[0]))   # entry da app
X
```

Um stub `.irom.start` que salta para a IRAM (tentado em paralelo) **nao
resolve**: ele executa do IROM antes do init de cache, que e' exatamente
o fetch que volta zero.  A primeira instrucao tem que estar na IRAM.

### Nota sobre a flash

A placa tem **32 MB de flash** e 8 MB de PSRAM (informacao da Seeed).  O
bootloader em uso foi gerado com `CONFIG_ESPTOOLPY_FLASHSIZE="2MB"` e o
`merge_bin` grava/patcheia para 4 MB; a partition table e' a do
hello_world (factory app de 1 MB em 0x10000).  Para o kernel atual
(600 KB) isso basta.  Quando a PSRAM entrar (fase 2), vale reconstruir o
bootloader com 32 MB de flash, `CONFIG_SPIRAM_BOOT_INIT=y` e uma
partition table maior — assim o app deixa de ficar limitado a 1 MB.

## 47. Round 51: a IRAM do S3 e' so' de instrucao (LoadStoreError)

Com a imagem do §46 (entry na IRAM + init de cache), o Sticky finalmente
saltou para o nosso codigo: `PC=0x4037805a`, `A1=0x3fceeff0` (a nossa
pilha, nao mais a do bootloader) -- o entry da IRAM e' respeitado.  Mas
veio `LoadStoreError` com `EXCVADDR=0x40378028`.

O PC 0x4037805a e' `l8ui a5, a4, 0`, lendo a string do marcador que
estava em `.iram.text` (0x40378028).  No ESP32-S3 a janela
`0x40370000-0x403E0000` e' o **barramento de instrucao**: `l32r` funciona
(usa o caminho de instrucao), mas load/store de **dado** (`l8ui`,
`l32ui`, `l32i`) de `0x40378xxx` da' LoadStoreError.  O `memcpy` do
bootloader carregando o segmento funciona porque *store* e' permitido;
o que nao funciona e' *load* de dado.

Correcao: o marcador agora e' emitido com `movi` + `s8i` (cada byte como
imediato), sem ler string da IRAM.  Regra para o futuro: **nada de dados
em `.iram.text`**; se precisar de constante, use `l32r` (pool de
literais, que e' instruction-path) ou ponha o dado na DRAM/DROM.

Evidencia no silicio (com a imagem anterior):

```
segment 5: paddr=000a2198 vaddr=40378000 size=00158h load
Loaded app from partition at offset 0x10000
Guru Meditation Error: Core 0 panic'ed (LoadStoreError)
PC: 0x4037805a  A1: 0x3fceeff0  EXCCAUSE: 0x3  EXCVADDR: 0x40378028
```

### Proximo risco conhecido: root FS no IROM

`.iromdata` (root FS, ~197 KB) esta' no IROM e o `devroot` o le' com
loads de dado em `0x4205xxxx`.  Se a janela IROM tambem for so' de
instrucao no silicio, o boot imprime "Inferno" e morre no `disinit`.
Plano B (se acontecer): mover o `.iromdata` para o DROM
(`0x3C010020+0x100`), que e' a janela de dado -- o QEMU le' DROM como
lixo (0xdeadbeef em 0x3C100020), entao provavelmente sera' preciso
duplicar o FS (DROM + IROM) e escolher em runtime pelo magic do
app_desc, ou aceitar a divergencia QEMU/silicio nesse ponto.

## 48. Round 52: root FS na DRAM e shell no console (bring-up)

Com a imagem do §47 (probe de IRAM removido), o Sticky chega ate' o
`disinit` e morre ao carregar o modulo:

```
[NI]1
Inferno
esp32s3: 176 KB livres, 44 paginas
Initial Dis: "/dis/sh.dis"
newlink: fn=... 'tokenize'
   (load/store error)
```

O `devroot` le' o FS byte a byte; `.iromdata` estava no IROM, que no S3
so' serve para instrucao (o mesmo problema do §47, agora nos dados do
FS).  Tambem confirma que o DROM mapeado pelo bootloader nao devolve o
app_desc no silicio (`N`), e que `l32r`/`l32i` funcionam (codigo rodou
do IROM ate' o disinit).

### Correcao (caminho rapido para ter console)

1. **Root FS enxuto**: `rootimg-console/` com sete arquivos (19.602 B):
   `dis/sh.dis`, `dis/echo.dis` e `dis/lib/{env,bufio,string,filepat,readdir}.dis`.
   `rootfs.c` regenerado por `hostbuild/mkroot.py`.  O FS completo
   continua em `rootimg/` (backup do rootfs.c antigo em /tmp; para
   voltar: `python3 hostbuild/mkroot.py rootimg \
   inferno-os/os/esp32s3/rootfs.c`).
2. **`.iromdata` -> DRAM** (`.dramro`): o FS passa a ser lido pela janela
   de dado.  Custo: pool 176 -> 164 KB (41 paginas), suficiente para o
   shell (`echo ok`, `echo segunda` validados no QEMU).
3. **`fbdump` removido** do handler de excecao: 96 KB de hex no console
   travavam o bring-up.  `exchandler` so' imprime
   cause/epc/vaddr/ra (e `fbdump()` continua existindo para chamada
   manual).
4. Nada mais le' dado de IRAM/IROM: o IROM tem so' codigo+vecbase e a
   IRAM so' o trampoline.

### Experimento que NAO foi adiante: self-map do DROM

O QEMU honra escrita direta na tabela de MMU (`0x600C5000`): escrevendo
`mmu[1] = 1` o `0x3C010020` passa a devolver `0xABCD5432` (o bootloader
deixou `3` la', por isso o `N`/lixo).  Com isso daria para por o FS no
DROM (200 KB) sem enxugar.  Mas o build com FS no DROM + self-map
crashou no QEMU dentro de `vseprint`, com `A0=0x803781d4` (retorno
windowed para o trampoline) -- provavel interacao entre as chamadas
`callx8` da ROM de cache e o codigo call0.  Fica anotado como caminho
possivel, mas nao e' necessario agora; a DRAM resolve.

### Progressao do bring-up no silicio (registro)

| imagem | resultado no Sticky |
|---|---|
| 9a6b (entry no IROM) | `ill` em 0x42000020 (fetch volta zero) |
| d66d (entry IRAM, marcador com string) | `LoadStoreError` em 0x4037805a (`l8ui` do marcador) |
| bd28 (marcador por imediato) | IRAM roda, `main` roda; fault em 0x42000d00 (probe `*(uchar*)_startup`) |
| db0e (probe removido) | `Inferno`, 176 KB, `disinit`, morre ao ler o FS do IROM |
| 18cc (FS enxuto na DRAM) | **(pendente de gravacao)** |

### Estado do codigo

- `/tmp/flash_inferno.bin` = 18cc5c75..., entry 0x40378004, 5 segmentos,
  414 KB (cabe folgado na particao de 1 MB).
- QEMU: `C[NI]1`, `Inferno`, `164 KB livres, 41 paginas`,
  `Initial Dis: "/dis/sh.dis"`, `ok`, `segunda`.
- Proximo marco depois do console: **PSRAM** para devolver o FS completo
  (fontes 101 KB + icons 21 KB + wm 78 KB), o pool grande e o wm.

## 49. SHELL NO HARDWARE REAL (Sticky)

```
[NI]1
Inferno
esp32s3: 164 KB livres, 41 paginas
Initial Dis: "/dis/sh.dis"
$ echo ok
ok
$ echo segunda
segunda
```

O Inferno boota no ESP32-S3 real (Seeed reTerminal Sticky, MAC
c4:9e:7e:18:f4:dc) e executa comandos no shell pelo console.

Caminho percorrido no silicio (cada panic ensinou algo):
- 9a6b: entry no inicio do segmento IROM (padding) -> ill;
- d66d: entry na IRAM, mas fetch do IROM voltava zero -> faltava
  `rom_config_instruction_cache_mode` (windowed ABI, callx8);
- bd28: probe lendo byte da IRAM -> LoadStoreError (janela so' de
  instrucao, acesso de dado tem que ser 4 bytes alinhado);
- db0e: root FS no IROM lido byte a byte -> LoadStoreError;
- 18cc: **root FS enxuto na DRAM** (19.6 KB, 7 arquivos) -> shell OK.

Estado: IRAM so' trampoline; IROM so' codigo+vecbase; dados e root FS na
janela D da DRAM (0x3FC88000-0x3FCF0000); pool 164 KB/41 paginas.

Proximo: PSRAM (FS completo + fontes + wm), depois e-ink e rede.

## 50. Round 53: PSRAM octal de 8 MB no kernel (e a MMU compartilhada I/D)

A PSRAM octal do Sticky funciona: o kernel inicializa o controlador
(pinos, SPI1/user commands, registradores de modo), mapeia as 128 paginas
de 64 KB em **0x3C800000-0x3D000000** e usa a memoria para o pool do Dis
(8 MB) e para o framebuffer.  De quebra, o misterio do `N` do app_desc
(§45/§48) foi resolvido: **a MMU do cache do S3 e' compartilhada entre os
barramentos I e D**, e o DROM em 0x3C010020 (entrada 1) colidia com a
segunda pagina do IROM.  O DROM foi para 0x3C400020 (entrada 64) e o
app_desc passou a ser lido, byte a byte, do flash.

Tudo validado no QEMU (as duas rotas: com e sem PSRAM).  Ainda **nao**
gravado no Sticky nesta sessao (o agente que grava e' o pai).

### 50.1 O que ficou funcionando

```
C[YI]1            <- init de cache, Y: DROM ok, I: entry na IRAM
Pabcdefghp        <- estagios do psraminit (a..h) + p = terminou
...
Inferno
esp32s3: 8332 KB livres (268 KB DRAM + 8064 KB PSRAM), 2083 paginas
psram: ok 8 MB mapeados em 0x3C800000
psram: clk core=80 flash=80 psram=40 mr0=28 mr1=0d mr2=93 mr8=07
drom[3c400020]=abcd5432 (esperado ABCD5432)
drom: version="inferno-esp32s3" base=3c400020
attachscreen: fb=3c800000 r=[0 0][400 240] chan=38 depth=8 ...
Initial Dis: "/dis/sh.dis"
$ echo ok
ok
```

- banco 0: DRAM livre (268 KB, 386 -> 67 paginas), sem o framebuffer;
- banco 1: PSRAM, 0x3C820000-0x3D000000 (2016 paginas, 8064 KB);
- framebuffer: 0x3C800000 (128 KB reservados no inicio da janela);
- fallback: sem PSRAM o kernel sobe como antes (164 KB, fb em
  0x3FCD2000, `psram: falhou ...`), com o mesmo shell.

### 50.2 O init: ordem, enderecos e registradores

`psram.c`, `psraminit()`.  Estagios (as letras sao os marcadores no
console, uteis quando o console ainda nao imprime):

| # | marca | o que faz |
|---|---|---|
| 0 | `P` | dump dos clocks (CORE_CLK_SEL, CLOCK, SRAM_CLK) |
| 1 | `a` | pinos: `esp_rom_opiflash_pin_config()` + CS1/IO_MUX |
| 2 | `b` | CS hold/setup e ECC desligado |
| 3 | `c` | clock da PSRAM em 40 MHz + dummy variavel |
| 4 | `d` | MR0/MR8 (latencia/burst) e leitura de MR0..MR8 |
| 5 | `e` | fases do cache (SPI0) para a PSRAM |
| 6 | `f` | MMU: 128 paginas em 0x3C800000 |
| 6 | `g` | teste de escrita/leitura pelo cache (512 KB) |
| 6 | `h` | ok |

Bases: SPI0 (cache) 0x60003000, SPI1 (user) 0x60002000, MMU 0x600C5000,
EXTMEM 0x600C4000, SYSCON 0x60026000, IO_MUX 0x60009000.

Pinos (o bootloader so' configura os do flash: CS0/CLK/D0-D3):

- CS1 = GPIO26 (IO_MUX +0x6c), funcao 0 (SPICS1), drive 3;
- D4-D7 = GPIO33-36 (IO_MUX +0x88/+0x8c/+0x90/+0x94), funcao 4 (SPIIO4-7);
- `SPI_MEM_DATE_REG(0)` (0x600033FC): habilita o drive do clock vindo do
  MSPI (BIT(4)) e poe `SPI_SMEM_SPICLK_FUN_DRV`=3 (bits 1:0).

Registradores SPI usados (offset a partir da base de cada SPI):

| offset | nome | valor/uso |
|---|---|---|
| 0x14 | CLOCK | so' leitura (divisor do flash) |
| 0x50 | SRAM_CLK | divisor da PSRAM: `(div-1)<<16 | (div/2-1)<<8 | (div-1)` |
| 0xDC | SPI_SMEM_AC | CS hold/setup: hold=3, setup=3, hold_delay=2 |
| 0xE0 | DDR | BIT(1) = dummy variavel do flash |
| 0xE4 | SPI_SMEM_DDR | BIT(1) dummy variavel, BIT(0) DDR_EN, BIT(3:2) sem swap |
| 0x40 | CACHE_SCTRL | comando/addr/dummy da PSRAM no caminho do cache |
| 0x48/0x4C | SRAM_DRD/DWR_CMD | cmd 0x0000 (read) / 0x8080 (write), 16 bits |
| 0x44 | SRAM_CMD | SCMD_OCT/SADDR_OCT/SDOUT_OCT/SDIN_OCT/SDUMMY_OUT |
| 0xEC | CORE_CLK_SEL | 0=80, 1=120, 2=160, 3=240 MHz |
| 0x3FC | DATE | drive do pino de clock |

Fora do SPI: `SYSCON_SRAM_ACE0_ATTR` (0x60026058) bit 8 = ECC desligado;
`EXTMEM_DCACHE_CTRL1` (0x600C4004) bits 0/1 = garante o bus D0 ligado.

Comandos OPI na PSRAM, via `esp_rom_opiflash_exec_cmd(1, OPI_DTR=7, ...)`:

- le' MR: cmd 0x4040, cmd 16 bits, addr 32 bits, dummy 8 bits
  (`2*(5-1)`), dados 16 bits; MR0/MR1 em addr 0, MR2/MR3 em addr 2;
- escreve MR: cmd 0xC0C0, dummy 0, dados 16 bits;
- `cs_mask` = BIT(1) (CS1).

MR0 gravado: `lt=1` (latencia fixa), `read_latency=2` (10 ciclos),
`drive=0` -> **0x28**.  MR8: burst de 1024 B (`bl=3`) -> **0x07**.
Leitura de volta no QEMU: `mr0=28 mr1=0d mr2=93 mr8=07` (0x0d = vendor
AP, 0x93 = density 3/8 MB + dev_id 2 + good-die) -- identico ao log da
IDF (`octal_psram: vendor id 0x0d ... density 0x03`).

### 50.3 ABI windowed da ROM: o que realmente importa

As funcoes da ROM (`esp_rom_opiflash_exec_cmd`, `..._pin_config`,
`esp_rom_spi_set_dtr_swap_mode`) sao windowed.  Chamar de codigo call0
passa por `psram_romcall` (l.s).  Regras que custaram dois crashes no
QEMU (e que estao documentadas no `README_WINDOWS.rst` do Zephyr):

1. **CALL8 nao gira a janela**: ele poe a rotacao em `PS.CALLINC` e nos
   dois bits altos do endereco de retorno.  Quem gira e' o `ENTRY` do
   chamado, e ele **copia o a1 (SP) do chamador** para o novo a1 (menos o
   tamanho do quadro).  Ou seja: o chamado usa a NOSSA pilha; nao existe
   "a9 = SP do chamado" (era o modelo errado e dava copia de lixo para os
   argumentos 7+).
2. Os 6 primeiros argumentos vao em **a10..a15** (que o chamado ve como
   a2..a7).  Os argumentos 7..13 vao em **[a1+0..24]** do chamador -- a
   rotina abre 48 bytes de quadro para eles.
3. `a12..a15` sao **callee-saved** no call0 e caem justamente na janela
   do chamado: precisam ser salvos/restaurados (sem isso o chamador ve
   `romargs` virar 0 e o kernel morre com StoreProhibited em `s32i`).
4. `callx8` do `a2` (o ponteiro da funcao), nao do a9.

O sintoma de (1) foi o QEMU **cair com SIGSEGV** (`access_with_adjusted_
size` -> ponteiro nulo): o `mosi_bit_len` lido do lixo virava 33 milhoes e
o loop de copia do `esp_rom_spi_cmd_config` escrevia W0..Wn para fora do
barramento SPI.  Bom lembrete: um argumento errado na ROM pode derrubar o
emulador, nao so' o guest.

### 50.4 Clock: 40 MHz, sem tuning

A IDF faz `mspi_timing_psram_tuning()` para 80 MHz.  O tuning e'
especifico de silicio e o proprio IDF declara que **nao e' necessario
abaixo de 40 MHz** (`MSPI_TIMING_PSRAM_NEEDS_TUNING = module_clock > 40`,
modo DTR).  Como o clock da PSRAM tem registrador proprio
(`SPI_MEM_SRAM_CLK_REG`, 0x60003050), da' para baixar so' a PSRAM:

    core = CORE_CLK_SEL (80 MHz) -> div = 2 -> PSRAM 40 MHz
    SRAM_CLK = (div-1)<<16 | (div/2-1)<<8 | (div-1)

O **flash fica em 80 MHz** (o bootloader configurou; nao mexemos), entao
o codigo no IROM continua na mesma velocidade.  Nao chamamos
`mspi_timing_enter_low_speed_early()` (que troca a fonte do clock do
MSPI e derruba o cache; exigiria rodar da IRAM) nem o tuning.

A PSRAM fica mais lenta que o possivel (40 em vez de 80 MHz) -- trade
consciente por confiabilidade no bring-up; subir depois e' so' mudar
`PSRAM_MHZ` e portar o tuning.

### 50.5 MMU do cache: 128 paginas em 0x3C800000

Entrada da MMU (S3, 512 entradas de 64 KB em 0x600C5000):

    entrada = (vaddr & 0x1FFFFFF) >> 16
    valor   = (paddr >> 16) | BIT(15)   (BIT(15)=1 -> PSRAM, 0 -> flash)
               BIT(14) = invalid

Para 0x3C800000: entrada 128; 8 MB = 128 paginas -> entradas 128..255
(0x3C800000-0x3D000000), fora da pagina de DROM (64) e do IROM (0..5).
O teste escreve/le' 4 KB por pagina (512 KB no total, mais que os 32 KB
do D-cache) e confere um padrao; qualquer divergencia desfaz o mapeamento
e cai no fallback.

### 50.6 A descoberta: a MMU e' compartilhada entre I e D

O `N` do app_desc (§45.5, §48) nunca foi problema de bootloader: no S3 a
**mesma tabela de 512 entradas** serve o barramento I (0x42000000+n) e o
D (0x3C000000+n) -- `SOC_MMU_DBUS_VADDR_BASE` e `SOC_MMU_IBUS_VADDR_BASE`
apenas mudam o bit 25, que o mascara `0x1FFFFFF` descarta.  Prova:

- DROM em 0x3C010020 -> entrada 1; IROM em 0x42000020 com 332 KB ocupa as
  entradas 0..5; a pagina 0x42010000 tambem e' a entrada 1.
- O bootloader mapeia o DROM primeiro (entrada 1 <- pagina 1 do flash) e
  depois o IROM (entrada 1 <- pagina 3).  O IROM ganha.
- Foi exatamente o que o QEMU devolveu em 0x3C010020: `0x10f0cd22`, que
  esta' no **offset 0x30020 do arquivo** -- a pagina 3, ou seja, o
  conteudo da entrada 1 do IROM.
- Confirmacao pelo outro lado: escrever `mmu[1]=1` faz o app_desc
  aparecer (`abcd5432`) e o kernel morre logo depois com `ill` em
  0x42010414 -- a segunda pagina do IROM, que perdeu o mapeamento.

Correcao: **DROM em 0x3C400020** (entrada 64).  IROM 0..5, DROM 64..127
(4 MB de espaco), PSRAM 128..255.  `linker.ld` (ORIGIN), `mem.h`
(`DROM_BASE`), `main.c` (reescreve a entrada 64 e confere o app_desc) e
`ckimage.py` (a faixa 0x3C000000-0x3C800000 ja' cobre 0x3C400020; nada a
mudar).  O boot continua checando `format` do app_desc (magic 0xABCD5432)
e imprime a string `version[]` lida byte a byte.

Custo: 1 segmento DROM de 0x100 bytes em outra pagina; o resto igual.

### 50.7 Integracao no kernel

- `confinit()`: com `psramok`, banco 0 = DRAM livre depois do `end` (sem
  framebuffer) e banco 1 = PSRAM a partir de 0x3C820000.  Sem PSRAM, o
  arranjo antigo (um banco na DRAM, fb logo abaixo da pilha).
  `bank0bytes/bank1bytes` guardam os tamanhos porque `xinit()` reescreve
  `npage0/npage1` com o endereco final.
- `poolsizeinit()`: `mainmem` cresce em chunks de 64 KB (16 KB no modo
  DRAM) e o `imagmem` vai a 2 MB (era 64 KB, o minimo para o console).
- `screen.c`: `screeninit()` usa `PSRAM_FB` (0x3C800000) se `psramok`,
  senao o endereco fixo na DRAM.  `screenmemsize()` so' e' descontado do
  pool no modo DRAM.
- `exchandler`: antes do `print` (que e' silencioso antes do
  `uartinstall`), imprime `!cc EPC EXCVADDR RA` em hex pelo UART.  O
  `trap.S` agora passa o a0 interrompido como RA (antes ia lixo).

### 50.8 QEMU: como rodar (e o que ele nao modela)

`scripts/runqemu.sh` mudou: por padrao sobe com

    -m 8M                                   # nesta machine, -m = tamanho da PSRAM
    -global driver=ssi_psram,property=is_octal,value=true
    -global driver=timer.esp32s3.timg,property=wdt_disable,value=true

O `-m 8M` e' o que **cria** o device de PSRAM (`esp32s3_machine_init_
psram` usa `machine->ram_size`; sem `-m` nao existe PSRAM nenhuma).  O
`wdt_disable` evita que um hang do guest reinicie a maquina no meio do
teste (foi assim que o primeiro hang apareceu como reset).  `PSRAM=0
./scripts/runqemu.sh ...` testa o fallback sem PSRAM.

O que o QEMU nao modela (nao confiar nele para isso):
- leitura de DROM pelo bootloader (por isso o self-map da entrada 64);
- `SPI_MEM_SRAM_CLK`, `CACHE_SCTRL`, `SPI_SMEM_*`: writes sao aceitos,
  reads voltam 0 -- o `psram: clk ... psram=40` imprime o valor
  *programado*, nao o lido;
- o modelo de PSRAM (`ssi_psram`) so' implementa os comandos de
  registrador (0x4040/0xC0C0); dados vao pelo espaco de memoria da MMU.
  O `s_check_psram_connected` da IDF (SYNC_WRITE/READ) nao funcionaria
  aqui -- por isso o teste e' pelo cache, que e' o caminho real;
- o flash e' modelado como um segundo `ssi_psram` (cs=0) na mesma barra.

### 50.9 Estado e numeros

```
kernel.bin   417.040 bytes   sha256 74613248e4b504c6...a387047
entry        0x40378004 (dentro do segmento IRAM 0x40378000+4)
flash 4 MB   sha256 6a548913f7370e08...44fbe4e4
segmentos: 0 DROM 0x3c400020 (0x100) | 1 RAM 0x3fc89000 | 2 RAM 0x3fc93978
           3 IROM 0x42000020 (0x513c0) | 4 RAM 0x3fc98eec | 5 IRAM 0x40378000
```

ckimage: OK (1 DROM + 1 IROM, congruencia de 64 KB, entry na IRAM,
checksum e sha256).

### 50.10 Proximo: root FS completo (orcamento medido)

`rootimg/` tem **200.529 bytes** (84 arquivos: 132 KB de /dis, 280 KB de
fontes em blocos mas ~170 KB de dados, 24 KB de icones -- o total real e'
200 KB).  Cabe no DROM:

    417 KB (kernel atual) + 200 KB (FS) + padding de 64 KB (~pior caso)
    = ~681 KB  <  1 MB da particao factory

Plano (o DROM ja' esta' pronto para isso, entradas 64..67):

1. `hostbuild/mkroot.py`: secoes/simbolos parametrizados; gerar
   `rootfs.c` (console, `.dramro`) e `rootfs-full.c` (`.dromro`).
2. `linker.ld`: `.rodata` = app_desc + `.dromro` (mesma secao de saida,
   DROM a partir de 0x3C400020; o elf2image ve um segmento so').
3. `main.c`: depois do `psraminit`, se o app_desc e a string `version`
   conferirem, `memcpy(rootdata, rootdata_full, ...)` (as duas tabelas
   tem os mesmos nomes; a de console fica como fallback).  Sem mexer no
   `devroot.c` do port.
4. QEMU: `ls /dis`, `wm` (com 8 MB o pool nao e' mais o limite; o bug do
   `spawn command` do §43/44 e' o proximo candidato a aparecer).
5. Se o FS for maior que ~600 KB depois, ai' sim: particao factory de
   2 MB (rebuild do `hello_world`/partition table) ou FS fora da
   particao lido para a PSRAM via ROM.

### 50.11 Arquivos

- `os/esp32s3/psram.c` (novo): init, ROM trampoline, MMU, teste.
- `os/esp32s3/l.s`: `psram_romcall` (windowed ABI) na IROM.
- `os/esp32s3/main.c`: ordem de boot (trapinit e PSRAM antes do
  confinit), pools, DROM, prints.
- `os/esp32s3/mem.h`: `DROM_BASE`, `PSRAM_MAP_*`, `PSRAM_FB`,
  `PSRAM_POOL_*`.
- `os/esp32s3/screen.c`: fb na PSRAM.
- `os/esp32s3/trap.c`/`trap.S`: dump de excecao em hex pelo UART.
- `os/esp32s3/linker.ld`: DROM em 0x3C400020.
- `scripts/runqemu.sh`: `-m 8M` + PSRAM octal + wdt off; `PSRAM=0`.

Licoes novas:
- A MMU do cache do S3 e' **uma so'** para I e D: DROM e IROM precisam de
  faixas de 64 KB disjuntas.  Conferir `(vaddr & 0x1FFFFFF) >> 16`.
- Chamada de ROM windowed de codigo call0: `ENTRY` copia o a1, os args
  7+ vao em [a1+0..], e a12-a15 sao callee-saved (salvar!).
- O QEMU pode *cair* (SIGSEGV) com um argumento errado para a ROM; um
  hang com reset e' o WDT do TIMG, nao o nosso kernel.
- `-m 8M` e' o que liga a PSRAM no QEMU da Espressif.

## 51. Round 54: a PSRAM no silicio — a fase lenta de 20 MHz (e o diagnostico)

No Sticky o primeiro contato com a PSRAM falhava:

```
psram: falhou sem resposta nos registradores de modo
psram: clk core=80 flash=80 psram=40 mr0=2b mr1=00 mr2=2b mr8=2b
esp32s3: 164 KB livres (164 KB DRAM, sem PSRAM), 41 paginas
drom[3c400020]=abcd5432 (ok)
```

`mr1=00` (o vendor deveria ser 0x0d AP ou 0x1a UnilC) e os tres
registradores lendo o **mesmo** 0x2b dizem que a leitura nao veio do
chip.  Mas o barramento nao estava solto: `esp_rom_opiflash_pin_config()`
liga pull-up nos 11 pads e uma linha flutuando daria 0xff, nao 0x2b.  O
valor e' deterministico -- e' amostragem errada, nao ausencia de chip.

### 51.1 A causa: o init tem que ser em baixa frequencia

A IDF, em `esp_psram_impl_enable()` (esp32s3/esp_psram_impl_octal.c),
faz exatamente isto antes de tocar nos registradores da PSRAM:

```c
mspi_timing_enter_low_speed_early();    /* 20 MHz, din_mode/num = 0 */
SET_PERI_REG_MASK(SPI_MEM_DDR_REG(1), SPI_MEM_SPI_FMEM_VAR_DUMMY);
esp_rom_spi_set_dtr_swap_mode(1, false, false);
s_init_psram_mode_reg(1, &mode_reg);
```

`mspi_timing_get_psram_low_speed_freq_mhz()` devolve **20** e o
`mspi_timing_enter_low_speed_early()` poe SPI0 e SPI1 em 20 MHz (com o
cache desligado) e zera os `din_mode/din_num` dos dois barramentos.

O nosso kernel pulava essa fase.  O bootloader deixa o flash a 80 MHz em
**SLOW READ** (log do 2o estagio: `Boot SPI Speed : 80MHz` / `SPI Mode :
SLOW READ`) com `din_mode/din_num = 0`.  Os comandos de registrador da
PSRAM vao pela SPI1 e usam o divisor de *flash* do SPI1 -- e' por isso
que a IDF chama `mspi_timing_config_set_flash_clock()` em
`mspi_timing_psram_init()` antes de ler a PSRAM pela SPI1.  Ou seja: os
nossos comandos estavam saindo a **80 MHz com zero de atraso de
entrada**.  A 80 MHz o dado da PSRAM chega depois da borda em que o MSPI
amostra; o que se le' e' o barramento "quase um bit atras", sempre o
mesmo padrao -> os tres MRs devolvem 0x2b.

Conferencias que descartamos no caminho (todas corretas no codigo):

- offsets/bits de `SPI_MEM_CLOCK/SRAM_CLK/SMEM_AC/CACHE_SCTRL/SRAM_CMD/
  DDR/SMEM_DDR/DATE/CORE_CLK_SEL`, `SYSCON_SRAM_ACE0_ATTR` (0x58) e
  `EXTMEM_DCACHE_CTRL1` (0x04) batem com `register/soc/*.h` do S3;
- IO_MUX: CS1 = GPIO26 (offset 0x6c, funcao 0, drive 3) e D4-D7 =
  GPIO33-36 (0x88..0x94, funcao 4) sao os mesmos numeros da tabela
  default da ROM (`esp_rom_opiflash_pin_config`, dissecada do
  `esp32s3_rev0_rom.elf`: 11 pads = 30,29,32,31,28,27,33,34,35,36,37);
- o `esp_rom_opiflash_exec_cmd` (0x4004e058) monta a transacao e o
  `esp_rom_spi_cmd_start` (0x4004e0d0) **liga o CS1** via
  `MISC[1:0] = ~cs_mask & 3` -- o `cs_mask = BIT(1)` esta' certo;
- `esp_rom_spi_set_op_mode(1, OPI_DTR=7)` (0x4004dd2f) liga
  `FCMD_OCT|FADDR_OCT|FDIN_OCT|FDOUT_OCT|FASTRD` e `DDR_EN`, com o
  comando em SDR (`DDR_CMD_DIS=0`) -- a transacao OPI esta' montada.

### 51.2 A correcao

`psraminit()` agora tem a fase lenta antes do primeiro comando:

| marca | o que faz |
|---|---|
| `a` | pinos: `esp_rom_opiflash_pin_config()` + CS1 + drive do clock |
| `b` | CS hold/setup + ECC desligado |
| `c` | dummy variavel + `esp_rom_spi_set_dtr_swap_mode(1)` |
| `d` | **SPI1 e SRAM_CLK em 20 MHz** e sonda de MR0/MR1/MR2 |
| `e` | MR0/MR8 (ja' com o chip respondendo) |
| `f` | sync write/read de 32 bits (caminho de dados) |
| `g` | fases do cache (SPI0) |
| `h` | MMU + teste do cache a 40 MHz (cai para o clock da fase `d`) |
| `i` | ok |

Detalhes que importam:

- o divisor que vale para os comandos de registrador e' o **do flash do
  SPI1** (`SPI_MEM_CLOCK_REG(1)`, 0x60002014); o flash do cache (SPI0)
  tem registrador proprio e continua a 80 MHz.  O valor original do SPI1
  e' salvo e restaurado no fim (dump `cfg0`/`cfg1`);
- a sonda tenta 20 MHz (valor da IDF), depois 10, 5 e 40.  O primeiro
  clock em que o vendor id confere e' o que vale e aparece em
  `psram: clk ... init=N`;
- se o clock da sonda for < 40, o cache **comeca em 40** e cai para o da
  sonda se o teste falhar, com `Cache_Invalidate_DCache_Items` no meio
  (sem isso as linhas sujas da primeira tentativa fariam a segunda passar
  sem ler a PSRAM);
- MR8: a IDF (sem ECC) nao escreve.  O build anterior escrevia MR8 a
  partir de leitura invalida (0x2b) e a PSRAM **nao perde os mode
  registers num reset do SoC**; agora MR8 so' e' reescrito quando o valor
  lido esta' fora da faixa sa (`bits 7:4 != 0` ou `bl == 0`), com 0x07
  (bl=3, bt=1 = 1K).  Um power-cycle tambem conserta;
- vendor desconhecido nao aborta: se MR1 nao for 0x00/0xff e a densidade
  em MR2 for != 0, seguimos (a IDF so' avisa) e o teste do cache decide.

### 51.3 Diagnostico: o que sai no console antes do Inferno

Tudo pelo UART (o `print()` do Inferno ainda nao existe nessa hora), no
formato `psram: <tag> nome=valor ...` com valores em hex de 8 digitos.
As letras de etapa (`a`..`i`) continuam saindo coladas na linha seguinte,
como antes:

```
P
psram: boot0 clk=.. sclk=.. ctrl=.. misc=.. ac=.. date=.. scmd=.. sctrl=..
              ddr=.. sddr=.. clksel=.. dinm=.. dinn=.. sdinm=.. sdinn=..
psram: boot1 clk=.. ctrl=.. misc=.. user=.. usr1=.. usr2=.. ddr=.. dinm=.. dinn=..
psram: bootio cs1=.. clk=.. d4=.. d5=.. d6=.. d7=.. dqs=..
psram: efuse spiconfig=.. opiconfig=..
apsram: iomux  (os mesmos pads depois do init)
bcdpsram: probe20 spi1clk=14 sramclk=.. mr0=.. mr1=.. mr2=.. mr0b=..
epsram: mr0 readback=28 ok | (escrita nao pegou)
fpsram: sync w=5a6b7c8d r=.. ok | FALHOU
psram: cfg0 / cfg1  (estado final dos dois MSPI)
ghi
```

Leitura rapida em caso de falha:

- `iomux` com CS1 `MCU_SEL=0`/`FUN_DRV=3` (valor ~0x00000c00) e D4-D7
  `MCU_SEL=4` + `FUN_IE=1` (bit 9, valor ~0x00004200) = pads certos.  Se
  D4-D7 vierem 0, a ROM nao configurou (ramo do efuse) e o mux manual
  precisa cobrir tambem IE;
- `boot1 dinm/dinn != 0` = o flash foi tunado; a sonda a 20 MHz herda esse
  atraso.  O proprio init imprime um aviso nesse caso; o proximo passo e'
  zerar `din_mode/num` **da IRAM, com o cache desligado** (como a IDF faz
  em `mspi_timing_enter_low_speed_early`);
- `probe* mr1=00` em todos os clocks = o chip nunca responde: conferir
  `misc` (CS1_DIS), o pad do CS1 e se o clock chega (scope);
- `probe* mr1=0d` mas `mr0 readback` falha = caminho de escrita dos MRs;
- `probe*` muda de valor entre 20/10/5 = e' atraso/amostragem (o clock
  menor e' o que vale, e e' ele que o cache vai usar se 40 falhar);
- teste do cache falhando: a linha traz `nbad`, primeiro endereco,
  esperado e lido.

### 51.4 QEMU (validado nas duas rotas)

Com PSRAM (`-m 8M`), identico ao log real de boot (os registradores do
SPI0 saem 0 porque o QEMU nao os modela):

```
C[YI]1
P
psram: boot0 clk=00000000 sclk=00000000 ... dinm=00000000 dinn=00000000
psram: boot1 clk=80000000 ctrl=00aca008 misc=00000000 user=800000c0 ...
psram: bootio cs1=00000000 ...
psram: efuse spiconfig=00000000 opiconfig=00000000
apsram: iomux cs1=00000000 ...
bcdpsram: probe20 spi1clk=14 sramclk=00000000 mr0=09 mr1=0d mr2=93 mr0b=09
epsram: mr0 readback=28 ok
fpsram: sync w=5a6b7c8d r=5a6b7c8d ok
psram: cfg0 ... / psram: cfg1 ...
ghip
Inferno
esp32s3: 8328 KB livres (264 KB DRAM + 8064 KB PSRAM), 2082 paginas
psram: ok 8 MB mapeados em 0x3C800000
psram: clk core=80 flash=80 psram=40 init=20 mr0=28 mr1=0d mr2=93 mr8=05
$ echo ok
ok
```

Sem PSRAM (`PSRAM=0 ./scripts/runqemu.sh`): as quatro sondas falham,
`psram: falhou sem resposta nos registradores de modo`, 160 KB / 40
paginas, e o shell continua respondendo `ok`.

O QEMU nao modela o IO_MUX, os registradores do SPI0 nem o clock -- por
isso ele *nao* teria pego esse bug; o que ele valida aqui e' a ordem, a
ABI da ROM e o caminho de dados (o `sync` e o teste do cache passam).
Isso corrige o §50.8: o `ssi_psram` do QEMU da Espressif *tambem* modela
o SYNC_WRITE/SYNC_READ (0x8080/0x0000) pela SPI1 -- a linha `sync` sai
`ok` no QEMU, entao ela nao serve para separar QEMU de silicio.

### 51.5 Se ainda falhar no silicio

O log acima e' autossuficiente para decidir entre: (a) clock/atraso
(`probe20` falha, `probe5`/`probe10` passam); (b) pads
(`bootio`/`iomux`); (c) chip/CS (`mr1=00` em tudo, `misc`); (d) escrita
de MR (`readback`); (e) caminho do cache a 40 (a linha de `nbad`).  Cada
caso tem uma acao no §51.3.

### 51.6 Imagem desta rodada

```
kernel.bin   419.840 bytes   sha256 792f1c0e719193bc...8d53fc4c
entry        0x40378004 (segmento IRAM 0x40378000+4)
segmentos:   0 DROM 0x3c400020 (0x100) | 1 RAM 0x3fc89000 (0xfef0)
             2 IROM 0x42000020 (0x51c28) | 3 RAM 0x3fc98ef0 (0x4904)
             4 IRAM 0x40378000 (0x278)
flash 4 MB   sha256 1cdc5cca9ba36755...20be2f4b
ckimage: OK (1 DROM + 1 IROM, congruencia de 64 KB, entry na IRAM,
checksum e sha256 do proprio build)
```

Antes do primeiro mapeamento o init chama
`Cache_Invalidate_DCache_Items(0x3C800000, 8MB/32B)` (0x4004e514, via
`psram_romcall`): garante o D-cache limpo na janela e serve de teste de
fumaca da chamada ROM -- o QEMU da Espressif modela esses registradores
do EXTMEM, entao a chamada roda no QEMU e nao pendura.

O que esperar no console do Sticky:

- **funcionou**: `probe20 ... mr1=0d`, `mr0 readback=28 ok`,
  `sync ... ok`, `psram: ok 8 MB mapeados em 0x3C800000`,
  `esp32s3: 8328 KB livres (264 KB DRAM + 8064 KB PSRAM), 2082 paginas`
  e `psram: clk ... psram=40 init=20`;
- **nao funcionou**: as quatro linhas `probe*`, `psram: failio`,
  `psram: fail1` e `psram: falhou ...` -- e o kernel segue na DRAM
  (160 KB, 40 paginas) com o shell de pe'.  O log dessas linhas e' o que
  decide o proximo round (ver §51.3).

Nada muda no resto do boot: `[YI]`, `drom[3c400020]=abcd5432`,
`version="inferno-esp32s3"` e `$ echo ok` continuam iguais.

## 52. Round 55: o root FS completo no DROM

> **Substituido pelo §67**: o FS nao mora mais no DROM (o teto de 4 paginas
> de MMU = 262.144 B); ele esta' na particao `rootfs' (12 MB) e o kernel a
> le' pela janela de 0x3D000000.  O texto abaixo fica como historico: o
> caminho do DROM foi removido do kernel; o fallback agora e' o FS de
> console na DRAM (inalterado desde o §48).

Duas imagens do mesmo FS convivem no kernel, e o boot escolhe uma:

| arquivo | origem | secao | tamanho |
|---|---|---|---|
| `rootfs-full.c` | `rootimg/` (92 arquivos, 106 qids) | `.dromro` (DROM 0x3C400020) | 209.865 B |
| `rootfs-console.c` | `rootimg-console/` (7 arquivos, 10 qids) | `.iromdata` (DRAM) | 19.602 B |

O FS completo **nao** e' copiado para a RAM: o `devroot` le' os bytes
direto do DROM, byte a byte (`rootread` -> `memmove`), que e' o mesmo
tipo de acesso que o `drom: version="inferno-esp32s3"` ja' provava no
silicio (§50).

### 52.1 Como a escolha e' feita (sem tocar no devroot.c)

`os/port/devroot.c` declara `rootdata[]`/`roottab[]`/`rootmaxq` e
**escreve** nelas (`rootattach` ajusta `roottab[i].length` e
`rootdata[i].size`), entao as tabelas ativas tem que ser gravaveis.  O
`os/esp32s3/rootsel.c` define as tres com o tamanho da maior imagem
(`MAXQ`, vindo dos `.h` gerados) e no boot copia a tabela escolhida --
o `devroot.c` ficou **identico ao original do tree** (o print de
`rootgen` que existia foi removido; `git diff os/port/devroot.c` vazio).

A escolha nao e' um flag de build: `hostbuild/mkroot.py --hdr` grava, na
mesma secao dos dados, um cabecalho de 4 palavras

```
<p>hdr[4] = { magic 'RFS1', nqid, nbytes, soma }
```

e o `rootfsinit()` (chamado no `main()` logo depois do teste do DROM):

0. **confere a tabela da MMU do cache** (0x600C5000) para as paginas que
   o FS ocupa: entrada valida (bit 14 = 0), tipo flash (bit 15 = 0) e
   numeros de pagina consecutivos.  E' o unico ponto desta rodada que o
   QEMU nao garante pelo silicio: a imagem antiga tinha 1 pagina de DROM
   (0x100 B) e agora sao 4 -- se o bootloader mapeasse so' a primeira,
   ler os 210 KB daria fault dentro do boot.  Custam 4 leituras e o
   fallback de console fica garantido (-7 pagina invalida, -8 PSRAM,
   -9 paginas fora de ordem);
1. le' o cabecalho e confere magic/nqid/nbytes;
2. percorre os `nqid` `Rootdata`, e para cada arquivo confere que
   `ptr`/`ptr+len` caem dentro de `[_dromro_start,_dromro_end]` e soma
   os bytes com `s = s*31 + b` (o mesmo acumulador do mkroot.py);
3. exige `total == nbytes` e `soma == hdr[3]`.

As duas ultimas checagens sao o ponto: elas varrem **todos** os 209 KB
pelo mesmo caminho de leitura que o devroot vai usar depois -- se o DROM
nao estiver mapeado como esperado (outro layout de imagem, outro
bootloader, outro entry da MMU), a soma nao fecha e o FS de console
entra sozinho com um motivo no console.

Detalhe que custou uma rodada: o linker **nao** poe os dados na ordem do
arquivo gerado (hoje `fullhdr` vem primeiro e os arrays de bytes em
ordem inversa), entao nada de assumir `end = start + nbytes`; a
validacao e' por ponteiro + total + soma.

### 52.2 Ligador, tamanhos e a MMU

```
.rodata : ALIGN(16)          DROM 0x3C400020
{
    KEEP(*(.app_desc))       0x100 bytes, exigencia do bootloader
    . = ALIGN(16);
    _dromro_start = .;
    *(.dromro)               root FS completo
    _dromro_end = .;
}
```

Segmento DROM desta imagem: `0x334DC` (210.140 B) em 0x3C400020 ->
entradas **64..67** da MMU do cache.  O IROM (`0x51FA4`, 6 paginas) usa
0..5 e a PSRAM 128..255: continuam disjuntos, como no §50.6.

Imagem inteira: **638.080 B** (5 segmentos) numa particao `factory` de
1 MB = 61%.  Sobra ~400 KB antes de precisar da particao de 2 MB.

### 52.3 Fallback validado

`PSRAM=0` nao muda nada do FS (o DROM nao depende da PSRAM): o console
mostra `rootfs: completo do DROM (...)` e o shell responde `echo ok`.
Para forcar o fallback, basta compilar o `rootfs-full.c` com um magic
diferente (ou apagar a `.dromro` do linker).  Testado ponta a ponta com
um `return -1` temporario no `fullcheck()`: sai
`rootfs: console na DRAM (10 qids); FS do DROM recusado: -1`, o shell
sobe e `echo ok` responde.

### 52.4 Como regenerar

```
cd inferno-os/os/esp32s3
make rootfs          # roda o mkroot.py nos dois diretorios
make image INITMOD=/dis/wm/wm.dis
```

O alvo `rootfs` esta' no Makefile e o `rootsel.o` depende dos dois `.h`
(que carregam o numero de qids), entao trocar o conteudo de `rootimg/`
basta: `make rootfs && make image`.

## 53. Round 56: o wm sobe (o GC, o %q, as fontes)

Com o FS completo no DROM o `wm` finalmente carrega tudo do disco
embutido (`wmclient`, `wmlib`, `wmsrv`, `titlebar`, `winplace`,
`string`) e desenha.  Tres bugs de port apareceram no caminho; dois
eram a causa de crashes "misteriosos" de rounds anteriores.

### 53.1 O crash do `spawn command` era o GC varrendo o pool errado

`poolsizeinit()` fazia `heapmem = mainmem`.  Todo port do Inferno cria
**tres** pools (`os/port/alloc.c`: main/heap/image), e o GC do Dis
(`libinterp/gc.c:rungc`) percorre `heapmem` tratando **todo** bloco como
`Heap` (com `Type*` em +8) e chamando `t->free(h, 1)` nos da cor do
sweep.  Com `heapmem == mainmem` ele varria tambem as pilhas do Dis,
`Prog`, `Chan` e nomes do kernel -- cujo conteudo nao e' um `Heap`.

O dump de registradores do handler de excecao (agora completo, a0..a15)
pegou o caso:

```
!20 000000ff 000000ff 420441aa
regs: ... a9(?)  -> t=3c85db08  t->ref=0 t->free=ff t->mark=0 t->size=3c84xxxx
      h=3c85dae0  h->color=0 h->ref=420031d0 (endereco de codigo!) ...
```

`t->free = 0xff` -> `callx0` para 0xff -> `EXCCAUSE 20`.  Do
`components/xtensa/include/xtensa/corebits.h`:

```
#define EXCCAUSE_INSTR_PROHIBITED  20  /* Cache Attribute does not allow Instruction Fetch */
```

ou seja: **20 nao e' "breakpoint"** (o `trap.c` dizia isso).  O
`h->ref` sendo um endereco de IROM entregou o diagnostico: o bloco era
uma pilha, nao um Heap.

Correcao: `poolsize(heapmem, nb, 0)` com pool proprio (main 0, heap 1,
image 2), como em todos os outros ports.  **Excecao**: sem PSRAM
(~148 KB de DRAM) separar os pools estoura a memoria ("no free Blocks",
cada pool guarda os seus chunks e nao ha compactacao entre pools), entao
nesse modo continua um pool so' -- e o preco e' o GC poder varrer
alocacoes do kernel, que so' aparece com draw/wm (e sem PSRAM nao ha
memoria para o wm).

Isso explica o §43/44: o crash no `spawn command` era o GC rodando
durante as alocacoes do spawn, nao o spawn.

### 53.2 `%q` do print: o cliente nunca mapeava

`wmclient.b:Window.onscreen` manda

```limbo
w.wmctl(sys->sprint("!reshape . -1 %s %q", r2s(w.r), how));
```

O kernel nunca chamou `quotefmtinstall()` (o emu chama em
`emu/port/main.c`), entao `%q` nao existia e saia literal:

```
wm: req id=0 n=29 !reshape . -1 0 0 884 254 %q%
wm: handlerequest erro: unkown placement method
```

O `wm` recusava o pedido e a janela do cliente ficava sem mapear (era o
"o wm nao desenha" dos rounds anteriores).  Uma linha no `main()`:

```c
printinit();
quotefmtinstall();
```

e o pedido passa: `!reshape . -1 0 0 1182 47 place`.

### 53.3 Fontes e icones que faltavam no FS

- `/fonts/pelm/unicode.8.font` (a fonte default do Tk, `libtk/utils.c`)
  + `latin1.8` + `latineur.8`: 8 KB no total.  Sem ela o Tk cai em
  `font_open(d, "*default*")`, e o resolvedor de `*default*`
  (`libdraw/subfontcache.c`/`subfontname.c`) esta' **fora** do build
  deste port (`Makefile: filter-out`), entao o fallback devolve um Font
  com `ncache = 0` e o `cachechars` estoura:
  `l8ui a3, a11, 0` com `a11 = 0x3E000000` (ponteiro de string bogus),
  `EXCCAUSE 15`.  Com a fonte no lugar, o Tk acha a fonte e o caminho
  nao e' mais usado.
- `/icons/tk/{exit,ok,task,maxf,help}.bit` (o `libtk/parse.c` resolve
  `-bitmap exit.bit` para `/icons/tk/exit.bit`): ~1 KB; sem eles o
  titlebar do wm falhava com "failed to load bitmap".

### 53.4 Console limpo (e o fbdump de volta)

O driver grafico imprimia por frame: `memimagedraw`, `drawclip`,
`memoptdraw`, `drawmesg`, `parsemod`, `newlink`, `linkm`, `readmod`,
`L0A`...  O log de um boot com o wm tinha **194 KB** (1904 linhas de
`memimagedraw`).  Esses traces passaram a usar `tprintf`, que e'
`((void)0)` por padrao e `print` com `-DTRACE`:

```
make image INITMOD=/dis/wm/wm.dis TRACE=1
```

O log do boot com o wm caiu de 194 KB para **~4,5 KB** ate' o desenho
(o dump RLE do framebuffer, quando pedido, acrescenta ~2 KB).  O print
do `rootgen` saiu do `devroot.c` (o arquivo voltou a ser o original).

#### 53.4.1 fbdump em RLE + Ctrl-P

`screen.c:fbdump()` voltou, mas em RLE (o dump em hex era 200 KB de
texto e travava o console):

```
fb: 400x240 chan=GREY8 valores=3 aa=0/96000
FBSTART 400 240
4096x77 4096x77 ... 320xff ...
FBEND
```

- `fb:` resume (numero de valores distintos e quantos pixels ainda estao
  no 0xAA da marca de teste -- `aa=96000/96000` = nada foi desenhado);
- cada token e' `<n>x<hex>`; 96000 bytes viram ~2 KB de texto.

Gatilhos: **Ctrl-P** no console (o `uartpoll` intercepta antes da fila
de teclado, entao funciona com o shell e com o wm, no UART0 e no
USB-Serial/JTAG) e, opcionalmente, um dump automatico N ms apos o boot
(`make image ... FBDUMPMS=20000`).  O automatico vem **desligado**: sem
interrupcao de timer no port (clock.c) o atraso e' um laco
delay()+sched() que come CPU e atrasa o boot (no QEMU, muito).

Conversao para PNG (precisa de Pillow; sem ele grava PGM):

```
./scripts/runqemu.sh out/flash-inferno-wm.bin 40 > /tmp/boot.log  # e tecle Ctrl-P
python3 scripts/fbdump2png.py /tmp/boot.log /tmp/wm.png
```

### 53.5 O que o wm faz hoje

```
wm: ctxt ok
wm: window ok
flush#1..3 ...            (titlebar do wm onscreen)
wm: antes makescreen / allocate ... / allocate ok / draw ok
wm: makescreen ok         (fundo 0x77 + janela About desenhada em wm.b)
wm: antes wmsrv init / wmrsrv init ok
wm: antes file2chan / file2chan ok
wm: spawn command argv=nil
```

O `makescreen` do `wm.b` desenha o fundo cinza (`Background =
16r777777FF` -> 0x77 em GREY8), uma janela branca 320x160 com barra de
titulo preta e o texto "About Inferno" com `/fonts/lucidasans/euro.8`
(esse arquivo ja' estava no FS) -- e' o PNG de `out/fb-wm.png`.

O `argv` default virou `nil` (o upstream e' `wm/toolbar`): o `wm` so'
sobe um cliente se receber um argv.  Com `INITMOD=/dis/wm/wm.dis` o
`disinit` nao passa argv, entao o boot fica estavel.  Sem esse cuidado
o `wm/about` roda, o `wm` **aceita** o `!reshape ... place` (53.2) e
mapeia a janela, mas o desenho dos widgets Tk morre em
`libdraw/font.c:cachechars` com um ponteiro de string 0x3E000000
(EXCCAUSE 15).  E' o proximo bug a atacar -- o `%q` e o GC ja' nao
atrapalham mais.  **Resolvido no §58**: nao era o `String` nem o Tk, e
sim o `L""` (wchar_t de 2 bytes) usado como sentinela de `Rune*`.

## 54. A imagem desta rodada

```
kernel.bin   638.192 bytes   sha256 1dafbe0cdc4799d8...4faa423e84
entry        0x40378004 (segmento IRAM 0x40378000+4)
segmentos:   0 DROM 0x3c400020 (0x334dc) | 1 RAM 0x3fc89000 (0xcb14)
             2 IROM 0x42000020 (0x5201c) | 3 RAM 0x3fc95b14 (0x9a08)
             4 IRAM 0x40378000 (0x278)
flash 4 MB   out/flash-inferno-wm.bin
             sha256 6abb09d5f4002a26...ea83b52
ckimage:     OK (1 DROM + 1 IROM, congruencia de 64 KB, entry na IRAM,
             checksum e sha256 do proprio build)
```

O que esperar no console (Sticky, 115200).  Esta imagem foi validada no
QEMU e depois **no Sticky** -- ver §55, que tem o log do silicio e a
comparacao pixel a pixel do framebuffer.  Os pontos que dependiam do
silencio estao listados em 54.1 (todos confirmados):

```
[YI]1
P
psram: ... probe20 ... mr1=0d ... sync ... ok
psram: ok 8 MB mapeados em 0x3C800000
2
3
4
AXB5
6

Inferno
esp32s3: 8316 KB livres (252 KB DRAM + 8064 KB PSRAM), 2079 paginas
psram: ok 8 MB mapeados em 0x3C800000
psram: clk core=80 flash=80 psram=40 init=20 mr0=28 mr1=0d mr2=93 mr8=05
drom[3c400020]=abcd5432 (esperado ABCD5432)
drom: version="inferno-esp32s3" base=3c400020
rootfs: completo do DROM (106 qids, 209865 bytes, soma 8f93c4ba ok)
attachscreen: fb=3c800000 r=[0 0][400 240] chan=38 depth=8 width=100 soft=0
Initial Dis: "/dis/wm/wm.dis"
...
wm: makescreen ok
wm: file2chan ok
wm: spawn command argv=nil
```

Depois disso o console fica livre.  **Ctrl-P** despeja o framebuffer
(vira `out/fb-wm.png` com o script).  Se o console mostrar
`rootfs: console na DRAM (10 qids); FS do DROM recusado: -N`, o FS
completo nao foi lido e o motivo esta' no N (ver 52.1).

Imagens para gravar (o `scripts/flash.sh` usa o primeiro argumento):

```
out/flash-inferno-wm.bin    boot com o wm (esta rodada)
```

Para gerar a imagem de console (fallback):

```
cd inferno-os/os/esp32s3 && make image
cd ../../.. && ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin /tmp/flash-sh.bin
```

### 54.1 O que dependia do silicio (confirmado no §55)

O QEMU da Espressif modela a MMU do cache, a PSRAM octal e o bootloader,
mas nao o timing.  Os pontos abaixo eram as duvidas; **todos foram
confirmados no Sticky** (§55):

1. **4 paginas de DROM mapeadas** (0x100 antes, 0x334dc agora) --
   confirmado: `segment 0 ... size=334dch (210140) map` (§55.1).  O
   `mmucheck()` do 52.1 continua valendo como rede de seguranca: se um
   dia o bootloader mapear menos, sai `FS do DROM recusado: -7` e o FS
   de console assume, em vez de fault no meio do boot.
2. **Tempo do checksum de 210 KB no boot**: a soma roda byte a byte; no
   silicio (core 80 MHz, PSRAM 40) nao houve pausa visivel no log --
   `rootfs: completo ...` sai logo depois de `drom: version=...`.
3. **PSRAM**: o init e' o mesmo do §51 (ja' validado no silicio).
4. **O painel**: o framebuffer e' RAM (400x240 GREY8) e
   `flushmemscreen` e' no-op -- o PNG do Ctrl-P mostra o que o wm
   desenhou, nao o que o painel e-ink mostra (driver dele ainda nao
   existe, ver §27).

### 54.2 Arquivos desta rodada

- `hostbuild/mkroot.py`: `--prefix`, `--section`, `--hdr`, `.h` com o
  numero de qids, soma dos dados.
- `os/esp32s3/rootsel.c` (novo): tabelas ativas, escolha e validacao.
- `os/esp32s3/rootfs-console.c`/`rootfs-full.c` (+ `.h`, gerados).
- `os/esp32s3/linker.ld`: `.dromro` dentro do `.rodata` (DROM) e
  `_dromro_start/_dromro_end`.
- `os/esp32s3/Makefile`: alvos `rootfs`, objetos novos, `FBDUMPMS`.
- `os/esp32s3/main.c`: `rootfsinit()`, `quotefmtinstall()`, pools
  separados, kproc opcional do fbdump.
- `os/esp32s3/screen.c`: `fbdump` em RLE; `os/esp32s3/uart.c`: Ctrl-P;
  `os/esp32s3/trap.S`/`trap.c`: dump a0..a15 e o texto certo do cause 20.
- `scripts/fbdump2png.py` (novo).
- `appl/wm/wm.b`: argv opcional (sem cliente no boot), prints de
  join/req; `appl/wm/about.b`: janela pequena (o `inferno.bit` do tree
  e' um banner de 300x207 e o `/dev/sysctl` deste port devolve a tabela
  de conf inteira, o que fazia a janela passar de 1400 px).
- `rootimg/`: `fonts/pelm/{unicode.8.font,latin1.8,latineur.8}`,
  `icons/tk/{exit,ok,task,maxf,help}.bit`, `dis/wm/wm.dis` e
  `dis/wm/about.dis` recompilados com o limbo do host.
- `libinterp/{load,link,readmod,stack}.c`, `libmemdraw/{draw,load}.c`,
  `libmemlayer/draw.c`, `os/port/devdraw.c`: traces por `tprintf`;
  `os/port/devroot.c`: print removido (arquivo original).

## 55. Round 57: a primeira imagem com o wm no Sticky (validacao no silicio)

Gravada `out/flash-inferno-wm.bin`
(sha256 `6abb09d5f4002a26...ea83b52`, app `638.192 B`,
sha256 `1dafbe0cdc4799d8...4faa423e84`) no Sticky com
`./scripts/flash.sh` e log capturado desde o reset
(`./scripts/console.py --reset`, saída em `out/boot-wm-hardware.log`,
427 linhas).  **Passou tudo**, sem nenhuma exceção nem fallback.

### 55.1 O que o log mostra (e por que cada linha importa)

```
I (25) boot: chip revision: v0.2
I (65) esp_image: segment 0: paddr=00010020 vaddr=3c400020 size=334dch (210140) map
I (110) esp_image: segment 1: paddr=00043504 vaddr=3fc89000 size=0cb14h ( 51988) load
I (121) esp_image: segment 2: paddr=00050020 vaddr=42000020 size=5201ch (335900) map
I (182) esp_image: segment 3: paddr=000a2044 vaddr=3fc95b14 size=09a08h ( 39432) load
I (190) esp_image: segment 4: paddr=000aba54 vaddr=40378000 size=00278h (   632) load
I (196) boot: Loaded app from partition at offset 0x10000
```

- `segment 0 ... size=334dch map` em 0x3C400020: o bootloader mapeou o
  segmento DROM **inteiro**, 210.140 B = as 4 paginas de 64 KB
  (entradas 64..67).  Era a unica duvida real para o silicio: a imagem
  anterior tinha 0x100 B (1 pagina) e nada garantia que o mapeamento
  acompanhasse o tamanho.  Acompanha.
- `segment 2 ... size=5201ch map` em 0x42000020: IROM com 6 paginas,
  sem colisao com o DROM (a MMU compartilhada I/D do §50.6).
- Os `load` (RAM) e o `entry 0x40378004` (IRAM) como no QEMU.

```
[YI]1                     <- app_desc lido do DROM (1o byte 0x32)
psram: probe20 ... mr1=0d ... mr0 readback=28 ok ... sync ... ok
psram: clk core=80 flash=80 psram=40 init=20 mr0=28 mr1=0d mr2=93 mr8=05
esp32s3: 8316 KB livres (252 KB DRAM + 8064 KB PSRAM), 2079 paginas
psram: ok 8 MB mapeados em 0x3C800000
drom[3c400020]=abcd5432 (esperado ABCD5432)
drom: version="inferno-esp32s3" base=3c400020
rootfs: completo do DROM (106 qids, 209865 bytes, soma 8f93c4ba ok)
attachscreen: fb=3c800000 r=[0 0][400 240] chan=38 depth=8 width=100 soft=0
Initial Dis: "/dis/wm/wm.dis"
wm: makescreen ok
wm: wmsrv init ok
wm: file2chan ok
wm: spawn command argv=nil
fb: 400x240 chan=GREY8 valores=3 aa=0/96000
```

`rootfs: completo do DROM (...)` e' a linha mais importante da rodada:
ela so' sai depois de (a) conferir a tabela de MMU, (b) ler e somar os
**209.865 bytes** do FS pelo mesmo caminho byte a byte do devroot e (c)
comparar com a soma do build.  Ou seja: **o root FS completo e' lido do
DROM no silicio**, com o `devroot.c` original.  O `mmucheck()` nao
precisou rejeitar nada (o bootloader mapeia as 4 paginas), mas fica como
rede de seguranca para outra imagem/bootloader.

### 55.2 Framebuffer: identico ao do QEMU, pixel a pixel

O dump RLE do Ctrl-P foi decodificado duas vezes (pelo
`scripts/fbdump2png.py` e por um decode independente) e comparado com o
PNG do QEMU:

```
400x240 GREY8   histograma  0x77:44800  0xff:42166  0x00:9034
96000 bytes  ->  hw == qemu: True   (mesma imagem, byte a byte)
```

`out/fb-hw.png` = `out/fb-wm.png`.  Prova que `makescreen`, o
`Background 16r777777FF` em GREY8, o `Screen.allocate`, o `memoptdraw`
de profundidade 8 e o `flushmemscreen` produzem o mesmo resultado no
silicio (PSRAM a 40 MHz) e no QEMU.  Nenhuma excecao no log inteiro
(`grep -c "excecao|recusado|panic|fault"` = 0) e a placa continuou viva
depois do dump (`vmachine: idle` no fim).

### 55.3 O que isto fecha e o que fica aberto

Fechado no hardware: root FS completo no DROM (4 paginas), selecao +
validacao + fallback, pools separados (main/heap/image), `%q` do print,
fontes default do Tk e icones do titlebar, `wm` carregando as cinco
libs do FS embutido, `makescreen` desenhando, `fbdump`/Ctrl-P.

Aberto (proximo marco): eventos de ponteiro/touch; o painel e-ink real
(`flushmemscreen` e' no-op -- o PNG e' da RAM, ver §27); e o crash do
desenho de widgets Tk com cliente (`cachechars`, §53.5), que hoje so'
nao aparece porque o boot nao sobe cliente nenhum.

#### 55.3.1 Artefatos

```
out/flash-inferno-wm.bin     4 MB, sha256 6abb09d5...  (gravar em 0x0)
out/boot-wm-hardware.log     log cru do Sticky (427 linhas)
out/fb-hw.png                framebuffer do hardware (== out/fb-wm.png)
out/boot-wm.log              log do QEMU da mesma imagem
```

## 56. Round 58: o painel e-ink (SSD1677) -- driver e a imagem no vidro

Ate' aqui o `wm` desenhava num framebuffer GREY8 400x240 na PSRAM e o
`flushmemscreen()` era no-op: a imagem existia so' na RAM (§55).  Este
round identifica o painel, escreve o driver no kernel e prepara a
primeira imagem no vidro, com o Inferno rodando.

### 56.1 Qual e' o painel: SSD1677, nao SSD168x/UC81xx

O Sticky tem um painel de **3,97", 800x480, 4 niveis de cinza**, ligado
por SPI.  O controlador **nao** e' um SSD168x/UC8179 generico: e' o
**SSD1677**, com um vidro cujos ajustes (gate scan, waveform, booster)
sao proprios.  Tres fontes independentes concordam:

1. **Seeed, Hardware Overview** -- 800x480, 4 niveis, e os pinos:
   SCK GPIO13, SDI/MOSI GPIO14, CS GPIO15, DC GPIO16, RST GPIO17,
   BUSY GPIO18, EN GPIO47; o SD divide o mesmo SPI (CS GPIO8, EN GPIO10).
   <https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/>
2. **Driver MicroPython do Sticky** (carlosperate/micropython-reterminal-sticky):
   `lib/drivers/display/ssd1677/ssd1677.py`, com os ajustes do vidro em
   `reterminal_sticky._GLASS` e os bytes exatos do init/waveform em
   `tests/common/panel_log.py` (comentario: "the bytes ... read from its
   SPI writes ... to the real panel on the unit").
   <https://github.com/carlosperate/micropython-reterminal-sticky>
3. **ESPHome, PR do gray4 para o Sticky** (`epaper_spi_ssd1677_gray4.cpp`):
   mesma sequencia de 4 tons (0x1A=67 00, 0x22=D7, 0x20) e o mesmo
   mapeamento dos dois planos (0x24 = bit alto do nivel, 0x26 = bit
   baixo, dados invertidos em relacao ao mono).
   <https://github.com/esphome/esphome/pull/19213>

Duas unidades de hardware circulam: a maioria com **SSD1677** e algumas
com **SSD2677** (que nao tem pino SDO e responde no SDA).  O driver do
MicroPython so' suporta o SSD1677; o probe deste port tambem aborta no
SSD2677 em vez de arriscar uma sequencia errada.

Pinos usados (todos no IO_MUX como funcao 1 = GPIO):

| sinal | GPIO | direcao | observacao |
|---|---|---|---|
| SCK | 13 | out | compartilhado com o cartao SD |
| MOSI/SDA | 14 | out/in | entrada so' durante o probe de REV |
| CS | 15 | out | alto fora da transferencia |
| DC | 16 | out | 0 = comando, 1 = dados |
| RST | 17 | out | reset ativo baixo |
| BUSY | 18 | in | 1 = ocupado (pull-up interno) |
| EPD_EN | 47 | out | trilho do painel (1 = ligado) |
| SD_EN | 10 | out | **precisa de 1**: sem o SD alimentado o painel nao mostra |
| SD_CS | 8 | out | **precisa de 1** (desseleciona o cartao no barramento) |

O detalhe do SD_EN/SD_CS nao esta' no datasheet: e' do `board_init.c` do
MicroPython ("The panel never shows an image unless the SD card on its
bus is powered and deselected").  Sem isso o painel fica mudo mesmo com
todo o resto certo.

### 56.2 O driver (`os/esp32s3/epd.c`)

**SPI por bit-bang.**  O kernel ainda nao tem driver SPI nem interrupcoes;
96 KB de imagem (duas passadas de 48000 B) a alguns MHz custam poucas
centenas de ms, ao lado do waveform de ~1,2 s.  O barramento e' modo 0
(MOSI muda com SCK baixo), com CS baixo durante comando+dados e alto no
resto -- o cartao SD escuta o mesmo barramento.  Os registradores sao os
do S3: GPIO em 0x60004000 (pinos 32..48 no banco `out1`/`enable1`) e
IO_MUX em 0x60009000 + 4 + 4*pino, com MCU_SEL=1 para GPIO.

**Init** (bytes do `panel_log.py`, conferidos no silicio pelo driver
MicroPython):

```
RST 0 (20 ms) -> RST 1 (10 ms)
0x12                SW reset; espera BUSY
0x18 80             sensor de temperatura interno
0x0C AE C7 C3 C0 80 booster
0x01 DF 01 02       driver output: 479 gates + gate scan 2
0x3C 80             border do init
0x11 01             data entry: X sobe, Y desce (os gates vem de baixo)
0x44 00 00 1F 03    X window 0..799
0x45 DF 01 00 00    Y window 479..0
0x4E 00 00 / 0x4F DF 01   contadores no canto
0x46 F7 / 0x47 F7   FILL_OLD / FILL_NEW (branco); espera BUSY
```

**Refresh de 4 tons** (o mesmo para toda imagem; nao ha partial ainda):

```
0x3C 00             border do waveform grey
0x24 <48000 B>      plano "novo" (bit alto do nivel)
0x26 <48000 B>      plano "velho" (bit baixo do nivel)
0x21 00             UPDATE_1
0x1A 67 00          forca a temperatura do OTP (seleciona o waveform grey)
0x22 D7             UPDATE_2: clock+analog, grey, desliga no fim
0x20                ACTIVATE; espera BUSY (~1,2 s)
```

O SSD1677 **exige um reset antes de cada waveform grey**: numa unidade, o
segundo refresh grey sem reset trocou os dois cinzas do meio (nota do
driver MicroPython).  Por isso cada `epdrefresh()` comeca com
`RST + 0x12 + init`; o custo e' pequeno perto do waveform.

**Os 4 tons nao sao um buffer 2bpp empacotado**: sao duas RAM planes de
1 bpp.  O nivel de cada pixel (0 preto .. 3 branco) vira um par de bits:

| nivel | GREY8 | 0x24 | 0x26 |
|---|---|---|---|
| 0 preto | 00..3f | 1 | 1 |
| 1 cinza escuro | 40..7f | 1 | 0 |
| 2 cinza claro | 80..bf | 0 | 1 |
| 3 branco | c0..ff | 0 | 0 |

O framebuffer do Inferno e' 400x240; cada pixel vira 2x2 no painel e o
nivel e' `v>>6` (quantizacao uniforme).  O fundo do wm (0x77) cai no
nivel 1, o texto preto no 0 e o branco no 3.  O bit 7 de cada byte e' o
pixel da esquerda (MONO_HLSB), como no `framebuf` do MicroPython; a
conversao foi conferida contra a funcao `planes()` dos testes deles.

**Quando atualizar.**  O `flushmemscreen()` so' incrementa uma geracao
e acorda o kproc do painel por rendezvous (`sleep`/`wakeup`); parado, o
kproc nao consome CPU.  Ao acordar, ele espera ~300 ms sem desenho novo
(150 voltas de `delay(2)` com `sched()`) e manda uma imagem so'.  Sem
isso, cada draw do wm dispararia um refresh de 1,2 s e a imagem sairia
no meio do desenho.

A primeira versao no silicio usava polling de 20 ms mesmo sem nada para
enviar.  O wm desenha o About em muitos draws; com fatias de 20 ms, cada
acordada do draw atrasava e o `wm: draw ok` so' saia depois de dezenas de
segundos (a captura de 35 s terminou antes).  No QEMU isso nao aparecia
porque a maquina e' muito mais rapida.  A versao final usa o rendezvous e
`delay(2)`; e' o mesmo padrao do kproc do uart.

Duas economias:

- **marca 0xAA**: o `attachscreen` pinta o framebuffer com 0xAA; o wm faz
  um `drawflush` antes de desenhar e o painel gastaria um refresh para
  mostrar so' o cinza da marca.  O primeiro refresh e' adiado enquanto o
  framebuffer for todo 0xAA.
- **hash do framebuffer**: se o conteudo e' identico ao do ultimo
  refresh, nada e' enviado (o wm chama `drawflush` mais de uma vez).

**Fallback.**  O probe le o REV (0x70) e o nivel ocioso do BUSY.  Se o
REV for 0x07 (SSD2677), ou 0x00/0xFF com BUSY ocioso em 1 (sem
resposta/SSD2677), ou se o BUSY estourar no init, o driver imprime o
motivo, deixa `epdok=0`, nao cria o kproc e o boot segue: shell, wm e
PSRAM nao dependem do painel.

### 56.3 Validacao no QEMU (compila, boota, converte)

`make image INITMOD=/dis/wm/wm.dis` passa o `ckimage.py` (entry
0x40378004 na IRAM, DROM/IROM/PSRAM como antes).  No QEMU o QEMU nao
modela o painel, mas modela os registradores o suficiente para o probe
ler 0x00/BUSY 0 e o driver seguir; o log (out/boot-epd-qemu.log):

```
epd: pinos sck=13 mosi=14 cs=15 dc=16 rst=17 busy=18 en=47 sd_en=10 sd_cs=8
epd: probe REV(0x70)=00 busy_idle=0
epd: SSD1677 800x480 4 tons, init ok
...
epd: framebuffer ainda e' a marca 0xAA (nada desenhado); refresh adiado
...
epd: refresh#1 fb=400x240 -> 800x480 niveis=36136/179200/0/168664 hi=3858ec0d lo=8e93c8ed
epd: refresh#1 ok
epd: framebuffer identico ao ultimo refresh; nada a enviar
```

A prova de que os bytes estao certos e' independente do kernel:

```
$ python3 scripts/fbdump2png.py out/boot-wm-hardware.log /tmp/fb.pgm --planes
epd: 800x480 niveis=36136/179200/0/168664 hi=3858ec0d lo=8e93c8ed
```

`out/boot-wm-hardware.log` e' o dump do **silicio** do §55.  O
`--planes` (novo no `fbdump2png.py`) faz a mesma conta do `epd.c` a
partir do PGM e da' exatamente o histograma e os dois FNV-1a que o
QEMU imprimiu: a imagem que o painel recebe e' a mesma do §55, byte a
byte.  (O `fb-hw.png` do §55 ja' era identico ao do QEMU; agora o
caminho ate' os planos 1bpp tambem esta' fechado.)

O fallback foi testado forcando o probe a devolver 0x07: o log diz
`controlador SSD2677 (sem driver) ou painel sem resposta; segue sem
e-ink`, nenhum kproc e' criado e o wm chega a `makescreen ok` e
`spawn command` normalmente.

### 56.4 Validacao no silicio

A primeira imagem (`out/flash-inferno-epd.bin`, sha256 `d3b16638...b5ca`,
app `06ba9696...e0e5`, entry 0x40378004) foi gravada no Sticky pelo
agente pai.  O probe respondeu no silicio:

```
epd: pinos sck=13 mosi=14 cs=15 dc=16 rst=17 busy=18 en=47 sd_en=10 sd_cs=8
epd: probe REV(0x70)=ff busy_idle=0
epd: SSD1677 800x480 4 tons, init ok
```

`REV=0xff` (ninguem dirige o SDA no SSD1677) e `busy_idle=0` sao
exatamente o esperado para o SSD1677; `0x07` seria o SSD2677.  O
`init ok` prova que o SW reset, o booster, o driver output, as janelas e
os dois FILL terminaram com o BUSY voltando a 0 -- ou seja, o painel
esta' vivo e aceitando comandos.

O refresh saiu no log do silicio com os **mesmos hashes** calculados
independentemente a partir do dump do §55:

```
epd: refresh#1 fb=400x240 -> 800x480 niveis=36136/179200/0/168664 hi=3858ec0d lo=8e93c8ed
epd: refresh#1 ok
```

Ou seja: os 96.000 bytes que chegaram ao SSD1677 (duas passadas de
48.000 B) sao exatamente os planos da imagem validada no §55 -- nao ha'
duvida de conversao, ordem de linhas ou empacotamento.

**A imagem apareceu no painel fisico**, e o usuario mandou foto:
`out/panel-photo.jpg`.  O que se ve' no vidro: a janela "About Inferno"
inteira, titlebar escura com "About Inferno" em branco, corpo branco
com as cinco linhas em preto ("Inferno OS no ESP32-S3", "Seeed
reTerminal Sticky", "2 bpp - 800x480", "Dis - Limbo - 9P", "shell no
UART: ok"), fundo do wm em cinza-medio (0x77 -> nivel 1).  Texto
legivel, **sem faixas, sem ghosting visivel, sem cortes**.  O marco
esta' fechado visualmente e por hash.

O unico ajuste foi de tempo: o primeiro log de 35 s parou em
`wm: allocate ok` + `vmachine: idle`, antes de `wm: draw ok`, porque o
kproc do epd fazia polling de 20 ms mesmo sem nada para enviar e
atrasava cada acordada do desenho (56.2).  No QEMU a diferenca entre as
duas versoes (relogio de parede, mesma imagem):

```
1a versao: allocate ok 0,71 s  draw ok 1,29 s  refresh#1 2,53 s
epd2:      allocate ok 0,60 s  draw ok 0,69 s  refresh#1 1,86 s
```

No silicio (80 MHz) o efeito era de dezenas de segundos.

**A epd2 foi gravada no Sticky e validada no silicio** (log de 132
linhas em `out/boot-epd-hardware.log`, 90 s desde o reset; o segmento
IROM de 0x5295c no log do bootloader identifica a build):

```
epd: probe REV(0x70)=ff busy_idle=0
epd: SSD1677 800x480 4 tons, init ok
...
wm: draw ok
epd: refresh#1 fb=400x240 -> 800x480 niveis=36136/179200/0/168664 hi=3858ec0d lo=8e93c8ed
epd: refresh#1 ok
```

`wm: draw ok` voltou a sair na captura, os hashes sao **identicos** aos
da epd1 e aos do decoder independente, e o usuario confirmou o vidro de
novo (mesma foto).  Nenhuma excecao/panic/timeout no log inteiro.  A
versao final do repo e' `out/flash-inferno-epd2.bin` (sha256
`82ad9db0...8cf9`, app `6368be12...d263`, entry 0x40378004).

### 56.5 O que fica aberto

- **SSD2677**: se a unidade for essa, o probe aborta.  O proximo passo e'
  achar a sequencia dele (o driver MicroPython ainda nao a tem; a Seeed
  pode ter um driver no demo ESP-IDF) ou trocar de unidade.
- **Partial refresh / mono**: o waveform grey nao tem partial; para
  cursor, digitacao e animacao o caminho e' um refresh mono 1bpp
  (0x22=0xFC) com janela, aceitando que ele apaga os cinzas ate' o
  proximo full.  Nao e' necessario para a primeira imagem.
- **Desligar o painel** depois do refresh (`0x22=0x03` + `0x20`) e o
  `EPD_EN` em repouso: consumo.  O `D7` ja' desliga a alta tensao, mas o
  trilho e o controlador continuam alimentados.
- **Orientacao/rotacao** e **touch** (GT911 em I2C0, GPIO2/3, INT 21,
  RST 41, EN 42) continuam fora deste round.
- **Custo do refresh**: ~1,2 s de waveform + o bit-bang.  O console fica
  mudo nesse trecho (sem timer/interrupcao no port); se incomodar, o
  caminho e' quebrar o envio em fatias com `sched()` entre elas.

### 56.6 Artefatos

```
inferno-os/os/esp32s3/epd.c        driver (novo)
inferno-os/os/esp32s3/screen.c     flushmemscreen marca dirty; screenfb()
inferno-os/os/esp32s3/main.c       epdinit() + kproc "epd" no kdemoproc
inferno-os/os/esp32s3/Makefile     epd.o
scripts/fbdump2png.py              --planes (histograma + FNV dos 2 planos)
out/flash-inferno-epd.bin          4 MB, sha256 d3b16638...b5ca (1a no silicio)
out/flash-inferno-epd2.bin         4 MB, sha256 82ad9db0...8cf9 (rendezvous)
out/boot-epd-qemu.log              boot do QEMU da 1a versao
out/boot-epd-qemu2.log             boot do QEMU da versao final
out/boot-epd-hardware.log          log do silicio da epd2 (132 linhas, ate' refresh#1 ok)
out/panel-photo.jpg                foto do painel com o About Inferno
```

## 57. Round 59: touch GT911 (I2C por bit-bang) e o wm reagindo

Ate' aqui o `wm` desenhava e o painel mostrava a imagem (§55/§56), mas o
ponteiro nao existia: o `#m` estava montado em `/dev` e o `wm` ja' abre
`/dev/pointer` no `startinput` do Wmlib -- so' que ninguem injetava
nada.  Este round liga o touch capacitivo do Sticky (GT911) nesse
caminho: tocar no painel gera um evento no device de ponteiro e o `wm`
desenha uma marca no ponto tocado.

O driver e' novo (`os/esp32s3/touch.c`), o init roda no `kdemoproc`
antes do `disinit` e o polling fica num kproc proprio, no mesmo padrao
do uart e do epd.

### 57.1 Hardware: pinos e endereco

O GT911 esta' num I2C **proprio**, nos GPIOs 2/3 -- e nao no barramento
dos sensores (GPIO0/1, SHT40/IMU/RTC/gauge).  A Seeed publica a tabela
do modulo de display na "Hardware Overview":

| sinal | GPIO | observacao |
|---|---|---|
| SCL | 2 | I2C do touch (o "I2C0" do SoC, mas aqui e' bit-bang) |
| SDA | 3 | idem |
| INT | 21 | escolhe o endereco no reset; depois vira saida do chip |
| RST | 41 | reset ativo baixo |
| EN | 42 | trilho do touch, **ativo alto** |

Tres fontes independentes concordam com esses pinos: a
[Hardware Overview](https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/)
da Seeed, o driver MicroPython do Sticky (que usa o painel pelo mesmo
barramento SPI) e o board manifest do solar_os
(`boards/manifests/seeed_reterminal_sticky.toml`), que ainda liga
`GPIO_NUM_42` em 1 no `SOLAR_OS_BOARD_BOOT_OUTPUTS` -- a prova de que o
EN e' ativo alto.  O mesmo manifest declara o device do touch com
`addr = 0x5d`, `alt_addr = 0x14`, `rotation = 2` e `swap_xy = 1`; esses
dois ultimos sao a chave do mapeamento (§57.5).

O endereco I2C e' **0x5D** com o INT em nivel baixo durante o reset e
**0x14** com o INT alto: o chip amostra o pino quando o RST sobe.  O
product ID fica em **0x8140** e deve ser a string `"911"`
(bytes `39 31 31 00`).

### 57.2 Bit-bang de I2C

O kernel ainda nao tem driver de I2C (nem interrupcoes), e o GT911
aceita de 0 ate' 400 kHz.  O caminho mais curto e' o mesmo do painel:
bit-bang nos GPIOs, com os registradores do S3 (GPIO em 0x60004000,
IO_MUX em 0x60009000 + 4 + 4*pino, `MCU_SEL=1`).

O barramento e' **dreno aberto**, e o S3 nao tem esse modo no pad: ele e'
emulado desligando a saida (`GPIO_ENABLE=0`) para *soltar* a linha (o
pull-up interno leva a 1) e ligando a saida com o latch em 0 para
*puxar* a 0.  A ordem importa: no caminho para 0, o latch vai a 0
**antes** de ligar a saida, senao um escravo que esteja segurando o SDA
no ACK (ou o SCL no clock stretching) levaria um pulso alto contra a sua
saida.

Cada flanco custa `microdelay(3)` (~3 us a 80 MHz) -- ~160 kHz.  O
`microdelay` e' um laco ocupado de 20 iteracoes por unidade (clock.c),
entao um ciclo de leitura de status+ponto (~70 bits) custa ~0,5 ms e o
polling de 20 ms gasta ~2,5% de CPU.  O driver ainda espera o SCL subir
de verdade (clock stretching, ate' 200 us) e tem recuperacao de
barramento: se o SDA ficar preso em 0, nove pulsos de clock o liberam e
um STOP deixa o barramento ocioso.

### 57.3 Probe: EN, reset com INT e o product ID

A sequencia e' a do driver de referencia do solar_os
(`src/drivers/gt911.c`), que por sua vez segue o datasheet:

```
EN 42 = 1                  espera 50 ms (trilho sobe)
INT = nivel do endereco    (0 -> 0x5D, 1 -> 0x14)
RST 41 = 0                 10 ms
RST 41 = 1                 60 ms   (firmware sobe e trava o endereco)
INT vira entrada           +50 ms  (agora e' a saida de interrupcao)
le 0x8140 (4 bytes)        "911" = GT911
```

O init tenta, nesta ordem:

1. INT baixo -> 0x5D, a ~160 kHz (o caso normal desta placa);
2. INT alto -> 0x14, a ~160 kHz;
3. repete 1 e 2 a ~40 kHz (`I2CDELAY_SLOW=12`): se o pull-up do painel
   for fraco ou a fiação longa, a primeira passada perde o ACK;
4. repete com o INT **solto** (entrada com pull-up): vale o strapping
   da placa, como no exemplo da Seeed para o E1003.

Cada reset custa ~180 ms; numa unidade boa so' a tentativa 1 roda.  Se
nenhuma der ACK, o driver imprime o motivo, deixa `touchok=0`, **nao
cria o kproc** e o boot segue (shell/wm/e-ink/PSRAM como antes).  O
QEMU nao emula o GT911: la' o log mostra as tres passadas falhando e
nada mais (§57.7).

Depois do ACK o driver ainda le' `0x8048` (xmax/ymax do config, 2 bytes
cada, little-endian) para saber o espaco de coordenadas cru e limpa um
report pendente escrevendo 0 em `0x814E`.

### 57.4 Leitura e injecao no device de ponteiro

O GT911 usa duas RAM planes como o painel, mas o que interessa aqui e'
outro banco de registradores:

| registrador | conteudo |
|---|---|
| 0x814E | status: bit 7 = buffer pronto, bits 3:0 = numero de pontos |
| 0x814F | ponto 0: id (1 B), xl, xh, yl, yh, size (2 B), reservado |
| 0x8150 | x low do ponto 0 (por isso "0x8150+" nos rascunhos) |

O polling (a cada ~20 ms) le' o status; se o bit 7 estiver ligado,
le' os 8 bytes do ponto 0, **escreve 0 no status** (senao o chip nao
gera o proximo report) e injeta.  Um report com **zero pontos** e' o
release: o driver manda `mousetrack(0, ultimo x, ultimo y, 0)`.

A injecao e' a funcao que o `devpointer.c` ja' exporta:

```c
mousetrack(b, x, y, 0);   /* b=1 no toque, 0 no release */
```

Ela atualiza `mouse.Pointer`, acorda o `sleep` do `pointerread` e o
`wm` recebe o evento no formato de sempre, `"m%11d %11d %11d %11lud "`
(49 bytes; o Wmlib le' exatamente `Size` bytes e faz o parse em
`bytes2ptr`).  Nenhuma mudanca no `devpointer.c` foi precisa.

Como o canal do Wmlib e' sem buffer, o `wm` processa um evento por vez;
posicoes intermediarias sao coalescidas no proprio device (o
`mouseconsume` devolve sempre o ultimo `mouse.Pointer`), entao um dedo
rapido nao enche a fila.

### 57.5 Mapeamento: retrato -> paisagem -> 400x240

O sensor do Sticky esta' montado "deitado": o GT911 reporta em
**retrato**, x em 0..479 e y em 0..799, enquanto o painel e' paisagem
800x480.  O driver de referencia do solar_os resolve com
`swap_xy=1` + `rotation=2`, que da' exatamente

```
px = 799 - rawy
py = 479 - rawx
```

(isto e': troca os eixos e gira 180).  O framebuffer do Inferno e'
400x240, entao a tela recebe `px/2, py/2` com clamp em 0..399/0..239.

O driver le' `0x8048` e usa esse mapa quando o ymax > xmax (o caso
retrato); se o registrador disser o contrario, cai na identidade e o
log mostra os dois.  O **primeiro toque** imprime as duas hipoteses
para calibrar no silicio:

```
touch: raw=(r x,r y) max=480x800 ident=...,... swap180=...,... tela=...,... b=1
```

Se a unidade vier com o sensor montado de outro jeito, o numero na tela
diz qual mapa trocar (uma constante em `touchmode`).

### 57.6 O wm: a marca no ponto tocado

O `wm` ja' abria `/dev/pointer` (Wmlib, `startinput "ptr"`) e o laco de
eventos ja' tinha o ramo `p := <-wmctxt.ptr`.  O que faltava era uma
reacao visivel.  O `wm.b` ganhou:

- `Touchdrag: con 1`, `touchdown` e um `drawmark(p: Point)` que pinta um
  quadrado preto 7x7 no ponto (com clamp) e chama
  `img.flush(Draw->Flushnow)` -- e' o flush que acorda o kproc do epd
  (screen.c -> epdmarkdirty);
- no ramo do ponteiro, com o botao 1: `drawmark(p.xy)` e um print
  `wm: touch down x=.. y=..`; no release, `wm: touch up x=.. y=..`.

O `makescreen` (o About desenhado no boot) ficou **igual** ao validado
no §55/§56 -- a marca e' so' retangulo, sem texto.  Desenhar texto
dentro do laco de eventos chegou a ser tentado (mover a janela About
junto com o dedo), mas cada redraw com `Font.open` + `img.text` leva
~1 s no QEMU e o arrasto fica inutilizavel; fica para quando houver um
cliente Tk de verdade (e o bug do `cachechars`, §53.5, resolvido).

O toque tambem deixa rastro: cada evento com botao 1 pinta mais um
quadrado, entao arrastar o dedo desenha uma linha e soltar dispara o
refresh do e-ink uma vez so' (o kproc do epd espera 300 ms de silencio).

### 57.7 Duas armadilhas do port (e as correcoes)

**1. `conf.nproc=8` estourava com o touch.**  O `newproc` aloca do
pool e, quando a tabela enche, dorme em `resrcwait("no procs")` para
sempre -- o `wm` travava no `startinput` (que faz dois `spawn`) e o
boot congelava.  O QEMU mostrou o sintoma exato: `no procs` no log e
`vmachine` parado.  Correcao: `conf.nproc = psramok ? 16 : 8`.  Sem
PSRAM o pool de ~148 KB mal cabe o console e fica em 8 (cada Proc =
`sizeof(Proc)` ~3 KB, quase tudo `errlab[30]`, + KSTACK de 8 KB quando
criado); com os 8 MB de PSRAM, 16 procs custam ~176 KB e cabem.

**2. kproc nao pode `return`.**  O `kproctramp` (l.s) chama a funcao e
termina em `j 1b`: um kproc que retorna **gira para sempre com a CPU**
e o resto do sistema para (o port nao tem interrupcao de timer para
preemptar).  Todos os kprocs deste port loopam para sempre; o do touch
tinha um `return` no caminho de "GT911 parou de responder" e foi
trocado por um laco `delay(100); sched();`.  O kproc de teste do QEMU
(TOUCHTEST) caiu na mesma armadilha antes de ser corrigido -- e foi o
que confundiu a investigacao do wm por varias rodadas.

### 57.8 Validacao no QEMU

`make image INITMOD=/dis/wm/wm.dis` passa o `ckimage.py` (entry
0x40378004 na IRAM, DROM 0x33708, IROM 0x53566).  Sem GT911 o log e':

```
touch: pinos scl=2 sda=3 int=21 rst=41 en=42
touch: barramento ocioso scl=0 sda=0
touch: SCL preso em 0; barramento sem pull-up?
touch: endereco 0x5d sem ACK
touch: endereco 0x14 sem ACK
touch: retentando a I2C a 12 us por flanco
touch: endereco 0x5d sem ACK
touch: endereco 0x14 sem ACK
touch: retentando com o INT solto (strapping)
touch: endereco 0x5d sem ACK
touch: endereco 0x14 sem ACK
touch: GT911 nao respondeu em 0x5D nem 0x14 (nem devagar); segue sem touch
```

(`scl=0 sda=0` e' o QEMU, que nao modela pull-up; no silicio tem que
dar `1 1`.)  Depois disso o boot e' o do §56, byte a byte: `wm: draw
ok`, `wm: makescreen ok` e

```
epd: refresh#1 fb=400x240 -> 800x480 niveis=36136/179200/0/168664 hi=3858ec0d lo=8e93c8ed
```

-- os mesmos hashes do §55/§56, prova de que a imagem do About nao
mudou.

Para testar o caminho **sem** GT911 (o QEMU nao o emula), o main.c tem
um kproc `touchtest` atras de `TOUCHTEST`:

```
make image INITMOD=/dis/wm/wm.dis TOUCHTEST=1 FBDUMPMS=12000
```

Cinco segundos depois do boot ele injeta um arrasto sintetico de
(120,60) a (240,120) e solta.  O log mostra o caminho inteiro:

```
wm: draw ok
wm: touch down x=120 y=60
wm: touch up x=240 y=120
epd: refresh#1 fb=400x240 -> 800x480 niveis=36220/179200/0/168580 hi=2ff1d1ad lo=e83728fd
```

O histograma muda (36220/168580 em vez de 36136/168664) porque os cinco
quadradinhos do arrasto estao no framebuffer: e' o `wm` reagindo ao
evento que veio do device de ponteiro, nao um desenho do kernel.

### 57.9 O que esperar no silicio

A imagem desta rodada e' `out/flash-inferno-touch.bin` (4 MB, sha256
`04c46521...b3610fc8`, app `6ef57ff8...dbd17a5`, entry 0x40378004).  O
root FS embutido mudou (o `wm.dis` novo): o boot deve dizer
`rootfs: completo do DROM (106 qids, 210424 bytes, soma 78bc9b18 ok)` e
`esp32s3: 8312 KB livres (248 KB DRAM + 8064 KB PSRAM)` -- 4 KB de DRAM
a menos que o §56, do codigo/dados do touch.  No console, depois do
`epd: SSD1677 ... init ok`:

```
touch: pinos scl=2 sda=3 int=21 rst=41 en=42
touch: barramento ocioso scl=1 sda=1
touch: GT911 em 0x5d, produto "911" (39 31 31 00)
touch: GT911 0x5d pronto, bruto 480x800, mapa 3
```

O `barramento ocioso scl=1 sda=1` e' o primeiro teste de sanidade (se
vier 0, o pull-up/EN nao esta' como esperado).  Um toque deve imprimir
duas linhas do kernel (`touch: raw=...` e `touch: release x=.. y=..`),
duas do wm (`wm: touch down/up x=.. y=..`) e um `epd: refresh#2 ...`
com hashes diferentes do refresh#1.  Se o toque vier com o eixo
trocado/invertido, o proprio `touch: raw=... swap180=...` diz qual mapa
usar (basta trocar `touchmode`).

Causas provaveis se o probe falhar: (a) EN em nivel errado -- o
`barramento ocioso` sai 0/0; (b) endereco -- as tres passadas cobrem
0x5D/0x14 dirigindo ou nao o INT; (c) barramento marginal -- a passada
lenta de 40 kHz cobre; (d) GT911 diferente/ausente -- o product ID
sai no log.

Para ver a marca sem foto: Ctrl-P no console despeja o framebuffer em
RLE e `python3 scripts/fbdump2png.py <log> out/fb-touch.png` gera o
PNG (o dump cabe em ~2 KB de texto; o Ctrl-P nao chega ao wm).

### 57.9.1 Silicio (round 59b): o probe responde, o toque nao

> **NOTA (correcao, ver o fim desta secao)**: as conclusoes
> intermediarias de "o sensor nao ve' o dedo" e "veredito de hardware"
> foram **RETIRADAS**.  O usuario nao estava tocando a tela nas
> capturas de diagnostico; o "dedo invisivel" era ausencia de dedo.
> Com um dedo de verdade o **touch funciona** (9 toques com
> coordenadas variaveis, wm marcando e e-ink refrescando) e o mapa
> swap180 foi confirmado nos cantos -- ver "TESTE REAL, COM DEDO" e
> "CALIBRACAO DO MAPA" no fim desta secao.

A imagem do §57.9 foi gravada e o probe passou **no silicio**, com o
barramento limpo e o chip no endereco esperado:

```
touch: pinos scl=2 sda=3 int=21 rst=41 en=42
touch: barramento ocioso scl=1 sda=1
touch: GT911 em 0x5d, produto "911" (39 31 31 00)
touch: GT911 0x5d pronto, bruto 480x800, mapa 3
```

Mas **nenhum evento de toque** apareceu em duas capturas (90 s e 100 s,
com o usuario tocando).  Uma build de diagnostico (`TOUCHDIAG=1`)
mostrou:

```
touch: diag status antes do clear=128        (buffer pronto, report pendente)
touch: diag cfg ver=41 max=480x800 npts=5 msw1=35 msw2=00
touch: diag cfg x2y=1 y2y=0 x2x=0 trig=1 touchlvl=80 leavelvl=60 lowpwr=3 refresh=5 xth=0 yth=0
touch: diag cfg chk=2d calc=2d fresh=0 ok
touch: diag init int=0 st=128 cmd=255 esd=0 stat=0
touch: diag wake[init] int=0 st=128
touch: diag wake[init] leitura 0 st=80 int=0
touch: diag wake[init] leitura 1 st=80 int=0
touch: diag wake[init] leitura 2 st=00 int=1
...
touch: diag t=100 int=1 st=00 n=0 p=00 ... (idem ate' o fim)
```

Leitura: o **config de OTP esta' perfeito** (versao 0x41, 480x800,
5 pontos, msw2=0 sem HotKnot/Approach, checksum ok, fresh=0); o INT
ocioso e' 1 (o config usa borda de descida, ativo em nivel baixo); o
chip **acorda** com o wake por INT alto do datasheet e emite os pulsos
de release (st=0x80) que param depois de lidas as 3 leituras.  Depois
disso: st=00 e int=1 para sempre, inclusive com o dedo no painel.

Ou seja: o chip esta' vivo, o I2C e o config estao certos, o motor de
report funciona (release), mas o **front-end analogico nao ve' o dedo**.
As causas possiveis ficaram reduzidas a: (a) sensibilidade/config
(thresholds, low-power, baseline), (b) modo do chip, (c) hardware do
painel/digitizer.

O esquematico confirma o hardware: J4 (FPC 8 vias) leva TP_3V3 nos
pinos 3/6, GND em 7/8, SDA/SCL com 4.7K (R73/R74) e INT/RST com 10K
(R29/R75), todos para TP_3V3; TP_PWR_EN (GPIO42) vai ao EN do
TPS22916C (ativo alto).  Como o I2C funciona, TP_3V3 esta' ligado --
nao e' phantom power.

A build `TOUCHDIAG=1` da' a volta com um roteiro de fases que se
**repete** (cada fase 40 polls, ~1-3 s; ciclo ~15-20 s), com snapshot
de 0x8040/0x8041/0x8044/st/int antes e depois de cada setup:

| fase | o que testa |
|---|---|
| 0 | reset (RST) + poll: controle em Normal mode |
| 1 | reset + config lowpwr=15: Green/low-power |
| 2 | reset + config touchlvl=40/leavelvl=20: sensibilidade |
| 3 | reset + config touchlvl=1/1: sensor/analogico vivo? |
| 4 | reset + ESD 0xAA em 0x8041: handshake de ESD |
| 5 | reset + comando 4 (baseline calibration) |
| 6 | reset + poll: controle final |

Cada config e' escrita como bloco de 186 bytes (0x8047..0x8100) com
checksum recalculado e Config_Fresh=1, e relida; o reset antes de cada
fase recarrega o OTP, entao uma escrita ruim nao contamina a proxima.
Resultados das rodadas seguintes (logs de 36 ciclos):

- **O clear funciona**: todo RELEASE sai com `clear=00` (o status volta a
  0 logo depois de escrever 0 em 0x814E).  O `st=0x81` "preso" era o
  chip **re-armando** o bit7 porque o "toque" fantasma continuava.
- **As escritas de config sobrevivem ao power-cycle**: o boot seguinte
  leu `touchlvl=40 leavelvl=20 lowpwr=15` (o que a rodada anterior
  gravou), nao o original `80/60/3`.  Ou seja, o `Config_Fresh=1` grava
  no chip (flash/OTP); nao da' para "voltar ao OTP" com um reset.  As
  builds de diagnostico passaram a **restaurar o original**
  (`touchdiagrestore`: 80/60/3) e a tirar um snapshot dos 186 bytes para
  cada fase partir do mesmo config.
- **O fantasma e' sempre `00 04 00 04 00 01 00 00`** (id=0, x=4, y=4,
  size=1): 23 amostras, nunca muda, e so' aparece com threshold 1.
  Com 40/20 ou 20/10 nao ha' evento nenhum, nem com o dedo no painel.
  O sinal do dedo esta' **abaixo de 10-20**, muito baixo para um
  capacitivo normal -- sobram config (ganho/canais do chip) ou hardware
  do painel/digitizer.
- O chip tem **26 canais Tx (DRV0-25) e 14 Rx (SENS0-13)** e o config
  carrega os numeros de canais por grupo e os ganhos: `0x8062`
  (All_Driving | Driver_Group_A_number, 5 bits), `0x8063` (B, 5 bits),
  `0x8064` (Sensor_Group_B:4 | Sensor_Group_A:4), `0x8065/66`
  (freq A/B), `0x8067/68` (BitFreq), `0x806B` (DAC gain, bits 2:0,
  0=max) e `0x806C` (PGA gain, bits 2:0).  A build `TOUCHDIAG` faz o
  dump desses registradores e testa ganho DAC/PGA no maximo e
  thresholds mais baixos; se os numeros de canais vierem zerados, o
  proximo passo e' grava-los (26/14) e testar.

**Dump dos canais/ganhos (v5, no silicio)** -- o config do painel e'
coerente e NAO esta' zerado:

```
cfg2 8059..8074: 00 00 00 00 00 17 18 1e 14 86 27 08 33 35 02 08 00 00 01 02 42 1c 00 01 00 0f 00 2a
diag cfg2 drvA=86 drvB=27 sensor=08 freqA=33 freqB=35 bitfreq=02 txg=01 rxg=02 dump=42
```

Decodificando: `0x8062=0x86` = All_Driving + **6 drivers no grupo A**;
`0x8063=0x27` = **7 no grupo B** (13 Tx no total); `0x8064=0x08` =
**8 sensores Rx** (grupo A), ou seja um sensor de 13x8 = 104 nos para
480x800 (espacamento ~60 unidades, plausivel); DAC gain=1 e PGA gain=2
(altos, nao no minimo).  O roteiro tambem testou DAC gain no maximo
(0), PGA 7, PGA 0 e DAC max + PGA 0: **nenhum efeito na deteccao**.

Na epoca isso pareceu "o front-end nao ve' o dedo", mas **depois se
descobriu que o usuario nao estava tocando nas capturas de
diagnostico** (ver o teste real com dedo mais abaixo): os suspects de
software (clear, threshold, low-power, ganho, baseline, ESD, canais)
foram todos descartados um a um, e o que faltava era simplesmente um
dedo de verdade na tela.

Para deixar a unidade como estava, o driver normal passou a restaurar
o config original (touchlvl=80, leavelvl=60, lowpwr=3) no boot quando
os valores estao diferentes -- as escritas de diagnostico gravaram no
chip e ficariam para sempre sem isso.

**Teste de baseline (v6)** -- a hipotese "o dedo estava no painel na
hora do reset e virou baseline": a build fez UM power-cycle no boot,
esperou e so' depois pediu o toque, sem power-cycle no meio.  O log
mostrou baseline limpa (st=00) e nenhum evento em 80/60, 20/10; em 1/1
so' o fantasma (4,4,size=1).  **Depois se descobriu que o usuario nao
estava tocando nas capturas de diagnostico** -- entao o "nenhum
evento" era ausencia de dedo, nao falta de sensibilidade.

**Vitoria no caminho**: os eventos do fantasma injetam `mousetrack` e o
`wm` reage -- `wm: touch down/up` e o refresh do e-ink com hash
diferente (`lo=adb8c341`).  Isso provou cedo no silicio a cadeia
GT911 -> I2C -> status/clear -> `mousetrack` -> `devpointer` -> `wm` ->
framebuffer -> refresh do e-ink.

**Pedido de firmware (v7)**: `fwreq=00 (idle)` no init, na fase 0 e em
todos os resumos -- o chip nao esta' esperando o host mandar
config/main clock/reset/bakref.  Ultimo suspeito de software
eliminado.

**TESTE REAL, COM DEDO (out/boot-touch-real.log)**: 9 toques com
coordenadas VARIANDO, cada um seguido de release, e o `wm` reagindo:

```
touch: raw=(90,267)  swap180=532,389 tela=266,194 b=1
touch: raw=(155,537) swap180=262,324 tela=131,162 b=1
touch: raw=(245,467) swap180=332,234 tela=166,117 b=1
...
wm: touch down x=266 y=194 / touch up x=212 y=192
wm: touch down x=314 y=179 / ...
epd: refresh#1 ... niveis=36724/179200/0/168076 hi=6be96551 lo=92179b29
```

O refresh#1 saiu com hash diferente (`lo=92179b29`), ou seja o marcador
7x7 foi desenhado e chegou ao e-ink.  **Cadeia completa no silicio:
dedo -> GT911 -> touch.c -> mousetrack -> devpointer -> wm -> marcador
-> refresh.**

**Calibracao do mapa (out/boot-touch-cal3.log)**: com NLOG=300 (build
de calibracao) o usuario tocou os cantos:

```
raw=(431,767) -> swap180=(32,48)  -> tela=(16,24)   canto sup. esquerdo (0,0)
raw=(437,19)  -> swap180=(780,42) -> tela=(390,21)  canto sup. direito  (399,0)
```

Os dois caem a 16-24 px dos cantos reais (o dedo nao encostou no
extremo: raw (431,767) em vez de (479,799), (437,19) em vez de
(479,0)) -- precisao de toque, nao erro de mapa.  O **swap180 do
solar_os esta' confirmado**: `px = 799 - rawy`, `py = 479 - rawx`,
depois `/2` para a tela 400x240.

**Estado**: touch fechado no silicio (deteccao, mapeamento, injecao,
wm, e-ink).  A imagem final e' `out/flash-inferno-touch.bin` (sha256
`36bda836...c926eff2`, app `094c0bb9...0d2814f0`, entry 0x40378004),
o mesmo driver com NLOG=12 (log limpo); a build de calibracao
`out/flash-inferno-touch-cal.bin` (NLOG=300) e' so' para calibrar.  O
driver restaura o config original 80/60/3 no boot.

**Nota de calibracao**: `delay(1)` neste port esta' mais perto de
**~3-10 ms** do que de 1 ms (o laco de 20.000 iteracoes com `memw` +
volatile custa ~10-15 ciclos por volta a 80 MHz), e `microdelay(1)` uns
poucos us.  Nada quebrou (o epd e o probe sempre usaram esses numeros
como "unidades" e o hardware tolera), mas o polling do touch sai a
~25-70 ms por ciclo, nao aos 20 ms nominais.  O proximo round pode
recalibrar `delay`/`microdelay` com o CCOMPARE do SYSTIMER -- isso
tambem destrava o `msec` do `devpointer` (hoje 0, o que faz o bit de
duplo clique sair em todo segundo toque).

### 57.10 O que fica aberto

- **Touch no silicio: FECHADO**.  Probe, config, clear, wake, baseline,
  ganhos e `fwreq` verificados; com um dedo de verdade o driver le'
  coordenadas variaveis, o `wm` marca (down/up + marcador 7x7) e o
  e-ink refresca; os cantos confirmam o mapa swap180.  O que fica e'
  calibrar fino (offset/scale) se algum dia aparecer diferenca, e o
  arrasto de janela (precisa de cliente Tk, §53.5).
- **Calibracao fina do mapa**: quando houver um dedo de verdade, o
  `swap180` (config X2Y=1) se confirma com 4 toques nos cantos; o
  driver ja' imprime as duas hipoteses (LE/BE) no log de diagnostico.
- **Arrastar janela**: precisa de um cliente Tk; o About como cliente
  agora sobe e desenha (§58), entao o caminho esta' livre -- falta o
  `wm` tratar o arrasto (hoje so' a marca 7x7).
- **Multi-touch**: o driver normal le' so' o ponto 0; o diagnostico ja'
  le' os 5 (8 bytes por ponto) -- e' so' estender o laco.
- **Interrupcao**: hoje e' polling (10 voltas de `delay(2)` + I2C,
  ~50-70 ms reais); com o INT no GPIO21 da' para acordar o kproc por
  interrupcao quando o port tiver IRQ.
- **Clock real**: `MACHP(0)->ticks` e' 0 (sem timer), entao
  `devpointer` carimba `msec=0` e o bit de duplo clique (1<<8) sai em
  todo segundo toque; nao atrapalha o wm hoje, mas o caminho e' o
  timer do §55.
- **`delay`/`microdelay`**: calibracao ~3-10x fora do nominal (o laco
  de 20.000 iteracoes com `memw` custa ~10-15 ciclos a 80 MHz); nada
  quebrou, mas o caminho e' o CCOMPARE do SYSTIMER.
- **Makefile**: `touch.o` agora depende do `.imgconf` -- sem isso o
  make reusa o objeto da build anterior e a imagem sai misturada entre
  `TOUCHDIAG=1` e normal.

### 57.11 Artefatos

```
inferno-os/os/esp32s3/touch.c      driver GT911 (bit-bang, probe, polling, mapeamento)
inferno-os/os/esp32s3/fns.h        touchinit/touchkproc/touchok
inferno-os/os/esp32s3/main.c       touchinit() + kproc "touch"; nproc 16 com PSRAM; TOUCHTEST
inferno-os/os/esp32s3/Makefile     touch.o; TOUCHTEST=1
inferno-os/appl/wm/wm.b            drawmark no ramo do ponteiro (rootimg/dis/wm/wm.dis)
rootimg/dis/wm/wm.dis              recompilado (limbo do host)
out/flash-inferno-touch.bin        4 MB, sha256 36bda836...c926eff2 (entry 0x40378004,
                                   app 646016 B sha256 094c0bb9...0d2814f0, restaura o config
                                   80/60/3 no boot e mantem o driver de touch gracioso)
out/flash-inferno-touchdiag*.bin   builds TOUCHDIAG=1 (v3 fases, v5 canais/gain, v6 baseline,
                                   v7 pedido de firmware 0x8043); so' para diagnostico
out/boot-touchdiag6-hardware.log   baseline limpa + dedo sem evento + wm reagindo ao fantasma
                                   (refresh lo=adb8c341, prova da cadeia completa no silicio)
out/boot-touch-final-qemu.log      boot do QEMU da imagem final (probe falha limpo)
out/boot-touchtest-marker-qemu.log  QEMU com TOUCHTEST (wm marca; refresh com outros hashes)
out/boot-touchtest-qemu*.log       idem, das rodadas de investigacao
```

## 58. Round 60: clientes Tk no vidro (o bug do `L""`)

O `wm` sobe e desenha; com um cliente Tk (`wm/about`) o `wm` aceitava o
`!reshape`, mapeava a janela, e o desenho dos widgets morria em
`libdraw/font.c:cachechars` (`l8ui a3, a11, 0`, EXCCAUSE 15).  A causa
nao estava no Tk, nem no `String` do Dis: era o literal `L""` usado como
sentinela de `Rune*`, que neste alvo tem **2 bytes**.

### 58.1 Reproducao no QEMU (sem tocar no wm)

O `disinit` nao passa argv, e o `wm.b` so' sobe cliente quando recebe
argv.  Para reproduzir sem mudar o `wm`:

```
make image                                   # INITMOD=/dis/sh.dis
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin /tmp/flash-sh.bin
(sleep 8; printf '/dis/wm/wm.dis /dis/wm/about.dis\n'; sleep 22) |
	./scripts/runqemu.sh /tmp/flash-sh.bin 34 > /tmp/boot-sh-client.log
```

O log (resumido) mostra o caminho ate' o estouro:

```
about: tkcmds ok
wm: req id=0 n=31 !reshape . -1 0 0 1534 46 place
getsubfont: can't open /fonts/pelm/../pelm/fffd.9:
!15 420194bd 3e000000 3c8a5448
*** excecao Xtensa: cause=15 epc=420194bd vaddr=3e000000 ra=3c8a5448
regs: a0=3c8a5448 a1=f977 ... a10=3e000000 a11=3c871128 ...
```

`420194bd` e' o `l8ui a3, a11, 0` do laco do `cachechars` (o
`addr2line` aponta `font.c:27`, a condicao `(*sp || *rp)`), e
`0x3e000000` esta' fora de todas as janelas mapeadas (PSRAM
0x3c800000-0x3d000000, DROM 0x3c40..., DRAM 0x3fc8...).  O dump de
`a0..a15` dessa excecao tem `a11=3c871128` (um ponteiro valido), o que
nao fecha com o `epc` -- o dump foi feito para o caso do GC (§53.1) e
aqui nao foi conclusivo.  Quem provou a caminhada foi o trace do
FONTDBG (58.7), que mostra o `sp` avancando para fora do buffer byte a
byte; o valor do `vaddr` so' diz onde ela terminou.

### 58.2 A causa: `wchar_t` de 2 bytes neste alvo

```
$ xtensa-esp32s3-elf-gcc -dM -E - </dev/null | grep WCHAR
#define __WCHAR_TYPE__ short unsigned int
#define __SIZEOF_WCHAR_T__ 2
```

O `Rune` do Inferno e' `unsigned int` (4 bytes).  Em `cachechars`:

```c
if(ss){
	sp = *ss;
	rp = (Rune*) L"";	/* <-- 2 bytes de objeto, lidos como Rune */
}
...
for(i=0; (*sp || *rp) && i<max; sp+=w, rp+=rw){
```

O `L""` e' emitido em `.rodata.*.str2.2` com **2 bytes**; o compilador
poe o objeto no meio de outra `.rodata` e `*(Rune*)L""` le' os 2 bytes
do literal mais os 2 bytes seguintes.  Medido com o trace (58.7):

```
cc#37 s="About Inferno" ... rp=3fc8e994 *rp=1b60000
cc: i=44 rune=fffd sp=3c88d1f4 w=1 f=/fonts/pelm/unicode.8.font
cc: bytes b8 d1 88 3c 0a 0c dc ba
```

`*rp = 0x01b60000` (os bytes `b6 01` sao o objeto seguinte em `.dramro`).
Com o sentinela diferente de zero, o laco **nao para no NUL** da string:
`sp` avanca para fora do buffer, o `_string` repete (`while((*s || *r)
&& len)` com `*r != 0` e' sempre verdade), e a caminhada so' termina no
primeiro endereco nao mapeado -- ou num byte invalido que peca a subfonte
`fffd.9` (que nao existia no FS).

**Por que so' o Tk?**  Todo texto do `wm` passa pelo modulo `$Draw`
(`Draw->Image.text`), e o `drawtext` do kernel chama `stringnop(...,
str->len)`: o `len` explicito vira `max`, entao o `cachechars` para em
`max` bytes e o bug fica invisivel (ele processa o mesmo numero de
caracteres, so' que sem saber do NUL).  O `libtk` chama `string()` (sem
comprimento: `len = 1<<24`, `max = 100` por chamada) e o `_string`
recomeca em cada pedaco -- a caminhada nao tem fim.

Hipoteses descartadas no caminho, todas com medida:

- **layout de `String` kernel x Dis**: esta' certo.  O `drawtext` le'
  `str->len`/`str->Sascii` e desenha "About Inferno" corretamente;
  `string2c` e' usado por `$Tk` sem gerar lixo.
- **`String*` lido de slot errado do MP**: nao; o `sp` do `cachechars`
  era sempre um ponteiro valido para o heap (`3c8...`).
- **fonte/subfonte faltando**: nao e' a causa (era um sintoma).  O
  fallback `display->defaultfont` do `_string` mascarava a caminhada
  ate' ela sair do mapa; a `fffd.9` faltava mesmo e foi adicionada
  (58.6).

### 58.3 A correcao: um `Rune` vazio de 4 bytes

`L""` nunca vai servir para `Rune*` neste alvo (o `wchar_t` do GCC para
Xtensa e' 2 bytes, e o `Rune` do Inferno e' 4 por contrato do Dis).
Entao cada arquivo que usava `L""` como sentinela passa a ter o seu:

```c
/* font.c, string.c e libtk/entry.c */
static Rune	emptyrunes[] = {0};
```

- `libdraw/font.c`: `rp = emptyrunes` no `cachechars`.
- `libdraw/string.c`: `r = emptyrunes` no `_string`.
- `libtk/entry.c`: `%S` com `L""` no `tkentryget` (imprimia um rune
  aleatorio quando a selecao era vazia) usa `emptyrunes`.

`grep -rn 'L"' libdraw libmemdraw libmemlayer libtk libinterp os/port
os/esp32s3` nao acha mais nenhum `L"..."` no codigo compilado do port
(so' os das arquiteturas que nao entram no build).  Nao da' para
"consertar" com `-fshort-wchar` (o `Rune` precisa continuar com 4
bytes) nem trocando `Rune` por `wchar_t` (quebraria o Dis, o `%S` do
libkern e os dados dos modulos).

### 58.4 O painel: desenho de cliente em camada

Com o `cachechars` consertado o cliente desenha, mas o e-ink nao
atualizava: o framebuffer tinha os widgets (o Ctrl-P provava) e o log
nao tinha `epd: refresh` depois do `!reshape`.  O caminho:

- desenho na *imagem da tela* (o `wm`, imagens com `id==0`): o
  `checkflush` do `$Draw` manda um flush visivel, o `devdraw` chama
  `drawflush` -> `flushmemscreen` -> `epdmarkdirty`;
- desenho em *janela de cliente* (camada): `dstflush` -> `addflush`, e
  o `addflush` saia fora com `if(sdraw.softscreen==0 ...) return;`.
  Como o framebuffer deste port e' memoria (quem mostra e' o SSD1677),
  `softscreen` e' 0 e o desenho do cliente nunca marcava o painel.

Correcao em `os/port/devdraw.c:addflush`: com `softscreen==0`, chama
`flushmemscreen(r)` (depois do `rectclip`) em vez de voltar.  E' barato:
o `flushmemscreen` so' conta uma geracao e acorda o kproc do painel, que
junta ~300 ms de desenho num refresh so' (epd.c).  Ports com
`softscreen==1` nao mudam de comportamento.

### 58.5 Boot sem argv: `/dis/wm/wmstart.dis`

Para o boot ja' subir com cliente (sem digitar nada no shell) entrou uma
casca Limbo minima, porque o `disinit` carrega o INITMOD sem argumentos:

```
inferno-os/module/wm.m           interface (init: fn(ctxt, argv))
inferno-os/appl/wm/wmstart.b     carrega /dis/wm/wm.dis e chama
                                 init(ctxt, "wm" :: "/dis/wm/about.dis" :: nil)
rootimg/dis/wm/wmstart.dis       364 B, compilado com o limbo do host
```

O `wm.b` nao mudou: sem argv ele continua subindo so' o servidor de
janelas (`INITMOD=/dis/wm/wm.dis`), o que e' o fallback.

### 58.6 A subfonte `fffd.9`

`/fonts/pelm/unicode.8.font` termina com `0xfffd 0xfffd ../pelm/fffd.9`
(o glifo de substituicao).  O arquivo nao estava no `rootimg/` e cada
rune sem glifo imprimia `getsubfont: can't open ...`.  Entrou
`rootimg/fonts/pelm/fffd.9` (191 B).  O FS completo ficou com **108
qids / 210.979 bytes, soma 0x17979579**.

### 58.7 Como foi instrumentado (FONTDBG)

Knob novo no Makefile (junto de TRACE/TOUCHTEST/TOUCHDIAG):

```
make image INITMOD=/dis/wm/wm.dis FONTDBG=1
```

Ele liga traces em `libdraw/font.c` (entrada do `cachechars`: `Font`,
`ncache`, `sp`, `*rp`, chamador; rune >= 0x80; `loadchar == -1`),
`libdraw/string.c` (entrada do `_string` e troca de fonte pelo
`subfontname`) e `libtk/{parse,label,utils}.c` (`ptext`,
`tksizelabel`, `tkdrawstring`).  Foi o que localizou o `*rp` bogus.

Detalhe de build: `FONTDBG` entrou no `IMGCONF` e os cinco objetos
afetados (`libdraw/{font,string}.o`, `libtk/{parse,label,utils}.o`)
dependem do `.imgconf`.  Sem isso um `make image` depois de
`make image FONTDBG=1` reusa os `.o` instrumentados (o mesmo problema
que o `touch.o` tinha com o `TOUCHDIAG`).

E, de quebra, uma corrida de build que apareceu no meio do round: o
`make` compara mtime com resolucao de 1 segundo, e um `make image`
rapido logo depois de outro escreve o `.imgconf` no **mesmo segundo**
dos ultimos objetos -- o make considera os objetos atualizados e a
imagem sai com as flags antigas (aconteceu: uma build "limpa" saiu
6,6 KB maior, com os traces do FONTDBG ainda dentro).  A regra do
`.imgconf` agora faz `sleep 1; touch` quando o conteudo muda (~1 s de
pausa so' quando alguma flag muda) e o build ficou reproduzivel: build
limpo de novo da' exatamente o mesmo sha256.

### 58.8 Validacao no QEMU

Imagem final: `INITMOD=/dis/wm/wmstart.dis`, sem FONTDBG.  O boot faz
tudo sozinho (`out/boot-tk-qemu.log`, `out/fb-tk.png`):

```
disinit: carregando /dis/wm/wmstart.dis
wmstart: wm + /dis/wm/about.dis
rootfs: completo do DROM (108 qids, 210979 bytes, soma 17979579 ok)
...
wm: makescreen ok
epd: refresh#2 fb=400x240 -> 800x480 niveis=36136/179200/0/168664
about: tkcmds ok
wm: req id=0 n=30 !reshape . -1 0 0 172 46 place
wm: req id=0 n=9 start ptr
epd: refresh#3 fb=400x240 -> 800x480 niveis=44728/152288/15292/171692
epd: refresh#3 ok
```

O `refresh#3` e' o desenho do cliente (os niveis e os hashes mudam em
relacao ao `#2`); antes do conserto do `addflush` ele nao existia.  O
dump do framebuffer (`Ctrl-P`) da' `valores=14 aa=3028/96000` -- a
maior parte dos `0xAA` que sobram e' o `#AAAAAA` do titlebar do
`tkclient`, nao a marca de teste.  No vidro aparecem, na mesma imagem:

- a janela "About Inferno" do proprio `wm` (fundo branco, 5 linhas:
  "Inferno OS no ESP32-S3", "Seeed reTerminal Sticky", "2 bpp -
  800x480", "Dis - Limbo - 9P", "shell no UART: ok");
- a janela do cliente Tk: titlebar do `tkclient` com o botao X
  (`/icons/tk/exit.bit`) e o frame/label `.l1`
  (`-bg black -fg #ffaa00 -text {Inferno no ESP32-S3}`).

Regressoes rodadas na mesma arvore, todas ok: shell puro (`make image`,
`echo ok-do-shell`) e `wm` sozinho (`INITMOD=/dis/wm/wm.dis`,
`wm: spawn command argv=nil`, `refresh#1/#2`, sem excecao).

### 58.8.1 Silicio (confirmado)

Gravada `out/flash-inferno-tk.bin` no Sticky e fotografado o painel
(`out/panel-tk.jpg`, 14:21): **os dois clientes estao no vidro**.  A
foto mostra a janela About do `wm` (barra preta, corpo branco, as 5
linhas) e, por cima, a janela do cliente Tk: barra de titulo cinza
"About Inferno" com o X e o frame preto com "Inferno no ESP32-S3" na
cor do `-fg #ffaa00`.  Nenhuma excecao.

Duas observacoes dessa rodada:

- O log capturado (`out/boot-tk-hardware.log`, 9.077 B) saiu
  **corrompido** -- so' bytes 0x80/0x00, nada decodificavel (captura
  com baud/porta errados, nao o kernel).  Precisa recapturar para ter o
  registro do silicio; a foto ja' prova o resultado.
- Aparecem **tres quadrados pretos** (~7x7 px de framebuffer) dentro do
  corpo branco da janela do `wm`, que nao existem no framebuffer
  (`out/fb-tk.png` e' limpo ali).  Investigado: sao **residuo
  (ghosting) dos marcadores de toque da imagem anterior**, nao toque
  fantasma.  As coordenadas batem: o `out/boot-touch-real.log` (sessao
  anterior, ultima imagem no painel) tem toques em `tela=(318,85)`,
  `(256,155)`, `(266,194)`, `(218,173)`, `(201,145)`... e os quadrados
  da foto, medidos pela escala da janela, caem em ~(294,86), (255,149)
  e (318,166).  Nenhum `touch: raw` novo aparece antes do primeiro dedo
  nos logs de touch ja' arquivados.  Ou seja: o waveform grey nao apaga
  o que estava no vidro antes; o conserto e' opcional e cabe no
  `epd.c` -- um passe de "clear" (branco cheio + UPDATE) antes do
  primeiro refresh de cada boot, custando ~1,2 s no boot.  Fica para um
  round 61 (nao afeta os widgets, que estao corretos).

### 58.9 O que fica aberto

- **Silicio**: a foto confirma (§58.8.1); falta so' um log limpo dessa
  imagem (o capturado saiu corrompido) e decidir se os tres quadrados
  pretos sao toque fantasma ou waveform (58.8.1).
- **Refresh por camada**: no silicio vale olhar se o refresh a mais
  (todo desenho de cliente marca o painel) atrapalha; o kproc do epd
  ja' junta 300 ms de desenho, entao a expectativa e' um refresh por
  rajada, como hoje.
- **Semantica do `checkflush`**: imagens de janela tem `screen==nil`
  (sao camadas) e por isso nao disparam flush visivel no `$Draw`; quem
  garante o painel agora e' o `addflush`.  Se algum dia entrar flush
  periodico (o `startrefresh` deste port e' no-op), revisar os dois.
- **Geometria do `wm`**: o cliente pediu 172x46 e foi colocado em (0,0),
  por cima da janela About do proprio `wm`; `winplace`/`wmrect` ainda
  sao primitivos (sem bordas de cliente, sem arrasto).
- **Subfontes nao latinas**: `unicode.8.font` referencia `../lucm/*`,
  `../misc/*` e `../jis/*`; so' as latinas e a `fffd.9` estao no FS.
  Rune fora das faixas cobertas para a string (nao derruba mais nada,
  mas vale copiar as subfontes que interessarem).
- **Tk**: com o `cachechars` consertado o caminho esta' aberto.  O
  `wm/toolbar` foi experimentado (FS temporario com `/dis/lib/arg.dis`):
  ele carrega, cria os widgets, pede `!reshape . -1 0 222 400` e
  refresca o painel -- mas para no primeiro `-bitmap vitasmall.bit`
  (`failed to load bitmap`).  Faltam no FS: `/dis/lib/arg.dis` (652 B,
  compila de `appl/lib/arg.b`) e os icones `vitasmall.bit` e amigos.
  Tambem nao foram testados botao/entry/menu nem o `tkclient->handler`
  com ponteiro de verdade.

### 58.10 Artefatos

```
inferno-os/libdraw/font.c          emptyrunes (Rune de 4 bytes) no cachechars; traces FONTDBG
inferno-os/libdraw/string.c        emptyrunes no _string; traces FONTDBG
inferno-os/libtk/entry.c           %S com emptyrunes
inferno-os/libtk/{parse,label,utils}.c  traces FONTDBG (ptext/tksizelabel/tkdrawstring)
inferno-os/os/port/devdraw.c       addflush: softscreen==0 -> flushmemscreen(r)
inferno-os/os/esp32s3/Makefile     FONTDBG=1; FONTDBG no IMGCONF; .imgconf nos 5 objetos
inferno-os/module/wm.m             interface do wm (novo)
inferno-os/appl/wm/wmstart.b       casca wm+about (novo)
rootimg/dis/wm/wmstart.dis         364 B (limbo do host)
rootimg/fonts/pelm/fffd.9          191 B (glifo de substituicao)
out/flash-inferno-tk.bin           4 MB, sha256 15ad0073...13c51042
                                   app 646.768 B sha256 90381644...47f63f28,
                                   entry 0x40378004, ckimage OK
out/boot-tk-qemu.log               boot do QEMU da imagem final
out/boot-tk-wmonly-qemu.log        regressao: wm sozinho
out/boot-tk-shell-qemu.log         regressao: shell (echo ok-do-shell)
out/boot-toolbar-qemu.log          experimento: toolbar sem arg.dis/icones
out/fb-tk.pgm / out/fb-tk.png      framebuffer do Ctrl-P (4 niveis)
out/panel-tk.jpg                   foto do painel no silicio (validacao)
out/boot-tk-hardware.log           captura dessa rodada (corrompida: so' 0x80/0x00)
```

## 59. Round 61: a toolbar classica no vidro

O objetivo desta rodada era a barra de ferramentas do Inferno
(`wm/toolbar`) no boot: o `wm` passa a ter a toolbar como cliente padrao
(era o `about`), com o botao "start", o menu e o botao de tarefa "Log".
A barra aparece no QEMU com o desenho correto; falta gravar e fotografar
no Sticky.  De quebra: o marcador 7x7 do touch saiu, o `about` do wm
deixou de ser apagado quando uma janela de cliente e' removida, e o
`/dis/sh.dis` virou o shell **completo** do Inferno (o pequeno nao
implementa a interface `Sh` que a toolbar usa).

### 59.1 A cadeia de dependencias da toolbar

`toolbar.dis` (10.656 B, recompilado do `appl/wm/toolbar.b` com o
`hostbuild/limbo`) carrega, nesta ordem, `Draw`, `Tk`, `String`,
`Tkclient`, `Sh`, `Arg`, `$self(Shellbuiltin)`.  O FS completo tinha
`tkclient`/`wmlib`/`titlebar`/`winplace`, mas faltavam tres coisas:

| arquivo | tamanho | para que |
|---|---|---|
| `/dis/lib/arg.dis` | 652 B | `load Arg` (init/opt/argv) -- sem ele: `toolbar: cannot load /dis/lib/arg.dis` |
| `/icons/tk/vitasmall.bit` | 596 B | icone do botao "start" (`menubutton ... -bitmap vitasmall.bit`) -- sem ele: `!failed to load bitmap` e o `pack .toolbar.start` falha |
| `/fonts/misc/latin1.6x13.font` + `latin1.6x13` | 32 + 3.463 B | fonte do `text` do console/Log (`con_cfg`) |

O **`arg.dis` do tree nao serve**: ele foi compilado pelo limbo antigo e
tem assinaturas reais (`argv = 0x57f77f4f`); todos os modulos do
`rootimg` (e o `toolbar`) foram compilados pelo `hostbuild/limbo`, cujo
`sign()` sai **0** em todas as funcoes.  O link falha com

```
toolbar: cannot load /dis/lib/arg.dis: link typecheck Arg->argv() 57f77f4f/0
```

A correcao e' recompilar o arg:

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/lib/arg.dis appl/lib/arg.b
```

### 59.2 O shell: o pequeno nao serve

Com o `arg.dis` e os icones no lugar a toolbar ainda morria em
`[Toolbar] Broken: "nil mframe"`, logo depois do `!reshape`.  O motivo
nao era o Tk: `toolbar.b` faz

```
shell = load Sh Sh->PATH;          # /dis/sh.dis = o sh pequeno (appl/tiny/sh.b)
...
shctxt := Context.new(ctxt);
ctxt.run(shell->stringlist2list("run"::"/lib/wmsetup"::nil), 0);
```

e o **sh pequeno (6 KB) nao implementa a interface `Sh` inteira**:
`stringlist2list`, `Context.new`, `Context.set`, `system`, `whatis`...
nao estao na tabela de exports.  O loader tinha um agravante: em
`libinterp/link.c:linkm` o laco procura o nome em `m->ext` e depois testa
`l == nil`, mas o sentinela e' `l->name == nil` -- `l` nunca e' NULL.
Com assinaturas 0 (as duas pontas), o teste `l->sig != sig` passa e o
import vira **frame nil** em vez de "not implemented"; a primeira chamada
estoura em `mframe` com o `o=13` (o `stringlist2list`).  Com assinaturas
reais o mesmo caminho daria "link typecheck", que foi o que aconteceu
com o `arg.dis`.

Solucao: usar o shell **completo** (`appl/cmd/sh/sh.b`, 67 KB) compilado
com o mesmo limbo:

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/sh.dis appl/cmd/sh/sh.b
```

Ele tem 41.262 B (o stock `dis/sh.dis` tem 41.296 B) e implementa tudo
que a toolbar chama.  O sh pequeno continua no tree (`dis/tiny/sh.dis`)
e no `rootimg-console/` (fallback de console).

### 59.3 Layout: 32 px de barra (o icone tem 32 px)

O `layout()` do tree escolhia a altura da barra pela altura do botao
`.b` quando a tela tinha menos de 480 px.  Na tela de 400x240 isso dava
18 px e o `vitasmall.bit` (32x32) ficava cortado.  Agora a barra tem
**32 px** (64 px no painel 800x480), que e' a altura do icone:

```
h := 32;
cmd(top, ". configure -x ... -y (r.max.y - h) -width ... -height h");
```

O `menubutton` do start e' empacotado a' esquerda (`pack ... -side
left`), o fundo da barra e' `#dddddd` (0xDD no GREY8) e o botao de
tarefa "Log" aparece quando a janela de console da toolbar e'
iconificada -- comportamento classico do `wm/toolbar` (o
`consoleproc` cria a janela e chama `tkclient->wmctl(top, "task")`).

### 59.4 O `About` do wm e o delete de camada

O `wm` desenha a janela "About Inferno" direto na imagem da tela (root),
**fora** do sistema de camadas.  Quando o Log da toolbar e' iconificado,
o Tk faz `. unmap` -> `tkunmap` -> `tkdestroywinimage` -> `delete .` no
wm; o `libmemlayer` apaga a area da camada com a cor de fundo e o
desenho do root se perdia (a foto mostrava so' a tira preta do titulo).
O `wm.b` agora tem `drawabout()` e o caso `"delete"` do
`handlerequest` chama ele de novo depois do `setimage(..., nil)`.  A
janela About volta inteira e o painel ganha dois refreshes (o do delete
e o do redesenho).

Limitacao conhecida: se outro cliente estiver por cima da area do
About, o redesenho passa por cima dele (o root nao e' camada).  Para o
boot (so' a toolbar, que fica embaixo) e' seguro.

### 59.5 Marcador 7x7 do touch removido

O `wm.b` marcava o ponto do dedo com um quadrado preto 7x7 (round 59).
O touch ja' esta' validado e o usuario nao quer mais os quadradinhos:
saiu o `drawmark()` e a chamada; ficam so' os `wm: touch down/up` no
log.  O caminho de ponteiro (e o fechamento pelo X da titlebar) nao
mudou.

### 59.6 Boot: `wmstart` escolhe o cliente

`appl/wm/wmstart.b` agora passa `/dis/wm/toolbar.dis` por padrao e aceita
um argumento para escolher outro cliente sem recompilar a imagem:

```
wmstart.dis /dis/wm/about.dis      # do shell, por exemplo
```

Sem argumento (o `disinit` carrega o INITMOD sem argv) vai a toolbar.
O fallback "wm sem cliente" continua `INITMOD=/dis/wm/wm.dis`; e se a
toolbar falhar o wm (que ja' subiu) e o boot continuam -- a toolbar e'
um cliente como outro qualquer.

### 59.7 Validacao no QEMU

Imagem final `INITMOD=/dis/wm/wmstart.dis` (`out/boot-toolbar-final-qemu.log`):

```
rootfs: completo do DROM (113 qids, 250622 bytes, soma fa2e7909 ok)
Initial Dis: "/dis/wm/wmstart.dis"
wmstart: wm + /dis/wm/toolbar.dis
...
wm: join cliente id=0
wm: req id=0 n=9 start ptr
wm: req id=0 n=13 start control
wm: req id=0 n=33 !reshape . -1 0 208 400 240 exac
epd: refresh#3 ... niveis=39116/128296/200/216388
wm: join cliente id=1
sh: cannot open /lib/wmsetup: '/lib' file does not exist
toolbar: menu last index=0
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .
epd: refresh#4 ...
epd: refresh#5 ... niveis=39476/128296/452/215776
```

O `refresh#3` e' a barra (o `!reshape` de 0,208 a 400,240), o `#4` o
delete da janela do Log e o `#5` o `drawabout()`; nao ha `mframe`,
`Broken` nem `tk error`.  O dump do framebuffer (Ctrl-P,
`out/fb-toolbar.png`) mostra, na mesma imagem: a janela About do wm
inteira (titulo preto + 5 linhas) e, no rodape, a barra de 32 px com o
icone do start (`vitasmall.bit`) e o botao "Log".

O menu do start tem 1 item (o `shell` do `defaultscript`, porque
`/lib/wmsetup` nao existe no FS).  O `sh: cannot open /lib/wmsetup` e'
esperado; nao ha `/lib` no rootimg.

Regressos rodados na mesma arvore:

- shell puro (`make image INITMOD=/dis/sh.dis`): prompt `;`, `echo
  ok-toolbar` e `echo segunda` ok (`out/boot-shell-full-qemu.log`);
- wm sozinho (`make image INITMOD=/dis/wm/wm.dis`): `wm: spawn command
  argv=nil`, refresh#1/#2, sem excecao (`out/boot-wm-only-qemu.log`);
- QEMU da imagem final: acima.

### 59.8 A imagem e o que esperar no Sticky

```
out/flash-inferno-toolbar.bin   4 MB
   sha256  d1162a7a1915d750c9eed826626078941f0d08a0b6ed93b75a1578a18c243546
kernel.bin   686.992 B  sha256 33025df9...3f51ff, entry 0x40378004
   DROM 0x3c400020 + 0x3d410 (250.640 B mapeados), IROM 0x42000020 + 0x536bc
   ckimage OK (entry na IRAM, checksums, congruencia de 64 KB)
FS completo  113 qids / 250.622 B (soma 0xfa2e7909)
```

Console (Sticky, 115200): `wmstart: wm + /dis/wm/toolbar.dis`, a barra
`!reshape . -1 0 208 400 240 exac`, `toolbar: menu last index=0`,
`wm: join cliente id=1` (o Log), `sh: cannot open /lib/wmsetup`,
`wm: req id=1 n=8 task Log`, `delete .` e dois `epd: refresh` a mais.
Nada de excecao.

Painel: a janela About do wm (inteira) e a barra de ferramentas no
rodape (32 px de tela = 64 px no painel), com o icone do start a'
esquerda e o botao "Log".  O toque no start abre o menu (1 item,
"shell"; o comando ainda nao existe no FS); o toque no "Log" desiconifica
o console da toolbar; o X de um cliente Tk continua fechando a janela.

### 59.9 O que fica aberto

- **Silicio**: gravar e fotografar; confirmar que a barra e o About
  aparecem juntos e que nao ha ghosting da sessao anterior.
- **Menu util**: `/lib/wmsetup` e `wm/sh` nao estao no FS; o menu tem so'
  o "shell" do `defaultscript` e ele nao roda.  Proximo passo natural:
  compilar `appl/wm/sh.b` (+ `/dis/sh/std.dis`) e/ou um `/lib/wmsetup`
  minimo com itens que existam (About, Log, shell).
- **Clear/ghosting**: o passe de branco no primeiro refresh do boot nao
  foi feito (ficou para depois, para nao arriscar o waveform nesta
  rodada).  O `epd.c` continua com o refresh de 4 tons por conteudo.
- **`linkm`**: o teste `l == nil` deveria ser `l->name == nil`.  Com as
  assinaturas 0 do limbo do host, um import que nao existe vira frame
  nil e mata em `mframe`, em vez de falhar no load.  Corrigir isso e'
  barato, mas muda o comportamento de carga de todo mundo; fica anotado.
- **`Sh` completo**: o `/dis/sh.dis` agora e' o shell completo; o
  pequeno (`dis/tiny/sh.dis`, 6 KB) so' fica no FS de console.  Se o
  completo der problema no silicio, a toolbar volta a depender dele --
  nao ha como ter os dois no mesmo path.

### 59.10 Artefatos

```
inferno-os/appl/wm/wmstart.b        cliente padrao toolbar + argv opcional
rootimg/dis/wm/wmstart.dis          386 B (limbo do host)
inferno-os/appl/wm/toolbar.b        layout h=32; log do menu (last index)
rootimg/dis/wm/toolbar.dis          10.656 B (limbo do host)
inferno-os/appl/wm/wm.b             drawabout() no delete; sem drawmark/touch 7x7
rootimg/dis/wm/wm.dis               13.259 B (limbo do host)
rootimg/dis/sh.dis                  41.262 B (appl/cmd/sh/sh.b, limbo do host)
rootimg/dis/lib/arg.dis             652 B (appl/lib/arg.b, limbo do host)
rootimg/icons/tk/vitasmall.bit      596 B (icone do start)
rootimg/fonts/misc/latin1.6x13.font 32 B + latin1.6x13 3.463 B (fonte do Log)
inferno-os/os/port/dis.c            removido o print "vmachine: idle" (poluia o log)
inferno-os/libinterp/xec.c          dump do callee/caller quando o frame e' nil
inferno-os/libinterp/link.c         aviso "linkm: NIL frame" (diagnostico)
rootfs-full.c                       113 qids, 250.622 B, soma 0xfa2e7909
out/flash-inferno-toolbar.bin       imagem desta rodada (sha256 d1162a7a...)
out/boot-toolbar-final-qemu.log     boot do QEMU da imagem final
out/boot-shell-full-qemu.log        regressao: shell completo (echo ok-toolbar/segunda)
out/boot-wm-only-qemu.log           regressao: wm sozinho, sem cliente
out/fb-toolbar.png                  framebuffer do Ctrl-P (barra + About)
```

## 60. Round 62: o patch de I2C/sensores entra na arvore principal

O round 61 paralelo desenvolveu o motor de I2C por bit-bang, os tres
sensores do Sticky (PCF8563, SHT40, LSM6DS3TR-C), o buzzer e o device
`#S` numa **copia isolada** do repo (`/Users/anderson/repos/esp32-iot`),
feita antes da toolbar.  Este round integra aquele trabalho na arvore
principal, sobre a toolbar ja' validada no silicio (§59), regenera o
root FS e entrega a imagem.  Nenhum arquivo da toolbar foi alterado.

### 60.1 O merge: o patch aplicou limpo

O ponto de partida era o patch `out/merge-i2c-sensors.patch` (674
linhas) da sessao paralela, testado contra os originais do repo
principal.  A copia era anterior a' toolbar, entao a primeira coisa foi
conferir arquivo por arquivo o que a toolbar tinha mudado desde entao:

| arquivo | situacao no repo principal | resultado |
|---|---|---|
| `Makefile` | mtime 14:20, sem edicoes da toolbar | diff = so' o patch |
| `main.c` | mtime 10:45, sem edicoes da toolbar | diff = so' o patch |
| `fns.h` | mtime 10:25 (round do touch) | diff = so' o patch |
| `conf.c` | mtime 05/nov | diff = so' o patch |
| `touch.c` | mtime 13:51, sem edicoes da toolbar | diff = so' o refactor |

Ou seja, a toolbar mexeu em `appl/wm/wm.b`, `rootimg/dis/wm/*`,
`rootimg/dis/sh.dis`, `arg.dis`, icones e fontes -- **nada** nos cinco
arquivos do patch.  `patch -p1 --dry-run` passou sem reject e o patch
foi aplicado inteiro; nao houve conflito para resolver.  Os arquivos
ficaram byte a byte iguais aos da copia isolada (conferido com `diff`).

O que entrou:

```
inferno-os/os/esp32s3/i2c.c          motor bit-bang (2 barramentos, QLock, scan)
inferno-os/os/esp32s3/rtc.c          PCF8563 0x51: hora, VL, bit C, ajuste
inferno-os/os/esp32s3/th.c           SHT40 0x44: T/RH em decimos, CRC-8
inferno-os/os/esp32s3/imu.c          LSM6DS3TR-C 0x6a/0x6b: WHO_AM_I, 104 Hz
inferno-os/os/esp32s3/buzzer.c       GPIO48, beep(freq, ms) por software
inferno-os/os/esp32s3/devsensors.c   device #S
inferno-os/os/esp32s3/touch.c        refatorado: o motor saiu para i2c.c
rootimg/dis/cat.dis                  749 B (ler /dev/* no shell)
```

e as quatro edicoes de ligacao:

- `Makefile`: `i2c.o rtc.o imu.o th.o buzzer.o devsensors.o` depois de
  `touch.o` nas dependencias do `kernel.elf`, na linha de link e no
  `clean`;
- `fns.h`: `enum { I2CSENS, I2CTOUCH, Ni2cbus }`, prototipos de
  `i2c*/rtc/th/imu/buzzer/sensors` e `extern int rtcok, thok, imuok`;
- `conf.c`: `&sensorsdevtab` antes de `&rootdevtab`;
- `main.c`: `kbind("#S", "/dev", MAFTER)` no print dos binds e
  `sensorsinit()` depois do bloco do touch.

`epd.c`, `screen.c`, `appl/wm/*`, `linker.ld`, `rootsel.c`, `psram.c`,
`l.c` e `scripts/ckimage.py` nao foram tocados; em `rootimg/` so'
entrou o `cat.dis`.

### 60.2 Os drivers, em resumo

`i2c.c` -- bit-bang em dois barramentos, dreno aberto emulado (soltar =
desligar a saida com pull-up; puxar = latch 0 antes de ligar a saida),
clock stretching com timeout, recuperacao de 9 pulsos e `QLock` por
barramento.  A API e' `i2cwrite(bus, addr, reg, regsz, buf, n)` /
`i2cread(...)` (estilo Inferno, sem `_`): `regsz` 0 (SHT40, comando
cru), 1 (PCF8563/LSM6DS3) ou 2 (GT911, big-endian).  O nome literal do
enunciado (`i2c_write/read`) nao existe porque o barramento e' o
primeiro argumento; quem quiser o apelido acrescenta duas linhas em
`fns.h`.

`rtc.c` -- PCF8563 0x51: BCD em 0x02..0x08, VL no 0x02 bit7 e C no
0x07 bit7 (C=0 => 20xx, faixa 2000..2099).  O init limpa
TEST1/STOP/TESTC, le' e valida o BCD; sem registrador de identidade, o
probe e' ACK + BCD plausivel.  `rtcset` grava a hora e zera o C.

`th.c` -- SHT40 0x44: comando 0xFD sem registrador, `delay(10)` e 6
bytes com CRC-8 (poly 0x31, init 0xFF).  Conversao inteira em decimos:
`t10 = -450 + 1750*raw/65535`, `h10 = -60 + 1250*raw/65535` (preso em
0..1000).

`imu.c` -- LSM6DS3TR-C 0x6a/0x6b: `WHO_AM_I` 0x6a (0x69/0x6c aceitos
com aviso), soft reset, BDU+IF_INC, 104 Hz em +-2 g/+-250 dps; mg e
mdps em inteiros (`raw*61/1000`, `raw*875/100`), sem float.

`buzzer.c` -- GPIO48, `beep(freq, ms)` por software (semiperiodo
`microdelay(500000/freq)`, 20..20000 Hz, 1..1000 ms, `sched()` a cada
100 periodos).  Sem LEDC: nao ha' timer/interrupcao no kernel e nao ha'
como validar os registradores do LEDC aqui.

`devsensors.c` -- device `#S` com `/dev/{rtc,th,imu,buzzer,scan}`,
tudo texto de uma linha.  Nenhum kproc: a leitura acontece no processo
que abre o arquivo; sensor ausente devolve erro 9P (`th ausente`).

### 60.3 Root FS regenerado e orcamento

O FS foi regenerado do `rootimg` **do repo principal** (com o sh
completo de 41.262 B, os `wm/*` da toolbar, `arg.dis`, icones e fontes
do §59), nao do rootimg da copia:

```
cd inferno-os/os/esp32s3
make rootfs
```

```
rootfs-console: 10 qids
rootfs-full:    114 qids, 99 arquivos, 251.371 bytes, soma 0xdc311371
```

Era 113 qids / 250.622 B no §59; o delta e' exatamente o `cat.dis`
(749 B).  O teto validado do DROM sao 4 paginas de 64 KB (262.144 B):

| grandeza | valor |
|---|---|
| FS completo | 114 qids / 99 arquivos / 251.371 B |
| DROM (.dromro) | 0x3c400020 + 0x3d6fc = **251.644 B** |
| livre ate' 262.144 B | **10.500 B** (~10,3 KB) |
| IROM (segmento) | 0x42000020 + 0x54dbc = 347.580 B (+5.888 B; .irom do ELF = 0x54dba) |
| app `kernel.bin` | **696.608 B** (< 1 MB) |
| entry | **0x40378004** (IRAM) |
| pool | 8308 KB (244 DRAM + 8064 PSRAM), 2077 paginas |

`ckimage.py` passou (entry na IRAM, checksum/SHA-256, congruencia de
64 KB, `.irom` do ELF == segmento IROM).  O DROM continua bem abaixo
das 4 paginas, mas o `cat.dis` segue sendo o primeiro candidato a sair
se o FS crescer.

### 60.4 Validacao no QEMU

Duas imagens, as duas bootadas:

**shell** (`make image`, INITMOD padrao) -- `out/boot-i2c-shell-qemu.log`
e `out/boot-i2c-devreads-qemu.log`:

```
rootfs: completo do DROM (114 qids, 251371 bytes, soma dc311371 ok)
bind c=1 p=2 s=3 e=-1 i=4 m=5 S=6
i2c: sensores scl=gpio0 sda=gpio1, touch scl=gpio2 sda=gpio3 (~100 kHz)
i2c: ocioso scl=0 sda=0 (sensores), scl=0 sda=0 (touch)
i2c: sensores: SCL (gpio0) preso em 0 -- sem pull-up ou barramento em curto
i2c: varredura cancelada (barramento sem pull-up: scl=0 sda=0)
rtc: PCF8563 0x51 sem ACK (segue sem rtc)
th: SHT40 0x44 sem ACK (segue sem temp/umid)
imu: LSM6DS3TR-C 0x6a/0x6b sem ACK (segue sem imu)
buzzer: gpio 48, tom por software (20..20000 Hz, ate' 1000 ms)
sensors: rtc=0 th=0 imu=0 buzzer=1 (0 de 3 no barramento)
```

e no shell:

```
; cat /dev/scan
i2c: varredura do barramento dos sensores (scl=gpio0 sda=gpio1)
i2c: barramento ocioso em scl=0 sda=0: varredura cancelada
; cat /dev/th
cat: error reading /dev/th: th ausente
; echo 440 200 > /dev/buzzer
buzzer: 440 Hz por 200 ms
; echo 880 100 > /dev/buzzer
buzzer: 880 Hz por 100 ms
; cat /dev/rtc
cat: error reading /dev/rtc: rtc ausente
; cat /dev/imu
cat: error reading /dev/imu: imu ausente
; cat /dev/buzzer
cat: cannot open /dev/buzzer: permission denied
```

O `cat /dev` mostra os cinco arquivos do `#S` no diretorio: `rtc`,
`imu`, `th`, `buzzer`, `scan` (qid type `S`), ao lado dos do `#m`
(`draw`, `pointer`, `cursor`) -- `out/boot-i2c-devreads-qemu.log`.

**wm + toolbar** (`make image INITMOD=/dis/wm/wmstart.dis`) --
`out/boot-i2c-wm-qemu.log` e `out/boot-i2c-final-qemu.log`:

```
wmstart: wm + /dis/wm/toolbar.dis
wm: req id=0 n=33 !reshape . -1 0 208 400 240 exac
epd: refresh#3 ok
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .
epd: refresh#4 ok
wm: req id=1 n=5 raise
epd: refresh#5 ok
```

Sao 5 refreshes do e-ink (o mesmo numero e os mesmos hashes do §59 --
o codigo da toolbar e do epd nao mudou) e nenhum `mframe`, `Broken`,
`tk error` ou excecao.  O `e=-1` / "bind err: no free devices" do
`#e` e' anterior a este round (o `devenv` nao tem `egrp` no
`kdemoproc`); o `S=6` novo e' o `#S`, que subiu.

Observacao de log: o QEMU nao emula os sensores nem os pull-ups, entao
o barramento le' 0 e cada probe falha em milissegundos.  Isso e' o
esperado, nao regressao.

### 60.5 O que esperar no silicio

A tabela de componentes/pinos e a origem dos enderecos: o
[Hardware Overview](https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/)
da Seeed e o manifest do solar_os
(`boards/manifests/seeed_reterminal_sticky.toml`); as notas de cada
driver estao no §60.2.

No boot (115200), com o hardware do Sticky:

```
i2c: sensores scl=gpio0 sda=gpio1, touch scl=gpio2 sda=gpio3 (~100 kHz)
i2c: ocioso scl=1 sda=1 (sensores), scl=1 sda=1 (touch)
i2c: scan 0x44 ok (SHT40 temp/umid)
i2c: scan 0x51 ok (PCF8563 rtc)
i2c: scan 0x55 ok (BQ27220 gauge, sem driver)
i2c: scan 0x6a ok (LSM6DS3TR-C imu)
i2c: 4 dispositivo(s) no barramento dos sensores
rtc: PCF8563 0x51, 2026-11-28 15:00:00
th: SHT40 0x44, 23.5C 48.2%
imu: LSM6DS3TR-C 0x6a (WHO_AM_I=6a), 104 Hz, +-2 g/+-250 dps: 0.012 -0.003 0.998 -0.21 0.05 -0.12
buzzer: gpio 48, tom por software (20..20000 Hz, ate' 1000 ms)
sensors: rtc=1 th=1 imu=1 buzzer=1 (3 de 3 no barramento)
```

e no shell:

```
; cat /dev/rtc
2026-11-28 15:00:00
; cat /dev/th
23.5 48.2
; cat /dev/imu
0.012 -0.003 0.998 -0.21 0.05 -0.12
; echo 440 200 > /dev/buzzer
buzzer: 440 Hz por 200 ms
; echo 2026-11-28 15:00:00 > /dev/rtc
rtc: ajustado 2026-11-28 15:00:00
```

Formatos (texto, uma linha):

| arquivo | leitura | escrita |
|---|---|---|
| `/dev/rtc` | `AAAA-MM-DD HH:MM:SS` | `AAAA-MM-DD HH:MM[:SS]` |
| `/dev/th` | `<temp C> <umid %>` (1 decimal) | -- (0444) |
| `/dev/imu` | `ax ay az gx gy gz` (g, graus/s) | -- (0444) |
| `/dev/buzzer` | -- (0222) | `freq [ms]` (ms=200) |
| `/dev/scan` | varredura do barramento | -- (0444) |

Se o RTC vier com `(VL: hora invalida)`, ajustar com
`echo 2026-11-28 15:00:00 > /dev/rtc`.  Se `i2c: ocioso` der `scl=0`,
falta pull-up/trilho; se der `1/1` e nenhum endereco aparecer no scan,
o problema e' de ACK/endereco.  O `0x55` (gauge) aparece sem driver,
so' como informacao.  No painel: a cena do §59 (About do wm + barra de
32 px com o icone do start e o botao "Log") e' a mesma -- o `#S` nao
desenha nada.

### 60.6 O touch.c refatorado

Nenhuma chamada do driver mudou: os pads, tempos (3 us por flanco,
12 us no retry, 200 us de clock stretching, 9 pulsos de recuperacao) e
o roteiro do GT911 sao os mesmos do §57.  O que mudou e' a origem das
funcoes (`i2c.c`) e as linhas de log, que agora comecam com
`i2c: touch: ...`.  De quebra, o bug do `TOUCHDIAG` foi corrigido:
`touchdiagpoll` declarava `uchar st` e passava `&st` para
`touchdiagread(int *stp, ...)`, que escrevia 4 bytes sobre 1 -- podia
corromper o ponto 0 do log de diagnostico.  Agora e' `int st`.

### 60.7 O que fica aberto

- **Silicio**: gravar `out/flash-inferno-i2c.bin` e conferir a ordem do
  §60.5 (o papel deste round foi entregar a imagem; nada foi gravado).
- **Microfone PDM** (CLK 19, DATA 20, EN 38): sem driver de I2S/PDM no
  kernel; pede DMA e um consumidor.
- **Fuel gauge BQ27220 (0x55)**: protocolo de 1 byte + leitura de 2
  (0x08 tensao, 0x2C SoC); barato quando alguem quiser a bateria.
- **LEDC**: trocar o tom por software por PWM de hardware quando houver
  como validar os registradores; hoje o `beep()` ocupa a CPU.
- **`cat.dis`**: 749 B no DROM; primeiro candidato a sair se o FS
  apertar (o `/dev/*` continua legivel por qualquer programa Limbo).

### 60.8 Artefatos

```
inferno-os/os/esp32s3/{i2c,rtc,th,imu,buzzer,devsensors}.c   drivers novos
inferno-os/os/esp32s3/touch.c        refatorado para o i2c.c; bug do TOUCHDIAG
inferno-os/os/esp32s3/{Makefile,fns.h,conf.c,main.c}         ligacao
rootimg/dis/cat.dis                  749 B (compilado do appl/cmd/cat.b)
rootfs-full.c                        114 qids, 251.371 B, soma 0xdc311371
out/flash-inferno-i2c.bin            4 MB (wm+toolbar), sha256 c218a738...fc9de86
out/flash-i2c-shell.bin              4 MB (shell), sha256 eb0d0098...fbee3f3
inferno-os/os/esp32s3/kernel.bin     696.608 B, sha256 8d5b43be...2e60e34
inferno-os/os/esp32s3/kernel.elf     3.786.376 B, sha256 22f1ed83...1a50937
out/boot-i2c-shell-qemu.log          shell: /dev/scan, /dev/th, buzzer, rtc/imu
out/boot-i2c-devreads-qemu.log       shell: cat /dev (os 5 arquivos do #S)
out/boot-i2c-wm-qemu.log             wm + toolbar + 5 refreshes do e-ink
out/boot-i2c-final-qemu.log          boot da imagem final (wm+toolbar)
```

Para reconstruir:

```
cd inferno-os/os/esp32s3
make rootfs
make && make image                                  # shell
make image INITMOD=/dis/wm/wmstart.dis              # wm + toolbar
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-inferno-i2c.bin
```

## 61. Round 63: performance do painel e-ink (a janela "Log" em 10 s)

Esta rodada nasceu de uma medida do usuario no silicio: **abrir a janela
"Log" pela toolbar levava ~10 s (sem imagem intermediaria) e fechar pelo X
~5 s** (3 s para comecar a mudar, 2 s para terminar).  O alvo e' interacao
na casa das centenas de ms.  Este texto e' o diagnostico instrumentado, o
que foi otimizado, o que o vidro impoe como piso, e o que fica aberto.

**Resultado (prof3, no silicio):** o refresh caiu de ~4 s para **1,42 s**
(1,22 s de vidro + ~0,2 s de firmware) e o silencio antes dele de
3,6-6,8 s para **0,1 s**.  Uma acao de 1 refresh (fechar pelo X) foi de
~5 s para **~1,5 s**; a de 2 refreshes (mapear + `raise`/saida do
cliente) de ~10 s para **~2,9 s**; e a primeira imagem passa a aparecer
~1,5 s depois do ultimo desenho, em vez de "tudo junto" no fim.  O piso
de **1,22 s por refresh grey** e' o waveform do OTP do vidro e nao sai
por firmware (ver 61.4 e as opcoes em 61.9).

### 61.1 O relogio: o SYSTIMER estava morto (e o valor e' congelado)

A primeira instrumentacao mediu tudo zero.  Duas causas, ambas no
SYSTIMER (0x60023000) do S3:

1. **`SYSTIMER_CONF` (0x00) bit 31 = `SYSTIMER_CLK_EN` vem 0** no Sticky
   (lido `0x46000000`): o modulo nao conta.  O `TIMER_UNIT0_WORK_EN`
   (bit 30) ja' estava ligado, o que engana -- sem o clock nao anda.
2. Mesmo com o clock ligado, **`UNIT0_VALUE_LO` (0x44) e' um valor
   congelado**: ele so' muda quando o firmware dispara um *snapshot*
   (`UNIT0_OP` 0x04 bit 30 = `UPDATE`) e espera `VALUE_VALID` (bit 29).
   Ler o registrador direto devolve sempre o mesmo numero (o ultimo
   snapshot), nao o contador corrente.

A correcao em `epd.c` (`clockprobe()` + `stsamp()` + `nowus()`):

```c
*conf |= SYSTIMER_CLK_EN | TIMER_UNIT0_WORK_EN;   /* conf 0x46000000 -> 0xc6000000 */
...
*op = UPDATE;                        /* congela HI/LO atomicamente */
while((*op & VALID) == 0) ...        /* 200 voltas; se nao vier, sem relogio */
us = *lo / 16;                       /* UNIT0 = 16 MHz -> 1 us */
```

O `nowus()` devolve 0 e o driver cai no comportamento antigo (lacos de
`delay()`) se o contador nao andar -- o QEMU, por exemplo, nao emula o
periferico, e essa rodada rodou no QEMU com o relogio funcionando (ele
conta, so' nao no ritmo do silicio).

Por que nao `CCOUNT`: o `rsr.ccount` do Xtensa mede ciclos do core, entao
precisaria do clock da CPU (que este round ainda pode mudar) e, pior,
`delay()` e afins nao teriam referencia absoluta.  O SYSTIMER da' 1 us de
resolucao, nao depende da frequencia da CPU e ja' e' o relogio que a IDF
usa para `esp_timer`.

De quebra, o boot imprime a calibracao do `delay()`:

```
epd: clock ok: systimer conf=46000000->c6000000; delay(100)=...us (~.../unidade)
```

que fecha a conta do que o laco de `delay()` custava antes (o
`docs/port-plan.md` §57.9.1 estimou 3-10 ms por unidade medindo a mao).

### 61.2 A instrumentacao (o que cada campo do log mede)

Cada refresh imprime tres linhas:

```
epd: r#N gen=.. dirty=..+.. [x0 y0 x1 y1] draw=..us wait=..us quiet=..us it=.. gap=..us
epd: r#N hash=.. init=..(rst=.. sw=.. f1=.. f2=..) p0=..(b=.. s=..) p1=..(b=.. s=..) upd=.. rise=.. wave=..us total=..us lev=..
epd: r#N hi=.. lo=.. [sem fills] [spi=hw]
```

| campo | o que e' |
|---|---|
| `dirty=N+M` | flushes (`flushmemscreen`) desde o ultimo refresh; `M` = os que chegaram **durante** o refresh (com escalonamento cooperativo o refresh nao chama `sched`, entao M deveria ser 0 -- e' o que prova que desenho e refresh nao se sobrepoem) |
| `[x0 y0 x1 y1]` | uniao dos retangulos sujos: o tamanho real da acao |
| `draw=` | do primeiro ao ultimo flush da rajada: **quanto tempo o wm/Tk levou desenhando** |
| `wait=` | do ultimo flush ate' o inicio do refresh (inclui a janela de silencio) |
| `quiet=` | tempo gasto no laco de silencio do kproc; `it=` voltas |
| `gap=` | desde o fim do refresh anterior: mostra se a acao gerou 2+ refreshes |
| `hash=` | custo do FNV do framebuffer (96 KB) para evitar refresh identico |
| `init=` | `softinit()`: reset + SW reset + registradores + (fills) |
| `rst= sw= f1= f2=` | reset, pos-SW-reset, FILL_OLD, FILL_NEW (cada um com o BUSY) |
| `p0/p1` | as duas passadas de plano: `b=` construcao da linha, `s=` envio SPI + hash |
| `upd=` | comandos `0x21/0x1A/0x22/0x20` ate' o BUSY subir |
| `rise=` | quanto o BUSY demorou para subir depois do `0x20` |
| `wave=` | BUSY alto = **waveform do vidro** (o piso fisico) |
| `total=` | refresh inteiro |
| `lev=` | histograma dos 4 niveis (384.000 pixels de painel); so' e' contado nas primeiras imagens e a cada 16 refreshes -- `0/0/0/0` quer dizer "nao contado" |

O parser para resumir os logs fica em `scripts/epdstats.py`: percentis por
fase, `--table` para uma linha por refresh ([epd-measure.md](epd-measure.md)).

### 61.3 O que mudou (com o porque)

1. **Esperas do painel por timestamp** (`epdms()`): o reset virou 10/10 ms
   (o datasheet e o driver MicroPython pedem 10), o pos-SW-reset 10 ms.
   Antes eram 50+50+50 unidades de `delay()`, que no silicio valiam
   3,75 ms cada (medido na prof2): **~560 ms por refresh so' de init**,
   dos quais ~30 ms bastam.
2. **Janela de silencio de 100 ms medidas** (`EPDQUIET`): antes eram 150
   voltas de `delay(2)` (com `sched`), 7,5 ms cada so' de laco:
   **~1,1 s de espera por refresh**, mais o tempo que o wm passava entre
   duas voltas (o `it=` do log da prof2 chega a 315 voltas, e o `quiet=`
   a 6,8 s).
3. **Construcao do plano por tabela** (`buildrowfast`): um byte de plano
   cobre 8 pixels do painel = 4 pixels do framebuffer (cada um vira 2x2),
   entao o indice de 8 bits `(n0<<6)|(n1<<4)|(n2<<2)|n3` indexa uma tabela
   que devolve o byte pronto.  De 800 iteracoes por linha para 100.  A
   tabela foi conferida **byte a byte** contra o `buildrowgen` em 200
   framebuffers (planos e histograma identicos) e os hashes do log batem
   com os da imagem anterior (`hi=058de085 lo=0d6e5205` no About).
4. **FILL_OLD/FILL_NEW so' no primeiro refresh** (`EPDSKIPFILL`): os dois
   comandos enchem as RAM planes com `0xF7` e esperam BUSY cada um, mas
   cada refresh reescreve os 48000 B das duas planes do zero.  O primeiro
   refresh (o do boot, que sai do estado indefinido) mantem a sequencia do
   fornecedor.
5. **O refresh nao congela mais o sistema**: o laco de BUSY faz `sched()`
   a cada ~2 ms.  Antes ele girava 1-2 s sem ceder a CPU (escalonamento
   cooperativo): o touch nao era lido e o `raise` do cliente so' era
   processado *depois* do refresh -- era isso que transformava um clique
   em dois refreshes "em serie".
6. **SPI2 (FSPI) por hardware, com autoteste e fallback**: ver 61.5.
7. **Hash do que o painel mostra** (`fnvlev`): o "framebuffer identico"
   passou a comparar o *nivel* de 2 bits de cada pixel, nao o byte GREY8.
   O wm redesenha a mesma tela com bytes de cinza diferentes que caem no
   mesmo nivel; com o hash cru isso custava um refresh grey inteiro.  O
   log da prof3 tem o caso: o r#3 saiu com os **mesmos hashes de plano**
   do r#2 (`hi=01c8f645 lo=ae50cfa9`) -- 1,42 s para nao mudar nada.  Com
   o hash por nivel esse refresh e' pulado.

### 61.4 O piso: o waveform grey do vidro

O refresh de 4 tons e' um unico `0x22 = 0xD7` com `0x1A = 67 00`, e o
tempo e' o que o vidro leva para rodar as fases do LUT de grey do OTP.
Nao ha' como encurtar esse tempo sem trocar de LUT.  O `wave=` do log e'
exatamente essa medida (BUSY alto), e e' o piso de latencia de qualquer
acao que mude um pixel de/para cinza.

O *partial* do SSD1677 (`0x22 = 0xFC`, com o frame anterior em `0x26`)
usa o LUT rapido do controlador (~600 ms) e **so' faz preto e branco**:
nao existe partial de 4 tons.  Como o desktop do wm e' cinza (0x77 ->
nivel 1), abrir/fechar janela muda pixels de/para cinza, entao o caminho
rapido nao se aplica sem mudar o visual.

Para ir abaixo do piso grey so' com **LUT customizado** (`0x32`), que o
projeto open-x4-epaper usa para 4 tons em ~500 ms -- mas e' um LUT para
outro vidro (GDEQ0426T82) e afinar LUT no escuro arrisca o painel.  Fica
registrado como caminho possivel, nao como plano.

### 61.5 SPI2 por hardware (FSPI): o desenho, e por que nao DMA

O bit-bang custa 24 escritas de GPIO por byte (3 por bit).  O SPI2 faz o
mesmo trabalho no periferico, com a FIFO da CPU:

```
SYSTEM_PERIP_CLK_EN0 bit 6 (SPI2) + pulso de reset em PERIP_RST_EN0
SPI_CLK_GATE (0xE8): MST_CLK_ACTIVE|MST_CLK_SEL|CLK_EN  (fonte: PLL 80 MHz)
SPI_CLOCK (0x0C): pre=1, n=8  -> 80/8 = 10 MHz, modo 0
SPI_USER (0x10): so' USR_MOSI (sem cmd/addr/dummy/miso)
GPIO matrix: OUT_SEL(GPIO13)=FSPICLK_OUT(101), OUT_SEL(GPIO14)=FSPID_OUT(103)
             (CS=GPIO15 e DC=GPIO16 continuam GPIO: cmd()/cmddata() nao mudam)
por transferencia: 16 palavras na FIFO (64 B), SPI_MS_DLEN = bits-1,
                   SPI_CMD = UPDATE (espera limpar), SPI_CMD = USR (espera limpar)
```

Cada byte vai para a palavra como `b0 | b1<<8 | b2<<16 | b3<<24`: a fase
de dados do SPI2 manda o byte 0 primeiro (e' assim que o
`spi_ll_write_buffer` da IDF empacota, e por isso o `HAL_SPI_SWAP_DATA_TX`
so' e' usado nas fases de comando/endereco).

**Sem DMA**: 96000 B a 10 MHz custam ~77 ms; o DMA economizaria a maior
parte disso, mas exigiria descritores em RAM interna, buffer de origem
(96 KB!) e coerencia de cache com a PSRAM onde mora o framebuffer.  A
FIFO da CPU ja' tira o bit-bang do caminho por uma fracao do risco.

**Fallback**: o autoteste (9600 B com CS alto, painel fora do barramento)
prova que o modulo esta' clockado; o primeiro refresh de verdade confere o
roteamento pelo BUSY (`rise` < 20 ms).  Se falhar, `spifail()` devolve
CLK/MOSI ao GPIO (`OUT_SEL = 256`, GPIO simples) e o refresh e' repetido
inteiro no bit-bang -- sem desligar o painel.

### 61.6 A medicao no silicio (prof2)

A `prof2` (bit-bang com esperas medidas, plano por tabela, sem fills,
refresh que cede a CPU) rodou no Sticky.  O relogio funcionou e o
`delay(100)=375.019 us` entregou o numero que faltava: **`delay(1)` valia
3,75 ms**, nao 1 ms -- o laco de 20.000 voltas custa ~15 ciclos por volta
a 80 MHz.  Com isso, as esperas antigas eram: reset 100 unidades = 375 ms,
pos-SW-reset 50 = 187 ms, e as 150 voltas do silencio ~1,1 s *de laco
proprio* (mais o tempo que o wm passava entre duas voltas).

O resumo por refresh (`scripts/epdstats.py`):

| r# | dirty | draw | wait | quiet | init | p0 (b/s) | p1 (b/s) | wave | total |
|---|---|---|---|---|---|---|---|---|---|
| 1 (About do wm) | 3 | 0,38 s | 3,27 s | 3,62 s | 55 ms | 45/136 ms | 14/140 ms | **1,229 s** | 1,63 s |
| 2 (spawn do cliente) | 8 | **3,59 s** | 3,25 s | 6,81 s | 30 ms | 45/136 ms | 14/140 ms | 1,235 s | 1,61 s |
| 3 (reshape) | 24 | 2,46 s | 3,26 s | 5,69 s | 30 ms | 45/134 ms | 14/136 ms | 1,233 s | 1,60 s |

Leituras:

- **`wave` = 1,23 s**: e' o piso do waveform grey do vidro, medido no BUSY.
  Nao depende do firmware.
- **`total` = 1,60 s** por refresh: 1,23 de vidro + 30 ms de init + 337 ms
  de bit-bang (p0+p1) + ~10 ms de hash/overhead.  O bit-bang do frame
  inteiro custa **337 ms** (135+140 de `spiwrite`, 58 ms de `buildrow`),
  ou seja 96.000 B a ~285 kB/s -- ~2,8 us por byte, coerente com 24
  escritas de GPIO por byte a 80 MHz.
- **`draw` = 2,5-3,6 s** nos refreshes de boot: o wm/Tk/VM a 80 MHz leva
  segundos para desenhar um cliente novo (carregar modulos, GC, layout do
  texto).  E' o maior item depois do `wave`.
- **`quiet` = 3,6-6,8 s**: o laco de silencio da prof2 contava as *suas*
  voltas de 2 ms, nao o relogio; quando o wm passava segundos entre dois
  flushes, o "silencio de 100 ms" virava varios segundos.  Bug meu,
  corrigido na prof3 (`usince(tlastdirty) >= EPDQUIET*1000`).
- `f1/f2` (fills) = 9,6/15,6 ms no primeiro refresh; depois pulados.
- `hash` = 8,2 ms para os 96 KB do framebuffer.

A conta do "abrir 10 s" fecha: `draw` (2,5-3,6 s) + `quiet` errado
(3,6-6,8 s) + `total` (1,6 s) ~ 8-12 s; e o "fechar 5 s" e' um refresh so'
com `draw` menor.  A prof3 ataca exatamente os dois itens que nao sao o
vidro: o silencio (100 ms de relogio) e o bit-bang (SPI2 por hardware),
alem de consertar o `delay()` global (3,75x) e o rotulo `upd=` do log.

### 61.7 A prof3: o silencio consertado, o delay e o SPI2

Tres correcoes em cima da prof2:

1. **Silencio de verdade**: o laco do kproc agora compara
   `usince(tlastdirty) >= EPDQUIET*1000` em vez de contar as proprias
   voltas.  Com `EPDQUIET=100` e passo de 1 ms (com `sched()` a cada
   passo), o refresh sai 100 ms depois do *ultimo* `flushmemscreen` de
   verdade, mesmo que o wm fique segundos desenhando entre dois flushes.
   Era isso que fazia o "100 ms" virar 3,6-6,8 s.
2. **`delay()` calibrado**: 5.333 voltas por ms (medido: 20.000 voltas =
   3,75 ms).  O `microdelay()` fica como estava (3,75 us por unidade) de
   proposito: e' o ritmo em que a I2C do touch e dos sensores foi
   validada no silicio; recalibrar e' um round proprio, com os sensores
   na bancada.  O efeito colateral bom: o polling do touch (`delay(10)`)
   passa a ser 10 ms reais em vez de 37.
3. **SPI2 nos refreshes** (`EPDSPI=1`): o envio dos 96 KB cai de 337 ms
   (bit-bang) para ~80 ms (10 MHz, FIFO).  O caminho de fallback foi
   exercitado no QEMU (sem painel o BUSY nunca sobe): o log mostra
   `SPI2 falhou (BUSY nao subiu no 0x20) ... volta ao bit-bang` e o
   refresh e' repetido inteiro, com a imagem correta.

O boot ganhou um diagnostico de clock (so' leitura), que e' o que decide
se vale subir a CPU:

```
cpu: 80 MHz clksel=pll period=0 mspi_core=80 MHz spi0clk=.. spi0sclk=.. spi1clk=.. (ldo=..)
```

`cpu.cpuset(160)` ja' esta' escrito (knob `CPUMHZ`): ele reescala os
divisores do MSPI **antes** de trocar a frequencia, de modo que flash
continue em 80 MHz e PSRAM em 40 (em nenhum instante o flash passa de
80, o que permite a troca com o codigo rodando do IROM).  Fica desligado
por default; o numero `draw=` da prof3 diz se compensa.

### 61.8 Resultado no silicio (prof3)

A prof3 entrou no Sticky e o relogio entregou o que faltava:

```
cpu: 80 MHz clksel=pll period=0 mspi_core=80 MHz ... (ldo=3)
epd: clock ok: systimer conf=46000000->c6000000; delay(100)=100013us (~1000us/unidade)
epd: spi2 ok: 9600 B em 8897us -> frame de 96000 B em ~88970us (~8.6 MHz)
```

- **`delay()` consertado**: 1.000 us por unidade (era 3.750).
- **SPI2 funcionando no painel**: sem nenhuma linha de fallback.  O envio
  dos planos caiu de **337 ms para 102 ms** (50,9 ms por plano, ja' com o
  overhead de 8 us por bloco de 64 B; o clock efetivo medido no autoteste
  e' 8,6 MHz).  A imagem saiu correta (o About apareceu inteiro, sem embaralhado), o
  que fecha a duvida da ordem de bytes e da fase do SPI2; os hashes nao
  sao comparaveis com os das imagens anteriores porque o cliente About
  mudou entre as builds (about vs about-orig).
- **`wave` = 1,22 s** e **`total` = 1,42 s** por refresh (1,43 s no
  primeiro, com os fills).
- **O silencio de 100 ms funciona**: no r#2 o cliente desenhou 22 vezes
  em 485 ms e o refresh saiu **uma vez so'** (draw=485 ms, wait=100 ms,
  quiet=578 ms) -- na prof2 o mesmo trecho ficava 3,6-6,8 s parado no
  laco.
- O histograma de niveis custava 31 ms por refresh (p0b=44,9 ms contra
  p1b=13,7): passou a ser feito so' nas primeiras imagens e a cada 16.
- Achado no log: o r#3 saiu com os mesmos hashes de plano do r#2 -- o wm
  redesenhou a mesma imagem com bytes de cinza diferentes.  O hash do
  "framebuffer identico" passou a ser por nivel (2 bits), entao esse
  refresh (1,42 s) seria pulado.

Com isso, o que o usuario ve' para uma acao:

| acao | antes | agora |
|---|---|---|
| desenho de um cliente inteiro (22 flushes) | ~10 s | ~0,5 s de desenho + 0,1 s de silencio + 1,42 s = **~2,0 s** |
| acao de 1 refresh (fechar pelo X, por exemplo) | ~5 s | **~1,5 s** |
| acao que o wm parte em 2 refreshes (mapa + `raise`, ou saida do cliente durante o waveform) | ~10 s | **~2,9 s** |

O que sobra e' o vidro: **1,22 s por refresh grey**, medido no BUSY.  Nao
existe refresh parcial de 4 tons no SSD1677 (o partial `0xFC` e' mono),
entao qualquer acao que mude um pixel de/para cinza paga esse piso -- e
uma acao tende a 1 ou 2 refreshes porque o wm desenha em duas etapas
(mapear e depois `raise`/recompor).

### 61.8.1 O bug que a perf (63.1) expos: composite nao avisava o painel

Na primeira imagem "final" (b9ca8798) o usuario reproduziu duas vezes:
abrir o Log pela toolbar dava refreshes mas a janela **nao aparecia**;
tocar no titulo do About fazia a janela do Log aparecer; fechar pelo X
deixava a janela na tela ate' outro toque.  Nao era o hash por nivel (a
otimizacao nova): era **falta de flush**.

O caminho do desenho no Inferno e' assim:

```
cliente desenha na janela -> memdraw na camada -> meml() (libmemlayer)
   -> memlexpose() escreve a imagem da TELA -> devdraw dstflush()
   -> addflush() -> flushmemscreen()
```

So' que **compor** uma janela (ltofront/ltorear/lorigin/newwindow/delete)
nao e' desenhar: o wm chama essas funcoes *direto no kernel*
(`libinterp/draw.c` -> `libdraw/alloc.c` -> `libmemlayer`), fora do
devdraw, e o `memlexpose()`/`memlhide()` que eles usam escreve a tela sem
avisar ninguem.  O `flushrect` do devdraw (que so' sai no `'v'` =
`flushimage` do cliente) tambem nao era emitido depois do composite.  Um
deiconify restaura o conteudo da camada **sem redesenhar** (o cliente ja'
tinha desenhado) e um delete restaura o que estava embaixo -- nos dois
casos o unico efeito visivel e' o composite, e ele nao chegava ao painel.
Depois, qualquer desenho (tocar no About) chamava `addflush` e o painel
finalmente amostrava o framebuffer ja' composto -- exatamente o sintoma.

Correcao (duas partes, ambas fora do epd.c):

1. **Hook de tela no libmemlayer** (`include/memlayer.h`,
   `libmemlayer/lhide.c`): `memlscreenflush`, um ponteiro de funcao
   chamado no fim de `memlhide()` e `memlexpose()` -- os dois unicos
   caminhos que escrevem na imagem da tela fora do desenho normal.  Nil
   por default (nenhum outro port muda); o `screeninit()` deste port
   aponta para `flushmemscreen`.
2. **`dstflush()` do devdraw**: escrita na imagem da tela (composite via
   mensagem, desenho direto no screen) com `softscreen==0` chama
   `flushmemscreen(r)` na hora, em vez de so' acumular no `flushrect`
   esperando um `'v'` que o wm frequentemente nao manda.

Tambem entrou `EPDNOSKIP=1` (desliga o pulo por hash, para bisseccao) e a
marca `init ok (perf 63.2)` no log, para saber qual build esta' no
silicio.  No QEMU da' para ver o hook disparando no composite do About
(`MLDBG` temporario, [0 48][284 194]) -- o evento que antes nao gerava
flush nenhum.

### 61.8.2 Coalescer as rajadas: silencio adaptativo (63.3)

Com o flush do composite (61.8.1) o painel passou a acompanhar as acoes,
mas cada acao virava **2-3 refreshes** (o usuario: "vi a tela toda piscar
branco varias vezes").  O log da prof3 mostra o padrao: pares
`r#7/r#8` com `it=1` e `quiet=5 ms` -- quer dizer que a segunda rajada
chegou *durante* o waveform de 1,4 s da primeira e virou outro refresh.
As pausas entre rajadas da mesma acao sao de ~0,5 s (o cliente pensa
entre dois draws), maiores que o silencio de 100 ms.

O que entrou:

- **`EPDQUIET` base = 200 ms, teto `EPDQUIETMAX` = 900 ms**, e um
  **aprendizado**: se um refresh teve continuacao (marcas durante ele ou
  ate' 1,5 s depois), o alvo dobra no proximo; uma pausa de 20 s o relaxa
  de volta para 200 em passos de 250.  No QEMU a sequencia ficou
  `qt=200 -> 800 -> 900` e uma acao de **52 flushes virou um refresh so'**
  (`dirty=52+0`, nenhuma marca durante o waveform).
- A espera de silencio agora conta a partir do **mais recente entre o
  ultimo flush e o fim do refresh anterior** (`lastrefend`): uma rajada
  que chega no meio do waveform nao dispara um refresh imediato; ela
  espera o alvo de novo, e o que o cliente desenhar nesse meio entra na
  mesma imagem.  Era o `it=1`/`quiet=5 ms` dos pares.
- `qt=` no log mostra o alvo aprendido em cada refresh.

Custo: acoes simples pagam o silencio aprendido (ate' 900 ms) antes do
unico refresh.  E' o preco de "1 flash por acao" com e-ink grey.

### 61.8.3 Fills e o "piscar branco"

Confirmado no log: **os fills nao repetem** -- so' o r#1 tem `f1/f2`
(~6 ms cada) e os outros 17 refreshes dizem `(sem fills)`.  O "piscar
branco" que o usuario viu sao os **multiplos waveforms grey** (cada
refresh grey tem as fases de branco/preto do LUT do OTP); 2-3 refreshes
por acao = 2-3 flashes.  Menos refreshes por acao e' a unica forma de
reduzir o piscar sem trocar de LUT.

### 61.8.4 CPU a 160 MHz (opcional, `CPUMHZ=160`)

O `draw=` das acoes mostra que o desenho do cliente (Tk/VM a 80 MHz) leva
~2 s por acao -- e' o que sobra depois de tirar os refreshes redundantes.
O `cpuset(160)` muda **so' a CPU**: o MSPI (flash/PSRAM) tem clock proprio
(`SPI_MEM_CORE_CLK_SEL`, independente da CPU, ver
`spimem_flash_ll_get_source_freq_mhz` na IDF), entao flash fica em 80 MHz
e PSRAM em 40; o APB/UART fica em 80; `delay()`/`microdelay()` se
reescalam por `clockmhz`.  A IDF, para 160 MHz, so' abre os LDO slaves
(`RTC_CNTL_SLAVE_PD`) -- os ajustes analogicos (REGI2C/dbias) existem
apenas para 240, que fica de fora.  `CPUMHZ=160` e' opt-in.

### 61.8.5 Silencio curto: 150/400 ms (63.4)

O usuario testou a 63.3 (teto 900 ms) e achou o silencio "arrastado":
abrir 4 s / fechar 3 s, com ~0,9 s parado antes do refresh.  Decisao:
**base 150 ms, teto 400 ms**, e relaxamento rapido -- se a acao anterior
coube num refresh so' (pausa >1,5 s antes da proxima), o alvo desce
100 ms por acao ate' a base.  Os defaults do `epd.c` passaram a ser esses
(`EPDQUIET=150`, `EPDQUIETMAX=400`).

### 61.8.6 Partial mono: implementado, NAO adotado (63.4)

O usuario perguntou por que a tela inteira pisca e pediu "so' a janela".
A resposta e' o `0x22 = 0xFC` (LUT rapido do controlador, parcial mono),
e ele foi implementado (`EPDPARTIAL`, desligado por default) e validado
no QEMU.  Depois de ver o trade-off, **o usuario decidiu manter o grey
full**: "e' bem mais bonito" -- aceita o flash e o 1,22 s em troca dos 4
tons.  O codigo fica como opcao (knob), nao como default.

Como funciona (para quem quiser retomar):

- O controlador aciona um pixel so' quando `old != new` nos dois planos
  de RAM; por isso o partial **nao apaga** os cinzas que nao mudam --
  diferente do que supoe o `docs/ux-design.md` §2.4, nao e' preciso
  redesenhar a regiao em 2 tons.
- Regra de seguranca: parcial so' vale se **todo pixel que mudou** vai
  para preto (0) ou branco (3).  Cinza no *destino* de um pixel que muda
  exige o grey full.  Cinza que nao muda fica no vidro.
- Codificacao: plano novo (0x24) = branco -> 1, preto -> 0; plano velho
  (0x26) = 1 onde nao mudou (old == new, sem acao) e `!novo` onde mudou.
  Escreve-se o frame **inteiro** nos dois planos (96 KB, ~102 ms) porque
  a RAM fora da janela ficaria com a codificacao grey e o LUT mono a
  interpretaria como "mudou".
- Sequencia: `softinit` (reset para ter o LUT mono do OTP), `0x3C=0xC0`
  (border HiZ), planos, `0x21=0x00`, `0x22=0xFC`, `0x20`, e **power-off**
  explicito (`0x22=0x03`) porque o 0xFC deixa a alta tensao ligada.
- Custo estimado: init 30 + varredura 12 + build 46 + envio 102 +
  waveform (~0,6 s, nao medido no silicio) + power-off (~0,14 s) ~ 0,9 s.
- No QEMU o caminho roda (o About do boot vira `part=1`, `off=41us` com
  BUSY=0); no silicio nao foi medido porque a decisao veio antes.

### 61.9 O que fica aberto

Ordenado pelo que ainda pode cair de verdade:

- **LUT de 4 tons customizado** (`0x32`): e' o unico caminho para ~500 ms
  por refresh *mantendo* os cinzas.  O projeto open-x4-epaper usa um LUT
  de 111 bytes nesse controlador para 4 niveis em ~500 ms, mas para outro
  vidro (GDEQ0426T82); afinar LUT no escuro arrisca o painel.  Fica como
  pesquisa de bancada, nao como plano.
- **Modo mono** (`0x22=0xFC`, partial): ~600 ms por refresh, mas o fundo
  cinza do wm (0x77 -> nivel 1) vira preto/branco.  So' faz sentido se o
  usuario aceitar o visual; a decisao e' dele.
- **Partial mono seletivo**: daria para usar o LUT rapido quando *todos*
  os pixels que mudam vao para preto ou branco (ex.: uma janela branca
  sobre a area de outra janela) e cai no grey completo quando algum pixel
  precisa *virar* cinza (fechar janela sobre o fundo).  Precisa do frame
  anterior em memoria e de um criterio por pixel; e' a proxima fronteira
  se o usuario quiser perseguir <1 s em algumas acoes.
- **Flush de composite**: o hook `memlscreenflush` cobre `memlhide`/
  `memlexpose`; se aparecer outro caminho que escreva a imagem da tela
  fora do `memdraw`, ele tambem precisa avisar (o `dstflush` do devdraw
  ja' cobre o desenho direto na tela).  Diagnostico para a proxima vez:
  contar os flushes por origem (desenho x composite) e imprimir no log.
- **`EPDQUIET`**: 100 ms funcionou bem no boot (22 flushes em 485 ms
  viraram um refresh so').  Se uma acao real com toolbar fragmentar (o
  `blast=`/`gmax=` da prof4 responde), 150-250 ms juntam as rajadas ao
  custo de latencia.
- **Clock da CPU**: o `draw=` medido (0,5 s para o cliente inteiro, 22
  flushes) mostra que o desenho NAO e' o gargalo -- o `cpuset(160)` fica
  no codigo como knob (`CPUMHZ=160`), mas nao compensa o risco (PLL/LDO/
  divisores do MSPI) para economizar ~0,25 s.
- **`microdelay()`**: continua em 3,75 us por unidade (a I2C foi validada
  nesse ritmo).  Recalibrar para 1 us e' um round proprio, com os
  sensores na bancada; de quebra destrava o `msec` do `devpointer`
  (§57.9.1).
- **`wave`**: nao ha' mais o que cortar no firmware.  1,22 s medidos no
  BUSY e' o LUT grey do OTP do vidro; `0x1A=67 00` e' o valor do
  fornecedor (capturado do silicio no `panel_log.py`) e nao ha' outro
  valor conhecido para o grey -- trocar o LUT e' o item de bancada acima.

### 61.10 Artefatos

```
inferno-os/os/esp32s3/epd.c        instrumentacao (SYSTIMER, draw/wait/
                                   quiet/init/planes/wave), planar por
                                   tabela, esperas por epdms(), SPI2 com
                                   fallback pelo BUSY
inferno-os/os/esp32s3/clock.c      cpuset(160) opcional (CPUMHZ) +
                                   clockdump() + delay() 1 ms de verdade
inferno-os/os/esp32s3/screen.c     passa o retangulo sujo ao epd (uniao)
inferno-os/os/esp32s3/fns.h        epdmarkdirty(x0,y0,x1,y1), cpuset,
                                   clockdump
inferno-os/os/esp32s3/Makefile     EPDSPI/EPDUS/EPDQUIET/EPDSKIPFILL/
                                   CPUMHZ no .imgconf (epd.o depende dele)
inferno-os/os/esp32s3/main.c       clockdump() no boot, cpuset(CPUMHZ)
include/memlayer.h                 hook memlscreenflush (nil por default)
libmemlayer/lhide.c                chama o hook em memlhide/memlexpose
os/port/devdraw.c                  flush imediato em escrita na tela quando
                                   softscreen==0 (dstflush)
scripts/epdstats.py                resumo dos logs (percentis por fase)
out/flash-inferno-prof1.bin        4 MB, sha256 d88e644c...c54e2fb (so'
                                   instrumentacao; relogio morto)
out/flash-inferno-prof2.bin        4 MB, sha256 ac79b8d0...f24b3fb (relogio
                                   ok, esperas medidas, plano por tabela)
out/flash-inferno-prof3.bin        4 MB, sha256 e1c9c48d...f24b3fb (silencio
                                   de 100 ms de relogio, delay() 1 ms, SPI2)
out/flash-inferno-prof4.bin        prof3 + blast/gmax/g150/g400 (pausas entre
                                   e dentro das rajadas); sem o `blast=` no log
out/flash-inferno-perf.bin         63.1: prof3 + medidores de pausa + hash
                                   por nivel.  sha256 b9ca8798...17c38ff
                                   (bug do composite, ver 61.8.1)
out/flash-inferno-perf2.bin        63.2a: so' o flush no dstflush do devdraw
                                   (sha256 14849b10...471e2)
out/flash-inferno-perf3.bin        63.2: + hook memlscreenflush em
                                   memlhide/memlexpose.
                                   sha256 cb256712...c84f5
out/flash-inferno-perf4.bin        **63.3 (segura)**: silencio adaptativo
                                   (EPDQUIET=200..900), espera contada do fim
                                   do refresh, `qt=` no log.
                                   sha256 b9b6b66e...097e1cc
out/flash-inferno-perf5.bin        63.3 + `CPUMHZ=160` (CPU 160 MHz; MSPI/
                                   APB intocados).  sha256 a3669274...fe02927
out/flash-inferno-perf6.bin        **63.4 (default)**: silencio 150/400 ms
                                   com relaxamento rapido.
                                   sha256 90d2bbb0...657fbb0
out/flash-inferno-perf8.bin        63.4 + `CPUMHZ=160`.
                                   sha256 bcc1a64a...5e1a53b
out/boot-prof1-hardware.log        silicio: 6 refreshes, sem tempos
out/boot-prof2-hardware.log        silicio: wave=1,23 s, total=1,60 s,
                                   bit-bang 337 ms, draw 2,5-3,6 s
out/boot-prof3-hardware.log        silicio: wave=1,22 s, total=1,42 s,
                                   SPI2 (50,9 ms/plano), delay 1 ms
```

Para reproduzir as medidas:

```
python3 scripts/epdstats.py out/boot-prof3-hardware.log
```

Para as variantes de build:

```
make image INITMOD=/dis/wm/wmstart.dis EPDSPI=0          # bit-bang
make image INITMOD=/dis/wm/wmstart.dis EPDQUIET=300      # silencio maior
make image INITMOD=/dis/wm/wmstart.dis CPUMHZ=160        # CPU a 160 MHz
```

## 62. Round 64: o About classico do Inferno no painel

O wm do Sticky tinha, desde o round 59 (§59.4), um "About" **nosso**:
`appl/wm/about.b` com labels de texto ("Inferno no ESP32-S3"), bom para
provar que o Tk do port desenhava.  Este round traz o **About da
distribuicao** -- `appl/wm/about.b` do Inferno 4e, com o banner de
300x207, a versao do `/dev/sysctl` e o `tkclient` -- para o root FS e para
o painel e-ink, junto com a toolbar (§59/§61).  As duas coisas aparecem no
mesmo boot.

### 62.1 O original e o nosso

O arquivo veio do repositorio oficial (`inferno-os/inferno-os`,
`appl/wm/about.b`, 72 linhas) e ficou em `appl/wm/about-orig.b`; o
`appl/wm/about.b` do tree (a nossa versao, 92 linhas) **nao** foi tocado.
O modulo se chama `WmAbout` e so' usa `Sys`, `Draw`, `Tk`, `Tkclient` e
dois recursos externos:

| recurso | uso |
|---|---|
| `/icons/inferno.bit` | `label .b -bitmap @/icons/inferno.bit` (o banner) |
| `/dev/sysctl` | `rf("/dev/sysctl")` -> a versao (`VERSION`) |

A duvida do round anterior ("o `/dev/sysctl` deste port devolve a tabela
de conf inteira") nao se confirmou: `os/port/devcons.c:898` faz
`readstr(offset, buf, n, VERSION)` e `include/version.h` e'
`"Fourth Edition (20151010)"`.  O label classico sai certo e curto:
**"Inferno Fourth Edition (20151010)"** (31 colunas, 270 px com a fonte
padrao do Tk -- e' ele que fixa a largura minima da janela).

O binario, compilado com o limbo do host (o mesmo de todos os `.dis` do
rootimg), tem 1.205 B:

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/wm/about-orig.dis appl/wm/about-orig.b
```

### 62.2 O logo: 300x207 m8 nao cabe, e a face e' cortada em 4 tons

O banner do tree e' um `.bit` **m8** comprimido de 300x207 (21.069 B) com
a paleta padrao do Inferno (`memdefcmap`): fundo preto, a arvore "vita
nuova", o wordmark "inferno" em vermelho (221,0,0) e a face do demonio em
vermelho/laranja.  Tres problemas no Sticky:

1. **geometria**: a janela Tk e' o conteudo + 46 px (titlebar 22 + frame
   2x2 + pack 2x2 + 16 da linha de versao).  Medido no QEMU:
   `!reshape . -1 0 0 314 253` para o banner de 300x207.  Com a toolbar
   nos 32 px de baixo sobram 400x208, entao o banner tem de caber em
   386x162 -- a imagem leva **232x160** (janela 284x206);
2. **4 tons**: o `epd.c` manda para o painel `lvl = v>>6`, ou seja 0, 64,
   128 e 255.  O vermelho do wordmark tem luminancia 66 (`RGB2K`), que
   cai no nivel 1 (cinza escuro) sobre fundo preto -- quase invisivel;
3. **orcamento**: 21.069 B dos 262.144 B das 4 paginas de DROM.

A reducao saiu por um script novo, `scripts/inferno-logo.py`, que
decodifica o `.bit` do tree, aplica o mapa de cinza do painel e regrava um
`.bit` **m8** menor (nada do tree e' alterado):

- cinza = `max(RGB2K, 0.75*max(r,g,b))` -- a luminancia pura apaga o
  wordmark (66) e o valor do canal o estoura (255); a mistura deixa o
  wordmark no nivel 2 (cinza claro), que e' o que aparece no painel;
- posterizacao nos 4 tons do painel e **4 indices da rampa** da paleta:
  `0x00 / 0x55 / 0xAA / 0xFF` (cinza 0 / 85 / 170 / 255 -- exatamente os
  4 niveis depois do `v>>6`);
- sem dithering: Floyd-Steinberg num painel de 4 tons vira chuvisco e as
  letras do wordmark perdem a nitidez.

| variante | tamanho | .bit |
|---|---|---|
| banner inteiro reduzido (a que esta' na imagem) | 232x160 | 3.799 B |
| 1:1, corta a parte de baixo da face | 300x150 | 4.257 B |
| 300x207 a 93% (so' cabe sem a toolbar: janela 292x238) | 278x192 | 5.770 B |
| original do tree | 300x207 | 21.069 B |

O FS **encolheu** 17 KB com a troca (21.069 -> 3.799 B): `rootfs-full.c`
foi de 251.371 B (§60) para 234.699 B, com 27.445 B livres nas 4 paginas.

#### 62.2.1 A armadilha: bitmap com CGrey e' mascara, nao imagem

A primeira tentativa foi um `.bit` **k2** (2 bits/pixel = os 4 tons,
9,3 KB).  Ele carrega sem erro (`cloadmemimage` ok), mas a janela saia
**toda preta**.  A causa esta' no `libtk/label.c:318`:

```c
if(tkchanhastype(img->chan, CGrey))
	draw(i, s, tkgc(e, fgnd), img, ZP);	/* o bitmap e' mascara */
else
	draw(i, s, img, nil, ZP);		/* o bitmap e' a imagem */
```

Um bitmap `k1/k2/k4/k8` (componente CGrey) nao e' desenhado como imagem:
ele e' usado como **mascara** e pintado com a cor de frente do label.  Com
`-bg black` (e fg preta, o default) o resultado e' preto chapado.  So'
`m8` (colormap) ou canais RGB caem no `draw` de imagem -- por isso o
`.bit` reduzido continua **m8**, com 4 indices da rampa.  Vale para
qualquer bitmap de label neste port.

#### 62.2.2 O codificador tem de respeitar a linha

O `.bit` comprimido e' decodificado no **kernel** pelo `cloadmemimage`
(libmemdraw/cload.c), que recusa run de literais ou copia que atravesse a
fronteira de uma linha ("phase error": o buffer da linha enche, ele
retorna -1 e o cliente ve' `flushimage fail: bad writeimage call` com a
imagem preta).  O `scripts/inferno-logo.py` codifica **linha a linha** (a
janela de 1024 B do LZ77 atravessa linhas, mas nenhum run/copia ocupa
bytes de duas linhas) e, ao gravar, rele o arquivo com a mesma checagem do
kernel e compara com o pedido -- foi ela que pegou o bug do match de 3
bytes colado no fim da linha.

### 62.3 Quem sobe o About: a toolbar, nao o wmstart

O wm entrega o papel de **controller** ao **primeiro cliente que entra**
(`wm.b`, no `join`: `allowcontrol`) e a toolbar precisa dele para o
`start control` e para iconificar a janela do console (`task Log`).  Duas
tentativas que nao deram certo:

- `wmstart` com o About como cliente unico: a barra simplesmente nao sobe
  (foi o que o usuario viu: "a barra sumiu");
- um `wmclients` que carregava os dois: o About (1.205 B) entra **antes**
  da toolbar (~11 KB de modulos), rouba o `control` e o `task Log` da
  toolbar cai em "unknown control request" -- a janela do console fica
  mapeada por cima de tudo.  Dava para forcar a ordem com uma espera, mas
  **`Sys->sleep` nao volta neste port**: nao ha' interrupcao de timer
  (`clockinit`/`clockcheck` vazios, nada chama `checkalarms`), entao
  `tsleep` nunca acorda e o thread que dorme fica parado para sempre.

Solucao (deterministica, sem espera): o **`consoleproc` da toolbar** sobe
o About como um cliente a mais, com o mesmo Context de cliente -- o mesmo
padrao que ela ja' usa para a janela de console (`wmlib` faz um `join`
novo para cada toplevel):

```
	spawn consoleproc(ctxt, sync);
	if ((err := <-sync) != nil)
		fatal(err);
	if((about := load Client "/dis/wm/about-orig.dis") != nil)
		spawn about->init(ctxt, "/dis/wm/about-orig.dis" :: nil);
```

Assim a ordem e' a que o wm precisa: toolbar (controller) -> console ->
About.  `wmstart` volta a apontar para `/dis/wm/toolbar.dis` (386 B), e o
About continua a um argumento de distancia:

```
make image INITMOD=/dis/wm/wmstart.dis            # toolbar + About (padrao)
wmstart.dis /dis/wm/about-orig.dis               # so' o About classico
wmstart.dis /dis/wm/about.dis                    # o nosso about minimo
make image INITMOD=/dis/wm/wm.dis                 # wm sem cliente (fallback)
```

### 62.4 O About "desenhado" pelo wm saiu de vez

O `drawabout()` do `wm.b` (round 59) desenhava uma janela de texto direto
na imagem do root, **fora** do sistema de camadas.  Com o About classico
virando cliente, ele era redundante -- e era ele que reaparecia como
**bloco branco** ao fechar a janela do About (o `handlerequest "delete"`
chamava `drawabout()` de novo para "restaurar" o root).

Saíram o `drawabout()`, a chamada no `makescreen()` e a chamada no
`delete`; o root agora e' so' a cor de fundo (`Background` 0x777777) e
quem desenha o About e' o cliente.  `wm.dis`: 13.259 -> 12.462 B.

Quando uma janela de cliente e' removida, o `libmemlayer` repinta a area
com a cor de fundo do root -- nao ha' mais nada desenhado no root para
refazer.  A validacao disso esta' no proprio boot: a janela do console da
toolbar (498x146 em -49,48) e' criada **por cima** do About e logo
deletada (`task Log` -> `delete .`); o dump do framebuffer depois disso
mostra o About inteiro e o fundo limpo.  E a janela do About (284x206)
**nao encosta** na barra (que comeca em y=208), entao fechar o About nao
mexe na barra.

### 62.5 Validacao no QEMU

Imagem final `INITMOD=/dis/wm/wmstart.dis` (`out/boot-about-classic-qemu.log`):

```
rootfs: completo do DROM (115 qids, 234699 bytes, soma 87416a95 ok)
Initial Dis: "/dis/wm/wmstart.dis"
wmstart: wm + /dis/wm/toolbar.dis
wm: join cliente id=0
wm: req id=0 n=13 start control
wm: req id=0 n=33 !reshape . -1 0 208 400 240 exac      # a barra
wm: join cliente id=1
wm: join cliente id=2
wm: req id=2 n=31 !reshape . -1 0 0 284 206 place       # o About
wm: req id=1 n=37 !reshape . -1 -49 48 449 194 ons      # console do Log
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .
epd: r#1 ... lev=0/384000/0/0            # a marca 0xAA da PSRAM
epd: r#2 ... [0 208 400 240]             # a barra
epd: r#3 ... [0 0 284 206]               # o About
epd: r#4 ... [0 48 400 240]              # o delete do console (repinta)
```

Sem `flushimage fail`, sem `!failed to load bitmap`, sem excecao.  O dump
do framebuffer (Ctrl-P, `out/fb-about-classic.png` e a simulacao dos 4
tons em `out/fb-about-classic-panel.png`) mostra, na mesma tela: a janela
**"About Inferno"** classica -- titlebar com o X, o banner e a linha
"Inferno Fourth Edition (20151010)" -- e, no rodape, a toolbar de 32 px
com o icone do start e o botao "Log".

Regressos rodados na mesma arvore:

- shell puro (`make image`, INITMOD default `/dis/sh.dis`): prompt,
  `echo ok-shell` e o `sh: for: ...` de um comando invalido --
  `out/boot-about-shell-qemu.log` (antes destas mudancas) e
  `out/boot-about-close-qemu.log` (ja' com o FS final);
- About sozinho (`wmstart` com o About como cliente, sem toolbar): a
  janela classica ocupa a tela (foi assim que o usuario viu o banner
  completo em 278x192 antes desta rodada);
- o nosso about minimo (`/dis/wm/about.dis`) continua no FS, intacto.

Fica anotado, sem validar: subir o wm **do shell** (`wmstart.dis ...`
digitado no `sh`) travava em `wm: window ok` no teste desta rodada (o
caminho de boot, `INITMOD`, e' o validado; o do §58.1 usava `wm.dis`
direto).  Nao e' usado por esta imagem.

### 62.6 A imagem e o que esperar no Sticky

```
out/flash-inferno-about.bin   4 MB
   sha256  cdf33b93c1e6045f441e183038da8e0072277d011494575d7e8060611b11dd05
kernel.bin   684.464 B  sha256 00a8c50e...948c25b8, entry 0x40378004
   DROM 0x3c400020 + 0x395dc (235.996 B mapeados, 3,6 das 4 paginas)
   IROM 0x42000020 + 0x55aec
   ckimage OK (entry na IRAM, checksum, sha256, congruencia)
FS completo  115 qids / 234.699 B (soma 0x87416a95)
```

Console (Sticky, 115200):

```
wmstart: wm + /dis/wm/toolbar.dis
wm: join cliente id=0
wm: req id=0 n=13 start control
wm: req id=0 n=33 !reshape . -1 0 208 400 240 exac
wm: join cliente id=1
wm: join cliente id=2
wm: req id=2 n=31 !reshape . -1 0 0 284 206 place
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .
sh: cannot open /lib/wmsetup: '/lib' file does not exist    (esperado)
toolbar: menu last index=0
epd: r#N ... (4 refreshes)
```

Painel: a janela About classica (banner + "Inferno Fourth Edition
(20151010)") no alto e a toolbar no rodape, com o icone do start e o
botao "Log".  O toque no start abre o menu (1 item), o X fecha a janela do
About e o fundo volta limpo (cinza do wm, sem bloco branco), e a barra
continua respondendo.  Fechar o Log (botao "Log") desiconifica a janela do
console.

### 62.7 O que fica aberto

- **Menu util**: `/lib/wmsetup` continua faltando (1 item, "shell").  Com
  o About agora sendo um cliente, o caminho natural e' um item "About"
  que rode `/dis/wm/about-orig.dis` -- o shell (`/dis/sh.dis`) ja' esta'
  no FS, falta so' o script.
- **Banner**: a imagem leva o banner inteiro em 232x160.  Sem a toolbar o
  About cabe em 278x192 (93%, `--fit 278 192`); com a barra, 232x160 e' o
  maior que cabe em 208 px de altura.
- **`Sys->sleep`**: nao volta (sem timer no port).  Qualquer codigo Dis
  que dependa de `sleep` trava o thread; se aparecer necessidade, o
  caminho e' ligar um timer (systimer/`checkalarms`) -- hoje o proprio
  `FBDUMPMS` usa laco ocupado por isso.
- **Cores**: no painel de 4 tons o About e' preto/cinza/branco (o
  `#ff5500` da linha de versao cai no nivel 1, cinza 126, e sai legivel
  sobre o preto).  Num painel com mais tons o `.bit` m8 original volta a
  fazer sentido.

### 62.8 Artefatos

```
inferno-os/appl/wm/about-orig.b       72 linhas, About do Inferno 4e (verbatim)
inferno-os/appl/wm/wmstart.b          cliente padrao /dis/wm/toolbar.dis
inferno-os/appl/wm/toolbar.b          sobe o About classico depois do console
inferno-os/appl/wm/wm.b               sem drawabout/splash; root so' com o fundo
scripts/inferno-logo.py               logo do painel: .bit m8 -> 4 tons
rootimg/dis/wm/about-orig.dis         1.205 B (limbo do host)
rootimg/dis/wm/toolbar.dis            10.846 B
rootimg/dis/wm/wm.dis                 12.462 B
rootimg/dis/wm/wmstart.dis            386 B
rootimg/dis/wm/about.dis              1.741 B (o nosso, intacto)
rootimg/icons/inferno.bit             3.799 B (232x160 m8, 4 indices da rampa)
rootfs-full.c                         115 qids, 234.699 B, soma 0x87416a95
out/flash-inferno-about.bin           4 MB, sha256 cdf33b93...1b11dd05
out/boot-about-classic-qemu.log       boot da imagem final
out/boot-about-shell-qemu.log         regressao do shell
out/fb-about-classic.png              framebuffer do Ctrl-P
out/fb-about-classic-panel.png        o mesmo, simulado nos 4 tons do painel
```


## 63. Round 65: o console do kernel na janela do Log e o shell na janela

Dois dos tres pedidos do usuario ("ver os logs do UART na janela do Log" e
"abrir um shell dentro de uma janela") neste round; o teclado virtual fica
para o round dos botoes.  O que entrou:

1. um **anel do console do kernel** de 16 KB (`os/esp32s3/klog.c`) exposto
   como `/dev/log` (dentro do device `#S`, ao lado de rtc/th/imu/scan);
2. a **janela do Log** da toolbar passou a ler `/dev/log` (um thread), com
   o `tk->quote` que faltava e a geometria que cabe no painel (400x204);
3. o **`appl/wm/sh.b`** (o `wm/sh` classico) compilado para
   `/dis/wm/sh.dis` e ligado a um item do menu da barra -- o shell roda
   dentro de uma janela propria, com o teclado do console (UART) chegando
   nele pelo caminho normal do wm (`/dev/keyboard`);
4. **instrumentacao do travamento em runtime** (§64): linha `beat:` a
   cada 5 s com contadores de touch/refresh/desenho e alerta de
   inatividade.

### 63.1 O anel: por que nao deu para reaproveitar o `klogq`

O devcons ja' tem um `klogq` de 128 KB (o `/dev/klog`), mas quem escreve
nele e' so' o `kprint()`; o `print()` (que e' o que os drivers usam) vai
para `screenputs` e daqui para o UART.  Alem disso o `klogq` e' um Queue
com `qread` sem cursor: dois leitores ou um leitor novo nao veem o
historico.  Entao o anel e' proprio:

```
klog.c
  klogputs(s, n)   monta linhas, filtra, publica no anel (chamado por
                   putstrn0 -> consolelogputs, ver 63.2)
  klogread(c, a, n, off)
                   devolve o que houver a partir do cursor, BLOQUEIA se
                   nao ha' nada novo (o "follow" do /dev/log)
  klogwrite(a, n)  injeta bytes sem filtro (echo oi > /dev/log)
  klogstart()      offset absoluto do byte mais antigo do anel
  klogclear()      /dev/logctl "clear"
  klogstat(buf, n) /dev/logctl (leitura): total/oldest/bytes
```

16 KB guardam o boot inteiro (o log de boot sai com ~5 KB) e ~200 linhas
de vida util.  Escrita **nunca** bloqueia: se ninguem le', o mais antigo e'
sobrescrito (e o leitor, se ficar para tras, e' avisado pelo cursor).

**Leitura bloqueante, nao poll.**  Este port nao tem interrupcao de timer
(`clock.c` vazio), entao `Sys->sleep` nao volta (o `tsleep` nunca e'
acordado) -- o pedido original era "poll de 200-500 ms".  Um `read` que
dorme no kernel resolve melhor: o leitor fica em `sleep(&logrend, ...)`,
o `klogputs` faz `wakeup` e o custo em repouso e' zero.  E' o mesmo
mecanismo das filas do devcons.

**O cursor e o wrap.**  O `rread()` do kernel soma o valor devolvido ao
`c->offset` *depois* da chamada do device.  Quando o leitor ficou para tras
mais que o anel, a leitura comeca em `klogstart()`; para o proximo `read`
nao repetir o mesmo trecho, o `klogread` corrige o `c->offset` para o
ponto de onde leu (e o `rread` soma `n` em cima).  Esta' comentado no
lugar -- e' a unica sutileza do device.

### 63.2 O filtro: o que sai do anel (e por que)

O anel guarda **so' o que o kernel imprime** (`print`/`iprint`).  A
escrita dos programas no `/dev/cons` (o `sys->print` do Dis, que vai para
o fd 1) fica de fora por um motivo concreto: um leitor do `/dev/log` que
imprime o que leu se realimenta.  O caso e' o `cat`:

```
cat /dev/log   ->  le 1 KB do anel  ->  escreve no /dev/cons
               ->  putstrn0 -> screenputs -> (se logasse) anel
               ->  a proxima leitura devolve o proprio texto
               ->  ...  (com o anel em 16 KB, 5 copias em 3 s)
```

Antes de fechar isso, o teste no QEMU com `cat /dev/log` deu exatamente
esse laco (o log do console repetiu o dump 5 vezes).  O `putstrn0` ganhou
entao dois ganchos opcionais (declarados no `portfns.h`, definidos no
`devcons.c`, instalados pelo `uart.c`):

| gancho | quem chama | para que |
|---|---|---|
| `consolelogputs` | `putstrn0`, **so'** quando `usewrite == 0` | alimenta o anel com o print do kernel |
| `consoleechoputs` | `echo()` (eco do console) | eco local sem passar pelo anel |

E, dentro do anel, duas familias de linha sao **descartadas**:

| prefixo | por que |
|---|---|
| `epd: r#` | 3 linhas por refresh.  A janela do Log e' um cliente Tk: linha nova -> desenho -> refresh de 1,42 s -> que imprime as 3 linhas -> ... realimentacao infinita |
| `flush#` | idem (o `screen.c` imprime os primeiros flushes) |
| `beat: ` | o heartbeat do §64 e' periodico (5 s): com a janela do Log aberta o painel ficaria refrescando para sempre |

O UART continua vendo **tudo** (o filtro e' so' do anel).  E o `fbdump`
(Ctrl-P) agora desliga o gancho enquanto despeja: sem isso os ~100 KB de
tokens do RLE expulsavam o log de boot do anel e, com a janela aberta,
ela mostrava o proprio dump (foi o que aconteceu no primeiro teste).

### 63.3 A janela do Log: leitor, citacao e geometria

`appl/wm/toolbar.b`, no `consoleproc`:

```
logch := chan of string;
spawn logmon(logch);            # abre /dev/log e le' (bloqueante)
...
for(;;) alt {
	...
	s := <-logch => conouttext(top, s);
}
```

`logmon` comeca no byte mais antigo do anel: abrir a janela depois do boot
mostra o boot.  `conouttext` faz `.cons.t insert end <tk->quote(s)>`,
conta linhas, corta um quarto quando passa de `MAXCONSOLELINES` (1024) e
faz `.cons.t see end; update` (auto-tail).

O `tk->quote` **e' obrigatorio**: as linhas do kernel trazem `{}`, `\` e
`%`, e o `"'"+s` antigo (do `/chan/wmstdout`) quebrava o comando do text.
Na pratica: sem ele, a primeira linha com `[0 0 400 206]` (do epd) mataria
o widget.

Geometria: antes a janela era dimensionada pelo texto (60w x 15w) e saia
**449x194 em x=-49** (metade fora da tela, §61/§62).  Agora:

```
. configure -x 0 -y 0 -width 398 -height 204
```

que o wm transforma em 400x204 em (0,0) -- a area acima da barra (a barra
comeca em y=208), ~11 linhas de 6x13.  O `-L` (novo) deixa a janela
visivel no boot em vez de iconificada (`task Log`); e' o modo do
`/dis/wm/wmlog.dis`.

### 63.4 O shell na janela: `wm/sh` compilado, e quem entrega o teclado

`appl/wm/sh.b` (874 linhas, o `WmSh` do Inferno 4e) compila com o limbo do
host e vai para o rootimg:

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/wm/sh.dis appl/wm/sh.b
```

**15.874 B** na versao do tree; **16.014 B** com os defaults do painel
(abaixo).  Ele e' autossuficiente: cria uma janela Tk com o texto e roda
`/dis/sh.dis` num thread com o `/dev/cons` **dele** (`file2chan` em
`/chan/cons.PID`, o mesmo padrao do `wm/sh` original).  O `plumbmsg` e o
`workdir` nao existem no FS: o `load` devolve nil e o cliente segue sem
plumbing (`plumbed = 0`).

O item de menu **ja' existia**: o `defaultscript` da toolbar (usado porque
`/lib/wmsetup` nao existe) cria `menu shell {{autoload=std; load
$autoload; pctl newpgrp; wm/sh}&}`.  Faltava so' o `.dis` existir.

**De onde vem o teclado.**  A primeira tentativa foi um thread no `wm/sh`
lendo `/dev/cons` (modo cozido) e injetando as linhas no widget.  Nao
funciona com o wm no ar: o `wmlib` ja' tem um `kbdproc` que abre
`/dev/keyboard` (raw) para alimentar o teclado do wm, e quem le'/consome a
fila do console e' ele.  O caminho certo -- e o que ficou -- e' o classico:

```
UART -> uartpoll -> kbdq -> /dev/keyboard (raw)
     -> wmlib kbdproc -> wm.kbd -> kbdfocus.kbd -> cliente
     -> tkclient -> top.ctxt.kbd -> WmSh "keys" -> widget -> /dev/cons do shell
```

ou seja: **digitar no console e' digitar na janela que tem o foco**.  O
`wm/sh` chama `startinput(t, "ptr"::"kbd")`, e o wm entrega o foco a quem
pede por ultimo (§62.3 reclamava disso; aqui e' o que queremos).  Ao abrir
o Log pelo botao da barra o foco vai para a janela do Log (o `deiconify`
manda `kbdfocus 1`); um toque na janela do shell devolve o foco.

Nada de `serialmon` no `sh.b` (foi removido).  O que ficou de la':

- **defaults de tamanho**: `-w`/`-h` ausentes viram 396x196 em (2,2) -- a
  janela do `wm/sh` nasce 390x~300 e cobriria a barra;
- **`consoleecho` no kernel** (ver 63.2): o `echo()` do devcons nao escreve
  nada em modo raw, e com o wm no ar o `kbd.raw` esta' ligado; o
  `consoleecho` (chamado pelo `uartpoll`) manda o caractere digitado para
  o UART **sempre**, pelo `consoleechoputs` (fora do anel).  Sem isso o
  operador do console digita "as cegas" quando o wm esta' no ar -- antes
  deste round o eco so' existia no shell puro (o `uartpoll` enche a fila
  direto, sem passar pelo `kbdputc`).

### 63.5 Dois modos de boot a mais (e a imagem padrao)

A toolbar ganhou duas opcoes e o rootimg dois INITMODs alternativos:

| opcao | efeito |
|---|---|
| `-L` | janela do Log **visivel** no boot (sem `task Log`) |
| `-S` | sobe `/dis/wm/sh.dis` (shell na janela) junto com a barra |

```
make image INITMOD=/dis/wm/wmstart.dis   # padrao: About + barra, Log no botao, shell no menu
make image INITMOD=/dis/wm/wmlog.dis     # barra + Log aberto (ver o boot)
make image INITMOD=/dis/wm/wmsh.dis      # barra + shell na janela (terminal no boot)
```

`wmlog.dis` (371 B) e `wmsh.dis` (373 B) sao cascas de 15 linhas que
chamam `wm->init(ctxt, "wm" :: "/dis/wm/toolbar.dis" :: "-L"|"-S" :: nil)`
-- o mesmo caminho do `wmstart`, so' com argv.

### 63.6 O espaco: 10.140 B livres (de 262.144)

> **Nota (round 72)**: nesta arvore o §63.6 e' o espaco do FS (o
> §63.6 do repo da sessao de botoes e' o Power/latch).  O latch de
> energia do Sticky (`PWR_HOLD`=GPIO45, `PWR_LOCK`=GPIO46, U3
> 74AHC1G79) e o wake do GT911 em ocioso estao no **§71**.

O FS completo passou de 115 qids / 234.699 B (§62) para **118 qids /
254.167 B** (soma 0x636c02b9):

| item | bytes |
|---|---|
| `dis/wm/sh.dis` | 16.014 |
| `dis/wm/toolbar.dis` (10.846 ->) | 13.556 (+2.710: leitor do log, geometria, opcoes, rolagem/§65) |
| `dis/wm/wmlog.dis` | 371 |
| `dis/wm/wmsh.dis` | 373 |
| livre nas 4 paginas do DROM | **7.977** |

O DROM mapeado ficou em `0x3ecc4` (257.220 B), 3,93 das 4 paginas: o
`.dromro` nao tem so' os 254.167 B do FS, tem tambem as tabelas
`fullroottab`/`fullrootdata` (~2,8 KB) que o `rootsel.c` copia para a RAM
no boot.  **Nao foi preciso cortar fonte nem icone**, mas a folga de
pagina caiu para **4.924 B** (a de FS e' 7.977 B) -- o proximo round que
 acrescentar modulo ao rootimg precisa olhar as duas.  O kernel perdeu
16 KB de DRAM para o anel (o boot imprime 224 KB livres em vez de 240 KB);
os pools do Dis continuam com 8 MB de PSRAM.

### 63.7 O que o QEMU mostrou

Boot padrao (`wmstart`, `out/boot-log-qemu.log`): a sequencia do §62
inteira, com o Log criado e iconificado, e o anel com o boot:

```
rootfs: completo do DROM (118 qids, 252009 bytes, soma 8aa2b695 ok)
beat: inicio (periodo 5s, alerta de inatividade 10s, memoria dos pools)
wm: join cliente id=0 ... id=2 (About)
wm: req id=1 n=34 !reshape . -1 0 0 402 206 onscre
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .
```

(`delete .` e' o `tkdestroywinimage` do toplevel ao `unmap` do `task`; o
texto inserido enquanto a janela esta' desligada vive no widget e e'
redesenhado no `map` -- o dump do `wmlog` mostra isso.)

`wmlog` (`out/boot-logwin-qemu.log` + `out/fb-logwin.png`): a janela do Log
com o console do kernel (as linhas do boot, auto-tail no fim) e a barra
embaixo -- **sem** as linhas `epd: r#`/`flush#`/`beat:` no widget.

`wmsh` (`out/boot-shell-qemu.log` + `out/fb-shell.png`): a janela "Shell"
com o prompt `;`, `echo hello` executado (`hello` na janela) e
`ls /dis/wm` respondendo `sh: ls: './ls' file does not exist` -- o FS
deste port nao tem `ls` (tem `cat`, `echo`, `hello`, `sh`, `wm/*`).  O
`> /dev/cons` de dentro da janela nao aparece no UART de proposito: ali o
`/dev/cons` do shell e' o canal do `wm/sh`, nao o console.

### 63.8 No Sticky: o que esperar

Imagem padrao (`out/flash-inferno-log.bin`): igual ao §62 no boot (About +
barra), e:

1. **toque em "Log"** (botao da barra): a janela de 400x204 aparece com o
   console do kernel desde o boot (psram, cpu, drom, rootfs, epd, touch,
   i2c, sensores).  Toque no X fecha; o botao "Log" reabre.  Enquanto ela
   estiver aberta, cada linha nova do kernel custa **1 refresh** (e' o
   preco de um log ao vivo num painel de 1,42 s); as linhas por refresh do
   epd e o heartbeat ficam de fora justamente para nao realimentar.
2. **toque no start -> "shell"**: a janela "Shell" (396x196 em 2,2) abre
   com o prompt `;`.  Digite no console (UART) -- o caractere e' ecoado no
   console e vai para a janela com foco; `Enter` executa.  O FS nao tem
   `ls`/`wc`: use `echo oi`, `hello`, `cat /dev/sysctl`, `cat /dev/logctl`
   (o `cat /dev/log` e' follow e nao volta).  O `> /dev/cons` de dentro
   dela escreve na janela (e' o cons do shell), nao no UART.
3. o botao "Shell" (e o "Log") aparecem na barra como tarefas: tocar
   desiconifica.

Imagem alternativa (`out/flash-inferno-log-shell.bin`, INITMOD=`wmsh`):
sobe direto com a janela do shell (o About fica atras).  E' o modo mais
rapido de testar a entrada pelo console: os primeiros 20-40 s sao o boot,
depois e' so' digitar.

Imagem alternativa (`out/flash-inferno-log-logwin.bin`, INITMOD=`wmlog`):
sobe com a janela do Log aberta (sem About) -- serve para ler o boot sem
tocar na tela.

### 63.9 O que fica aberto

- **Teclado virtual**: o caminho de entrada e' o `/dev/keyboard` do
  wmlib; um teclado na tela so' precisa injetar caracteres no cliente com
  foco (ou um `/chan/wmkbd` servido pela toolbar e lido pelo `wm/sh`).  O
  `sh.b` nao tem mais leitor de console proprio, entao o teclado virtual
  entra sem mexer no shell.
- **Foco**: abrir o Log rouba o foco do shell (o `deiconify` manda
  `kbdfocus 1`).  Tocar na janela do shell devolve.  Se incomodar, o
  `deiconify` pode nao pedir foco quando quem esta' na frente e' um
  cliente com `kbd`.
- **`cat /dev/log`**: e' um follow (bloqueia no fim); o anel tem 16 KB e
  o `cat` nao volta.  Para uma foto: `cat /dev/logctl` (total/oldest) ou
  ler de um programa que pare depois do primeiro `read`.
- **Throttle do Log**: o design do `ux-design.md` §7.2 pedia 1 refresh a
  cada 1,5 s com contador de linhas novas; sem timer nao da' para
  implementar o throttle por tempo.  Hoje quem coalesce e' a janela de
  silencio do epd (100 ms): uma rajada de linhas vira um refresh, mas
  linhas espalhadas custam um cada.
- **`-L` e o About**: com o Log visivel no boot as duas janelas se
  cobrem; por isso `-L` nao e' o padrao (o `wmlog` e' ferramenta de
  diagnostico).

### 63.10 Artefatos

```
inferno-os/os/esp32s3/klog.c          anel do console (16 KB) + filtro + /dev/log
inferno-os/os/esp32s3/beat.c          instrumentacao do travamento (§64)
inferno-os/os/esp32s3/devsensors.c    /dev/log e /dev/logctl dentro do #S
inferno-os/os/esp32s3/uart.c          consolelogputs/consoleechoputs + beatcheck
inferno-os/os/esp32s3/screen.c        fbdump fora do anel do log
inferno-os/os/esp32s3/epd.c           beatrefresh() (uma linha)
inferno-os/os/esp32s3/main.c          beatstart() (o bind do #S ja' existia)
inferno-os/os/esp32s3/fns.h           prototipos de klog/beat
inferno-os/os/esp32s3/Makefile        klog.o/beat.o, BEAT no .imgconf
inferno-os/os/port/devcons.c          ganchos consolelogputs/consoleechoputs
inferno-os/os/port/devpointer.c       contadores ev/rd
inferno-os/os/port/devdraw.c          contador draw
inferno-os/os/port/portfns.h          os ganchos
inferno-os/appl/wm/toolbar.b          leitor do /dev/log, geometria, -L/-S
inferno-os/appl/wm/sh.b               defaults 396x196 (o resto e' o 4e)
inferno-os/appl/wm/wmlog.b            INITMOD: barra + Log aberto
inferno-os/appl/wm/wmsh.b             INITMOD: barra + shell na janela
rootimg/dis/wm/toolbar.dis            11.398 B
rootimg/dis/wm/sh.dis                 16.014 B
rootimg/dis/wm/wmlog.dis              371 B
rootimg/dis/wm/wmsh.dis               373 B
rootfs-full.c                         118 qids, 254.167 B, soma 0x636c02b9
out/flash-inferno-log.bin            16 MB, sha256 11469673...47f1a1 (padrao)
out/flash-inferno-log-logwin.bin     16 MB, sha256 c171391d...c1001a
out/flash-inferno-log-shell.bin      16 MB, sha256 908dbc24...a5c2cc
out/kernel-inferno-log.bin            455.456 B (app; entry 0x40378004)
out/kernel-inferno-log-logwin.bin     455.440 B
out/kernel-inferno-log-shell.bin      455.440 B
out/log65-boot-qemu.log               boot da imagem padrao (QEMU, 16 MB)
out/log65-logwin-qemu.log             boot + janela do Log aberta (-L)
out/log65-scroll-qemu.log             Log rolado 2 paginas + dump
out/log65-pending-qemu.log            historico + "fim (2 novas)" + dump
out/log65-shell-qemu.log              boot + shell na janela (-S) + dump
out/fb-logwin.png                     framebuffer do dump do Log (fim)
out/fb-logwin-scroll.png              o Log rolado (2 paginas) + botao "fim"
out/fb-logwin-pending.png             o Log no historico + "fim (2 novas)"
out/fb-shell.png                      framebuffer do dump do shell
```

## 64. Round 65 (cont.): instrumentacao do travamento em runtime

O Sticky trava depois de algum tempo de uso (o touch para de responder; o
boot e' sempre limpo).  Este round nao tenta consertar: coloca no console o
que falta para saber *onde* travou.  `os/esp32s3/beat.c`.

### 64.1 A batida pega carona no kproc do console

Sem interrupcao de timer, um kproc novo que "acorda a cada 5 s" e' mais um
laco de `delay()` disputando a CPU -- e o refresh do painel (§61) e' o que
paga.  Entao o `beatcheck()` e' chamado pelo **uartkproc** (que ja' roda a
cada ~2 ms) e le' o SYSTIMER (o mesmo do epd, ja' ligado no `epdinit`) a
cada 32 voltas (~64 ms).  Se o console parar, o texto abaixo para junto --
e isso ja' e' o sintoma de kernel travado.

```
beat: 12 ev=340 rd=338 poll=8123 ref=9 draw=2210 mem=6123KB/412 idle=2s
```

| campo | o que e' | onde e' contado |
|---|---|---|
| `beat` | numero da batida (cada ~5 s) | beat.c |
| `ev` | eventos de touch/ponteiro injetados | `mousetrack` (devpointer.c) |
| `rd` | leituras de `/dev/pointer` servidas ao wm | `pointerread` (devpointer.c) |
| `poll` | polls do GT911 que responderam (~50/s) | `touchkproc` (touch.c) |
| `ref` | refreshes do painel | `epd.c` (uma linha, ao lado do `epdn++`) |
| `draw` | escritas no `/dev/draw` (wm/Tk desenhando) | `drawwrite` (devdraw.c) |
| `mem` | KB comprometidos pelos pools / blocos vivos | `poolread()` |
| `idle` | segundos desde a ultima atividade (qualquer contador acima) | beat.c |

**Como ler o diagnostico:**

| sintoma | conclusao |
|---|---|
| as linhas `beat:` **continuam** e `idle` cresce, `ev/rd/ref/draw` parados | o kernel e o console estao vivos; o caminho de entrada/desenho parou |
| `ev` cresce mas `rd` nao | o touch entrega eventos e o wm **nao os le** (wm/Dis travado) |
| `ev` e `rd` crescem, `ref` nao | o wm consumiu e nao chegou a desenhar/refrescar (Tk/epd) |
| `poll` cresce e `ev` nao | o GT911 esta' sendo lido e **nao reporta** toque (baseline/dedo/IRQ) |
| `poll` parado (e `ev`/`rd` tambem) | o kproc do touch parou (I2C preso) ou o touch foi desligado (`touchok=0`) |
| `ev` parado (e `rd` tambem) | o touch parou de produzir eventos (GT911/I2C) ou ninguem pediu |
| as linhas `beat:` **param** | o kernel nao esta' rodando (ou o console morreu); ver o proximo item |
| `beat: ALERTA o laco do console ficou Ns sem rodar` | o kernel **esteve** preso por N s e voltou: a instrumentacao pegou o buraco |

`idle` e' derivado dos contadores de **atividade** (o `beatcheck` compara
com a amostra anterior), entao os caminhos quentes so' fazem `++` -- nada
de ler relogio por evento.  `poll` fica de fora da conta de atividade de
proposito (acontece ~50x/s mesmo sem dedo: se contasse, o `idle` nunca
passaria de zero).

### 64.2 Os alertas

- **Inatividade**: passando de **10 s** sem atividade nenhuma sai
  ```
  beat: ALERTA sem atividade ha 12s (ev=.. rd=.. ref=.. draw=..)
  ```
  uma vez por episodio (repetido a cada 5 min se continuar parado); quando
  a atividade volta, `beat: atividade retomada (...)`.  Num aparelho
  parado isso e' o normal -- o que importa e' o `beat:` seguinte continuar
  saindo.
- **Buraco no laco**: se o intervalo entre duas batidas passar de 15 s, a
  batida seguinte denuncia antes de imprimir a linha normal:
  ```
  beat: ALERTA o laco do console ficou 31s sem rodar (era 5s) ...
  ```
  Este e' o "watchdog de software" pedido: nao reseta nada, so' registra.
  (Um watchdog em kproc separado nao ajudaria: o escalonador e'
  cooperativo; se um kproc gira sem `sched()`, todos param juntos.)

### 64.3 Custo e como desligar

- o `beatcheck` le' o SYSTIMER ~16 vezes por segundo (UPDATE/VALID); a
  linha sai a cada 5 s (~100 caracteres no UART).  Nada de kproc novo.
- `make image BEAT=0` tira as linhas (o codigo fica, sem imprimir);
  `BEAT` entra no `.imgconf`, entao trocar a opcao recompila o `beat.o`.
- as linhas `beat:` **nao entram no anel do `/dev/log`** (sao periodicas;
  com a janela do Log aberta o painel ficaria refrescando de 5 em 5 s).
  O console (UART) tem tudo.

### 64.4 Validacao no QEMU (contadores)

Duas provas de que os contadores contam o que devem:

- boot sem toque: `beat: 3 ev=0 rd=0 poll=0 ref=3 draw=262 ...` -- tudo
  parado, como esperado (no QEMU o GT911 nao existe, `touchok=0`, entao
  `poll` fica 0);
- `make image INITMOD=/dis/wm/wmsh.dis TOUCHTEST=1` (injecao sintetica de
  ponteiro, ver main.c): `beat: 1 ev=6 rd=2 poll=0 ref=1 draw=28 ...` --
  os 5 pontos do arrasto + o release viram `ev=6`, e o wm leu 2 deles
  (`rd=2`).  O `draw`/`ref` sobem quando o wm desenha/refresca.

No Sticky, com o GT911 respondendo, `poll` sobe ~50/s (sao os polls de
20 ms); `ev/rd` sobem a cada toque que o wm consome.

### 64.5 O que esperar no console do Sticky (imagem instrumentada)

Depois do boot (`beat: inicio`), uma linha a cada ~5 s (com o GT911 no
barramento o `poll` anda ~250 por batida):

```
beat: 1 ev=0 rd=0 poll=0 ref=2 draw=43 mem=500KB/2742 idle=0s
beat: 2 ev=0 rd=0 poll=0 ref=3 draw=262 mem=764KB/3630 idle=5s
beat: ALERTA sem atividade ha 10s (ev=0 rd=0 poll=0 ref=3 draw=262)
...
```

Ao tocar na tela: `ev` e `rd` sobem juntos, `draw` sobe, `ref` sobe (o
refresh); depois de ~10 s parado, o ALERTA de inatividade, e
`atividade retomada` no toque seguinte.  Na hora do travamento o ultimo
`beat:` antes do silencio (ou o `ALERTA ... ficou Ns sem rodar`) diz qual
contador congelou.

### 61.11 Travamento em runtime (63.4): o console sem teto

Depois de minutos de uso, o Sticky travou (touch parou, sem excecao) e a
ultima linha do console saiu **truncada** (`epd: r#6 gen=87 dirty`).  O
sintoma aponta para o *ultimo print*: o FIFO do UART drena sozinho, entao
uma linha pela metade = a CPU parou dentro do `print`.

O epd sempre teve teto em todas as esperas de BUSY/SPI/`epdms`.  O que
**nao** tinha teto era o console:

```c
void uartputc(int c)
{
	while(((STATUS>>16) & 0x3ff) >= 0x7e)	/* FIFO TX cheia */
		;				/* SEM limite */
	FIFO = c & 0xff;
	usbputc(c);
}
```

Se o TX do UART para de drenar (FIFO travada, leitura de STATUS ruim,
CTS), **qualquer `print` congela o kernel** -- e como o USB-Serial/JTAG e'
escrito *depois* do UART, o log no USB para junto, truncado.  Correcao:
`usbputc()` primeiro e o UART com teto (byte perdido em vez de kernel
travado).

Blindagem que entrou junto:

1. **Teto curto no epd**: init 1 s (fills medem ~16 ms) e waveform 3 s
   (o grey mede 1,22 s); era 15 s.
2. **`epdabort` + watchdog**: `epdwatch()` roda no laco do kproc do
   console (o mesmo do `beat.c`, a cada ~2 ms).  Refresh parado >6 s numa
   fase -> `epd: WATCHDOG fase=... ha ... ms; abortando`, e todas as
   esperas do epd checam `epdabort`.  Depois de 2 refreshes abortados o
   painel e' desligado (`epdok=0`) e o wm/touch/shell continuam: perder o
   painel e' melhor que congelar o aparelho.
   **Cuidado que a primeira versao nao teve**: `sleep` (kproc parado
   esperando `flushmemscreen`), `silence` (espera de silencio, que dura
   enquanto o cliente desenha) e `idle` podem ficar paradas por minutos
   legitimamente.  Elas nao sao vigiadas (`epdphase <= PH_QUIET` sai fora)
   e o aviso e' limitado a 1 linha a cada 5 s com contador de episodios.
   No silicio a versao anterior disparava 19 linhas/s de
   `WATCHDOG fase=sleep ha 6003959 ms`.
3. **`epdphase`** (idle/sleep/silence/hash/init/planes/update/wave/
   poweroff/log) no log do watchdog, para saber onde parou.
4. **Retangulo sujo saneado** em `epdmarkdirty`: rect vazio e' ignorado
   em silencio (o wm manda isso no `drawflush`), fora da tela e'
   clampado e logado.

Sobre o gatilho (o botao maximizar): o `!reshape .m 1 0 190 51 208` do log
**nao** e' o botao -- `.m` e' o menu start da toolbar abrindo em
(0,190)-(51,208), logo acima da barra.  O botao (`.Wm_t.m`) mandava
`size`, que virava `!size` e prendia o `wm` no `sizewin` esperando o
proximo toque; a correcao esta' no §66.  O `beat.c` (outra sessao) da' o
diagnostico complementar: se o laco do console parar de rodar, a CPU
estava presa; se continuar, os processos e' que estavam bloqueados.

Artefato: `out/flash-inferno-perf9.bin`, sha256
`76049368...1b454c` (app `6983f151...d12a39`).


## 65. Round 66: rolagem, teclas e auto-tail na janela do Log

O usuario esta' vendo o console na janela do Log no silicio e pediu para
**rolar** o historico.  Tres coisas, na ordem pedida: barra de rolagem com
alvo de toque, teclas de rolagem e auto-tail que nao atropela quem esta'
lendo o passado.

### 65.1 A barra: 32 px sem tocar no libtk

A janela do Log ja' tinha `scrollbar` + `-yscrollcommand`, mas o 4e
dimensiona a barra vertical em `Triangle + 2*borderwidth` = **12 px**
(`libtk/scrol.c: tkinitscroll`) -- 2,1 mm, metade do alvo de toque do
`ux-design.md` (>= 32 px).  Nao foi preciso mexer no libtk: o `-width` e'
uma opcao **generica** de todo widget (`tkgeneric`, `OPTsize`, que escreve
`tk->req.width`) e o `tkinitscroll` so' poe o default quando `req.width == 0`:

```
scrollbar .cons.scroll -width 32 -command {send scroll t}
```

E os elementos escalam junto: `tkvscroll` calcula
`triangle = tk->act.width - Elembw`, entao as setas da barra viram ~30x30
(tap = 1 linha, autorepeat enquanto segura) e o trilho (tap = 1 pagina)
tambem fica com 30 px de largura.  O *thumb* e' proporcional ao texto (com
~200 linhas ele fica pequeno), mas o trilho e as setas cobrem o toque.

### 65.2 Quem aplica a rolagem: o cliente, nao o Tk

O `-command`/`-yscrollcommand` falam com o cliente pelo padrao do `wm/sh`
(§62, o mesmo do `WmSh`):

```
scrollbar ... -command {send scroll t}          # toque -> "t moveto 0.5"
text ... -yscrollcommand {send scroll s}        # texto -> "s 0.95 1.0"
```

e no laco do consoleproc:

```
sc := <-scrollch =>
	conscroll(top, sc);      # 't' -> .cons.t yview <args>
	                         # 's' -> .cons.scroll set <args>
```

O `send` do Tk e' **bufferizado** (`tktolimbo` -> `csendalt(..., TkMaxmsgs)`),
entao ele nunca trava dentro de um `tk->cmd` -- o risco de deadlock que
parece existir (o cliente esta' *dentro* do comando que dispara o send) nao
existe; e' o mesmo caminho que o `WmSh` ja' usava.

### 65.3 As teclas: grab no toplevel e as runas de view

Duas descobertas no caminho:

1. **sem grab de teclado o Tk descarta tudo**: `Tk_keyboard` entrega a
   `t->ctxt->tkkeygrab` e volta se ele for nil.  A janela do Log nunca
   chamou `focus`, entao digitar nela nao fazia nada.  O grab vai para o
   **toplevel** (`focus .`) e nao para o texto (`.cons.t`): se fosse o
   texto, os caracteres digitados entrariam no log (o text widget insere
   qualquer tecla imprimivel).
2. **a sequencia do `bind` precisa nomear o evento**: `bind . <u> {...}`
   da' `!bad event sequence`; o certo e' `bind . <Key-u> {...}`.  Para as
   setas, a tecla e' uma **runa** de `keyboard.m` (`Spec|0x10`):

   | tecla | runa | acao |
   |---|---|---|
   | Up | `0xe002` | 1 linha acima |
   | Down | `0xe003` | 1 linha abaixo |
   | Pgup | `0xe006` | 1 pagina acima |
   | Pgdown | `0xe007` | 1 pagina abaixo |
   | Home | `0xe000` | topo do historico |
   | End | `0xe001` | fim |

   O `bind` recebe a runa em UTF-8 (`sys->char2byte`), gerada em Limbo
   (`conbindkeys`/`runestr`).  Alem delas ficaram os atalhos de uma tecla
   so' **u/d/p/n/h/e** -- sao o caminho de teste pelo console, que entrega
   **bytes** e nao runas (o `kbdproc` do wmlib manda `int s[j]` por byte,
   entao uma seta UTF-8 chegaria como tres teclas).

E' o mesmo valor que os botoes (GPIO4/5/6) vao injetar: o `wm.b` ja' tem o
canal `fakekbd` (`c := int <-fakekbd => kbdfocus.kbd <-= c`), entao ligar
os botoes e' traduzir `up`/`down` do `/dev/buttons` em `Up`/`Down` ali --
a janela do Log ja' responde.

### 65.4 Auto-tail: nao pular para o fim quando o usuario esta' lendo

Estado no cliente (tres inteiros):

```
conatend     1 = acompanhando o fim (auto-scroll)
conpending   linhas que chegaram enquanto o usuario esta' no historico
conmore      1 = o botao "fim" esta' na tela
```

- `conouttext`: `conatend` -> `.cons.t see end`; senao, `conpending += n`
  e so' o botao e' atualizado (o texto novo entra fora da tela).
- `conscroll`: depois de qualquer rolagem, se `conatendf(top)` (a ultima
  fracao do `yview` e' `1.0`) volta ao auto-tail e tira o botao; senao
  entra o botao.
- O botao e' um `button .cons.more` de **largura toda** (400x~20) na base
  da janela, com o texto `fim (N novas)`; o `pack` dele e' feito e
  desfeito (nao fica um botao morto ocupando 20 px do painel).
- Tocar nele manda `send scroll e` -> `yview moveto 1.0` -> volta ao fim.

Custo no painel: enquanto o usuario esta' no historico, inserir texto **nao
muda pixel na tela** (o epd compara o nivel dos pixels e pula o refresh),
entao o unico custo por linha nova e' o texto do botao.  Uma rajada de
linhas cai na janela de silencio de 100 ms do epd e vira um refresh so'.

### 65.5 Validado no QEMU

Tres roteiros, todos com `INITMOD=/dis/wm/wmlog.dis` (janela do Log
aberta e com o foco de teclado):

1. **duas paginas para cima** (`pp` no console) + Ctrl-P
   (`out/fb-logwin-scroll.png`): a janela mostra as linhas *antigas* do
   boot (touch/i2c), a barra de 32 px com o thumb no meio e o botao "fim"
   na base;
2. **contador** (`out/fb-logwin-pending.png`, build de teste com o filtro
   do `beat:` desligado para haver linha nova durante o teste): com a
   janela parada no historico e o kernel imprimindo, o botao vira
   **"fim (2 novas)"** -- o texto novo nao mexeu na vista;
3. **regressao do boot** (`out/boot-log-qemu.log`): a sequencia do §62
   (About + barra + Log iconificado) e o `beat:` do §64, sem erro de Tk
   (`bind . <u>` sem `Key-` deu `!bad event sequence` no primeiro teste --
   registrado aqui como a armadilha).

### 65.6 O que fica aberto

- **Autorepeat da barra**: segurar a seta da barra usa o `tkrepeat` do
  libtk, que cria um kproc ("autorepeat") e dorme em `tsleep` -- sem
  interrupcao de timer ele nunca acorda.  O primeiro toque numa seta
  deixa **um** kproc parado (harmless: o toque em si rola 1 linha; os
  toques seguintes reusam o mesmo).  Com `conf.nproc = 16` isso e' um
  proc a menos; se incomodar, o caminho e' um timer de verdade (o mesmo
  que falta para `Sys->sleep`).
- **Rolagem por toque no texto** (arrastar o dedo no texto): nao; o
  `text` do libtk nao tem binding de arrasto para rolar.
- **Indicador de "ha' historico acima"**: o botao so' aparece quando o
  usuario esta' no historico; o topo do historico e' o `Home`/barra.

## 66. Round 67: maximizar/restaurar (wm + titlebar)

O botao □ da titlebar Tk **nao maximizava**: ele mandava `size`, o
`tkclient` traduzia para `!size`, e o `wm` entrava no `sizewin` (arrasto
interativo) esperando o *proximo* toque.  O "as vezes fica preso" era o
`wm` parado nesse laco.  O `!reshape .m 1 0 190 51 208` que apareceu no
log anterior **nao** e' o botao: `.m` e' o menu start da toolbar abrindo
em (0,190)-(51,208), logo acima da barra (a correcao da leitura esta' no
§61.11).

### 66.1 Estado e protocolo no `wm.b`

O wm guarda, por `(cliente, tag)`, o retangulo de antes do max:

```
Maxstate: adt { id: int; tag: string; r: Rect; };
maxstates: list of ref Maxstate;
```

Fica no `wm.b` (nao no `Client` do `wmsrv`) para nao mudar o modulo
compartilhado.  O estado sobrevive a `raise` e a `!reshape`; quando a tela
do wm muda de tamanho, o `reshaped()` reescala o rect salvo junto com as
janelas.  `delete <tag>` e a saida do cliente removem o estado.

O protocolo usa o prefixo `!`, que e' o que faz o `wmlib`/`tkclient`
lerem a imagem nova:

| pedido | efeito |
|---|---|
| `!max tag reqid` | **alterna**: restaurada -> guarda o rect e maximiza; maximizada -> restaura |
| `!unmax tag reqid` | restaura (idempotente) |
| `!reshape tag reqid ... max` | compatibilidade: maximiza guardando o rect |
| `!reshape tag reqid ... unmax` | compatibilidade: restaura |

O alvo do max e' `screen.image.r` **menos a barra fixa**: 400x208 no
Sticky (`Bar: con 32`, ux-design §3.2/§5.4).  A barra continua visivel e
tocavel; sem isso o max esconderia a toolbar e nao haveria como voltar.

`onscreen` e `place` tambem passaram a encaixar na area acima da barra
(`fitrect`/`newrect` com `maxrect()`); era por isso que o About de
284x210 encostava 2 px na barra.  Agora ele fica 284x208 e o `epd` reporta
a area suja `[0 0 400 208]`.  O `dragwin` limita o arrasto a mesma area.

### 66.2 Retangulo invalido nao derruba nem trava

`sanitizerect()` roda em todo `reshape()`: canonicaliza, garante no
minimo 1x1, limita o tamanho ao da tela e encaixa a origem (sem
`min+1` que estoure com `int` no limite).  O pedido continua recebendo
uma imagem, entao o cliente nao fica preso no `recvimage`.  O `sizewin`
(do `!size` antigo) agora devolve `too late` quando `buttons == 0`, em
vez de esperar o proximo toque para sempre.

### 66.3 Titlebar e cliente

- `appl/lib/titlebar.b`: o botao `.Wm_t.m` manda `max` (nao `size`);
  todos os botoes ficaram **32x24** de alvo (`-width 30 -height 22` + 1 de
  borda).  A altura e' 24 porque a titlebar e' 24 (§5.1); a largura de 32
  e' o que o pedido do usuario queria e reduz o erro de toque sem mexer no
  chrome.  O glifo de 16 continua centrado.
- `appl/wm/about-orig.b` e `appl/wm/about.b`: o About passou de `buts=0`
  (so' o X) para `Tkclient->Resize`, ou seja, ganhou o □.  Era por isso
  que no silicio o usuario tocava onde esperava o □ e "nada acontecia":
  a janela visivel era o About, que nao tinha botao de maximizar.
- `appl/lib/tkclient.b`: `max` -> `!max . -1` e `unmax` -> `!unmax . -1`
  (o tag principal de um toplevel Tk e' `"."`).  O cliente lembra se a
  janela esta' maximizada: o primeiro clique manda `max`, o segundo manda
  `unmax`; o wm tambem alterna se receber `max` de novo.

### 66.4 Validado no QEMU

Teste de regressao `maxtest` (fora da imagem final): cria uma janela Tk
normal, aciona o botao pelo proprio Tk (`.Wm_t.m invoke`) e faz
max/restore/reshape/rect invalido/raise/delete.  Log
`out/maxtest-qemu3.log`:

```
maxtest: inicial geom=0 0 242 122 botao-m=168 2 192 26 titlebar=1 1 241 27
maxtest: max1 ctl=max
wm: max id=0 tag=. guarda 0 0 242 122
maxtest: max1 err='' geom=0 0 400 208
maxtest: unmax1 ctl=max
wm: unmax id=0 tag=. restaura 0 0 242 122
maxtest: unmax1 err='' geom=0 0 242 122
...
wm: req id=0 n=9 !max . -1
wm: max id=0 tag=. guarda 0 0 242 122
maxtest: max2 err='' geom=0 0 400 208
maxtest: reshape-no-max err='' geom=100 60 300 180
wm: unmax id=0 tag=. restaura 0 0 242 122
maxtest: unmax2 err='' geom=0 0 242 122
wm: rect sanitizado 100 100 100 100 -> 100 100 101 101 (id=0 tag=.)
maxtest: rect-zero err='' geom=100 100 102 102
wm: rect sanitizado -1000 -1000 1000 2000 -> 0 0 400 240 (id=0 tag=.)
wm: rect-huge err='' geom=0 0 400 240
wm: req id=0 n=5 raise
wm: req id=0 n=8 delete .
maxtest: fim
```

O boot normal (`wmstart`, `out/max-final-qemu2.log`) sobe toolbar + About
+ Log iconificado sem `Broken`/`fail:`; a area suja do About e'
`[0 0 400 208]`.  O `epd: WATCHDOG fase=sleep` que inunda o QEMU depois
de ~6 s ja' acontecia antes deste round (ver `boot-log-qemu.log`) e nao
tem relacao com o max: e' o `sleep` do epd sem timer no QEMU.

### 66.5 Build, tamanho e artefatos

Esquema novo: o FS principal vai na particao `rootfs` (imagem de 16 MB),
nao mais no DROM:

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/wm/wm.dis appl/wm/wm.b
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/lib/tkclient.dis appl/lib/tkclient.b
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/lib/titlebar.dis appl/lib/titlebar.b
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/wm/about-orig.dis appl/wm/about-orig.b
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/wm/about.dis appl/wm/about.b
cd inferno-os/os/esp32s3 && make rootfs && make image INITMOD=/dis/wm/wmstart.dis
cd ../.. && ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-inferno-max-about.bin inferno-os/os/esp32s3/rootfs.img
```

**O `make image` sem `INITMOD` gera o boot de shell**, nao o wm; a imagem
de UI e' `INITMOD=/dis/wm/wmstart.dis` (ou `/dis/wm/wmlog.dis`).
Alvos:

| artefato | bytes | sha256 |
|---|---|---|
| `rootimg/dis/wm/wm.dis` | 14.687 | `1a2fe90d...75ece0e` |
| `rootimg/dis/lib/tkclient.dis` | 5.138 | `73e6517a...bb3504b` |
| `rootimg/dis/lib/titlebar.dis` | 2.738 | `a4097b18...126ad903` |
| `rootimg/dis/wm/about-orig.dis` | 1.205 | `acf70186...afde0690c` |
| `rootimg/dis/wm/about.dis` | 1.741 | `a90d9734...a7665b73` |
| `inferno-os/os/esp32s3/kernel.bin` | 455.456 | `0b430695...6a8c0449` |
| `inferno-os/os/esp32s3/rootfs.img` | 257.808 | (imagem RFS1) |
| `out/flash-inferno-max-about.bin` (16 MB) | 16.777.216 | `d3971bcd...b46d4a68` |

FS: **118 qids / 103 arquivos / 257.032 B** na particao (imagem
`rootfs.img` 257.808 B).  O DROM do app agora so' tem o `app_desc`
(`0x100`) + IROM; a particao `rootfs` tem 12 MB, sem o teto de 4 paginas.
`ckimage.py` OK, entry `0x40378004`.

**`wmlib.dis` nao precisou ser recompilado**: o caminho `!max` do
`tkclient` escreve direto no `connfd` e le' `ctxt.images`; o `wmctl` do
`wmlib` so' e' usado para `connect`/`qword`/`s2r`.  Recompilar o wmlib nao
muda o max (o teste de clique real usa o wmlib.dis que ja' esta' no
rootimg).

### 66.6 No Sticky (o que observar)

Gravar `out/flash-inferno-max-about.bin` (16 MB, schema novo) em 0x0.
No boot normal o **About agora tem o □** (Resize) na titlebar, a esquerda
do X; antes ele nascia com `buts=0` (so' o X) e tocar onde se esperava o □
nao fazia nada.  Esperado:

1. tocar o □ do About: `wm: max id=... tag=. guarda <rect>` e a janela
   vai de **284x208 para 400x208** (a barra continua visivel);
2. tocar de novo: `wm: unmax ... restaura <rect>` e volta a 284x208;
3. abrir a Log pelo botao da barra e testar o □ dela: ela ja' abre em
   400x206, entao o max so' muda 2 px de altura -- o efeito visivel deste
   round e' no About;
4. maximizar, levantar outra janela/tocar no About e voltar: o estado
   continua (o `raise` nao perde o rect salvo);
5. X fecha; arrastar a titlebar move; sem `fail:`/`Broken`.

### 66.7 Feedback do silicio (18:02) e o clique real

A imagem `558514e9` (wm/tkclient/titlebar desta rodada) foi gravada e o
usuario relatou que tocar no □ nao fazia nada.  O About era a unica
janela visivel e ele **nao tinha □** (`about-orig` usava `buts=0`): o
toque caia em area vazia da titlebar.  Duas correcoes:

- About com `Tkclient->Resize` (ganha o □);
- botoes da titlebar de 24x24 para **32x24** (mais largura para o dedo,
  sem aumentar a titlebar).

O caminho do clique foi validado no QEMU com press/release de verdade no
Tk (`tk->pointer`, nao `.Wm_t.m invoke`), no app `clicktest`
(`out/clicktest2-qemu.log`): botao em `144 2 176 26`, clique ->
`wm: req ... !max`, `wm: max ... guarda`, 242x122 -> 400x208; segundo
clique -> `!unmax`, volta 242x122; terceiro -> max de novo.  Isso cobre
exatamente o que o silicio fazia de diferente do teste anterior (o
`invoke`).

O proprio About tambem foi testado com um clique real: num build de teste
o `about-orig` injeta press/release no □ recem-criado (em (234,14)) logo
depois do `onscreen`; `out/aboutclick-qemu.log` mostra

```
about: TESTE clique max em 234 14
wm: req id=2 n=9 !max . -1
wm: max id=2 tag=. guarda 0 0 284 208
epd: r#3 ... [0 0 400 208]
```

ou seja, o About de 284x208 foi para 400x208.  A instrumentacao foi
removida do `about-orig.b` final (o `.dis` volta a ter sha
`acf70186...`).


## 67. Round 68: por que o toque na barra do Log nao rolava (o layout)

O usuario reportou no silicio: "tocar/arrastar na barra de 32 px nao rola e
o botao 'fim (N novas)' nunca aparece" (imagem 558514e9).  Diagnostico no
QEMU com toque sintetico (`TOUCHTEST`) e instrumentacao no cliente.

### 67.1 O caminho do ponteiro esta' bom

Com o toque sintetico disparado **depois** do wm subir (o teste antigo
tocava antes: em QEMU os lacos de `delay()` passam muito mais rapido que o
relogio; o teste agora espera 20 s de SYSTIMER), o cliente recebe:

```
conptr x=16 y=100 b=1
conscroll 't scroll -1 page'      <- a barra chamou o -command
conptr x=16 y=100 b=0
```

ou seja: o wm entrega o ponteiro, o Tk acha o scrollbar e o comando chega.
Tambem as teclas funcionam (`p` ja' tinha sido validado).

### 67.2 A causa: o layout do Tk ficava no tamanho NATURAL

O `cget -actx/-acty/-actwidth/-actheight` dos widgets mostrou:

```
.           396x204      <- a janela (certo)
.cons       396x178
.cons.scroll  48x176
.cons.t     344x176
```

mas na versao da imagem 558514e9 o mesmo print dava **`.cons` 516x133**
(com o texto de 60w): ou seja, o Tk tinha *pedido* 516x133 e a janela era
400x206.  O `pack` usa o tamanho do widget raiz, e o raiz nao estava com o
tamanho da janela.  Consequencia no vidro: a barra de rolagem **terminava
em y=131** e o resto da janela (y=131..206) era branco morto -- e' onde o
dedo provavelmente tocou.  O `. configure -width/-height` sozinho nao
resolvia (o `pack` continua no tamanho natural).

Correcao: os pedidos dos widgets passaram a **casar com a janela** —
texto `43w x 22w` = 344x176, barra 48 px, `.cons` = 396x178 em (1,27) — e
um `update` depois do `onscreen`.  O raiz agora mede 396x204 (a janela) e
a barra pega a altura inteira (48x176): qualquer toque na coluna da
esquerda, de y=27 a 203, cai na barra.

De quebra a barra passou de 32 para **48 px** (dedo) e o texto de 60w para
43w (não e' mais cortado na direita).

### 67.3 O que NAO funciona: `button` do Tk e `bind` de ponteiro

Testado com toque sintetico em botoes de verdade (dentro de frame e filhos
diretos de `.cons`, 336x30): o `conptr` chega, mas **o invoke nao dispara**
(`tkbutton1r` exige o release dentro do widget e o par press/release se
perde/atrasa no caminho).  E `bind .cons.t <Button-1> ...` tambem nao
dispara: `tkdeliver` so' entrega os `binds` do widget quando o tipo nao tem
`deliver` proprio (text/label/button tem) -- so' as bindings de classe
rodam.  Por isso a barra de botoes planejada saiu da janela: a rolagem
confiavel e' a **barra de rolagem** (trilho = 1 pagina, setas = 1 linha,
arrastar = proporcional) mais as teclas.

### 67.4 Diagnostico no console (fica no build)

Cada rolagem do usuario imprime **uma linha** no console (print do Dis,
nao entra no anel do /dev/log, entao nao custa refresh):

```
log: rolagem 't scroll -1 page'
log: rolagem 'p'
```

e, quando chegam linhas com a janela no historico:

```
log: 3 linha(s) nova(s) acima (tecle e ou role ate o fim)
```

Se o usuario tocar na barra e **nada** aparecer no console, o toque nao
chegou ao cliente (coordenada/edge); se aparecer a linha e a tela nao
mexer, o problema e' no `yview`/texto.  E' o que falta para fechar o caso
no silicio.

### 67.5 Teclas e botoes

As runas de view continuam valendo (Up 0xe002, Down 0xe003, Pgup 0xe006,
Pgdown 0xe007, Home 0xe000, End 0xe001) e os atalhos de uma tecla
u/d/p/n/h/e.  Quando os botoes (GPIO4/5/6) injetarem setas no cliente
focado, o Log rola sem tocar na tela -- que e' o caminho mais seguro
enquanto o toque na barra nao estiver validado no vidro.


## 68. Round 69: matar o travamento em runtime

O sintoma no Sticky: depois de algum tempo de uso o touch para, o console
fica mudo por minutos, as linhas `beat:` param e nao ha' excecao; so' o
reset recupera.  Este round junta as duas correcoes parciais (blindagem do
I2C e teto do console) e fecha o caminho de BUSY do painel.  A regra foi
nao mexer no que ja' funciona: wm/toolbar/About/max, Log/klog, `beat`,
memoria, sensores, e-ink e touch continuam iguais; o FS continua
read-only.

### 68.1 O que entrou

| arquivo | mudanca | por que |
|---|---|---|
| `i2c.c` | patch do `merge-65`: orcamento por transacao (`TMOWAIT` 4 ms, `TMOTRANS` 60 ms), `sched()` na espera (`YIELDUS` 256 us), tabela de enderecos desativados, log de timeout fora do lock, `i2cstatstr()`/`i2crevive()`/`i2cdead()`/`i2ctmo()` | um escravo segurando SCL ou um barramento preso nao pode mais segurar a CPU sem teto |
| `touch.c` | kproc **dorme** em `Rendez` quando `touchok=0`; 3 timeouts seguidos desligam o touch; `touchrevive()`; `i2crevive()` nas 3 passadas do probe | o caminho de desligar o touch era `delay(100)+sched()` em laco; agora e' custo zero e o revive acorda o kproc |
| `devsensors.c` | `/dev/i2cctl` (`stats`, `probe [bus] 0xNN`, `rescan`, `touch`), erros 9P com o motivo, `i2crevive()` antes dos probes | recuperar o barramento sem reboot e diagnosticar pelo console |
| `fns.h` | `touchrevive()` e os codigos `I2CERR`/`I2CTMO`/`I2CDATA` | os drivers precisam distinguir NACK de timeout |
| `main.c` | kproc do touch criado **sempre** (dorme se `touchok=0`) | o revive precisa de um kproc para acordar, mesmo quando o GT911 nao apareceu no boot |
| `rtc.c` `th.c` `imu.c` | propagam `I2CTMO`/`I2CERR`/`I2CDATA` em vez de `-1` | o `/dev/i2cctl` e o 9P dizem *o que* falhou |
| `buzzer.c` | cede a CPU pelo menos a cada 10 ms (nao a cada 100 periodos) | com 440 Hz, 100 periodos eram ~450 ms de console parado |
| `uart.c` | teto do `uartputc` de **2.000.000** para **2000** voltas (USB primeiro) | se o TX parar de drenar, cada byte custava ~25 ms; uma linha `epd` de ~200 chars prendia o `uartkproc` por ~5 s |
| `epd.c` | `sched()` no laco de BUSY: ja' existia a cada ~2 ms; foi confirmado e ganhou fallback quando `epdclockok=0` | o waveform de 1,22 s nao pode segurar console/touch/kprocs |

O patch `merge-65/i2c-hardening.patch` aplicou limpo na arvore atual
(`patch -p1`), preservando o `beattouch()` do `touch.c` e o `/dev/log` do
`devsensors.c`.  As unicas edicoes fora do patch foram:

1. **`i2c.c`: `i2cokaddr()` rearma de verdade.**  A versao do patch
   devolvia 1 ("voltou") mas nao limpava `fails`/`skip`; o endereco
   continuava pulado nas 256 chamadas seguintes.  Agora o ACK zera a
   entrada antes de voltar, sem mudar o log.
2. **`epd.c`: fallback do `sched()` sem SYSTIMER** (ver 68.4).
3. **`main.c`: comentario do kproc do touch**, que ainda dizia "nenhum
   kproc e' criado".

### 68.2 I2C: a blindagem

O motor bit-bang continua o mesmo (pads, START/STOP, ACK, START repetido,
registrador de 1 ou 2 bytes).  O que mudou foi o **contrato de tempo**:

- cada transacao tem dois tetos: `TMOWAIT=4000` us de *espera* por
  SCL/SDA e `TMOTRANS=60000` us de tempo total (clock incluso);
- `sclhigh()` chama `microdelay(1)` e conta a espera; a cada
  `YIELDUS=256` us cede a CPU com `sched()` (se `up != nil`);
- estourou: `stop()`, devolve `I2CTMO` (-2), o barramento e' recuperado
  com 9 pulsos + STOP e o endereco conta para a tabela de desativados;
- `MAXTMO=3` timeouts seguidos desativam o endereco.  As chamadas
  seguintes voltam na hora (`I2CTMO`) sem tocar no barramento, exceto uma
  tentativa real a cada `RETRYDEAD=256` chamadas;
- um ACK limpa a entrada (inclusive depois de desativada);
- o log `i2c: <barramento>: timeout addr=0x.. fase=.. espera=.. total=..`
  sai **depois** do `qunlock`, limitado a 3 por endereco e depois 1 em 64;
- `i2cstatstr()` devolve
  `bus0 tx=.. tmo=.. err=.. skip=.. mortos=.. | bus1 ...`, lido em
  `/dev/i2cctl`.

O touch usa o mesmo motor, mas com registrador de 16 bits.  Quando o
GT911 para de responder, o kproc nao gira mais: ele zera `touchok` e
dorme em `touchrdv`; `echo touch > /dev/i2cctl` refaz EN/RST/probe e, se o
ACK voltar, chama `wakeup()`.  O kproc agora existe desde o boot mesmo com
`touchok=0` -- antes, sem touch no boot, nao havia quem acordar.

### 68.3 Console: 2000 voltas, USB primeiro

`uartputc()` ja' escrevia no USB antes do UART.  O teto do UART era
`for(i=0; i<2000000; i++)`; agora e' 2000.  A 80 MHz isso e' da ordem de
0,1 ms por byte (nao os ~25 ms do teto antigo); se o TX nao drenar, o byte
e' descartado e o `print` continua.  Uma linha `epd` de ~200 caracteres
passa de ~5 s para ~20 ms no pior caso.  O USB e' escrito primeiro, entao
o log capturado pela porta USB nao perde a linha; o UART0 e' o espelho.

O limite e' curto de proposito: um byte a 115200 leva ~87 us; em condicao
normal o FIFO drena e o byte entra.  Se o FIFO estiver cheio *e* o TX
parado, o UART perde bytes -- e' o preco de o console nunca travar o
kernel.

### 68.4 Painel: `sched()` no BUSY

O `waitidleus()` do refresh ja' chamava `sched()` a cada ~2 ms desde o
§61.3; o waveform de 1,22 s nao roda mais sem ceder a CPU.  Este round
confirmou o caminho e acrescentou o fallback para quando o SYSTIMER nao
conta (QEMU ou relogio morto): nesse caso cede a cada 2048 voltas do laco
de BUSY, que e' a mesma ordem de grandeza.  O teto de 3 s e o
`epdwatch()` continuam valendo.

### 68.5 Validacao

Build e imagem:

```
cd inferno-os/os/esp32s3
make image INITMOD=/dis/wm/wmstart.dis    # ckimage: OK
make image                                # shell (regressao)
cd ../.. && ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin \
    out/flash-inferno-hangfix.bin inferno-os/os/esp32s3/rootfs.img
```

- `ckimage.py`: **OK**, entry **0x40378004**, 5 segmentos, app 459.088 B.
- FS na particao `rootfs` (imagem de 16 MB): `make rootfs` gerou
  **118 qids / 103 arquivos / 257.728 B de dados**, imagem de 257.792 B,
  soma `0xf1a769e9`.  O `rootimg` atual inclui o `toolbar.dis` desta
  arvore (13.676 B, sha `1808e20b...`); o FS continua read-only.
- QEMU wm (`out/hangfix-wm-qemu2.log`, 60 s): boot completo, toolbar,
  About e Log iconificada; `beat: 1` a `beat: 11` sem buraco, sem
  `panic`/`Broken`/`fail:` e **sem** a inundacao de `epd: WATCHDOG` que
  aparecia em logs antigos.  Sem GT911/sensores no QEMU, o I2C falha
  limpo (`touchok=0`, `rtc=0 th=0 imu=0`) e o kproc do touch dorme.
- QEMU shell (`out/hangfix-shell-qemu2.log`): `cat /dev/i2cctl` devolveu
  `bus0 tx=22 tmo=22 ... | bus1 tx=36 tmo=36 ...`; `echo probe 1 0x5d`,
  `echo rescan` e `echo touch` responderam e terminaram; `echo ok-final`
  continuou funcionando depois de todas as falhas de proposito.  O
  `rescan` tambem mostrou os erros 9P com motivo (`rtc: ... sem ACK`,
  `th: ... sem ACK`, `imu: ... sem ACK`).

O QEMU nao emula GT911 nem os chips do barramento dos sensores, entao o
caminho de **ACK** e o `wakeup()` do touch so' podem ser validados no
silicio; o que o QEMU prova e' que o caminho de erro, o revive sem
hardware e o console nao travam.

### 68.6 Roteiro no Sticky

1. Gravar a imagem de 16 MB em 0x0 (comando em 68.7) e abrir o console.
2. No boot devem sair:
   `i2c: teto por transacao: espera 4000 us, total 60000 us, sched a cada 256 us`,
   a varredura dos sensores e `touch: GT911 0x5d pronto ...`.
3. Usar normalmente.  A cada ~5 s sai um `beat:` com `ev/rd/poll/ref/draw/mem/idle`.
4. Se o touch parar: o console deve mostrar
   `touch: 3 timeouts seguidos; touchok=0 (...)` e o kproc dorme (o
   `beat` continua).  Tentar, sem reboot:
   - `cat /dev/i2cctl` -- ve' se o barramento acumulou timeouts;
   - `echo touch > /dev/i2cctl` -- rearma o GT911 e acorda o kproc;
   - `echo rescan > /dev/i2cctl` -- rearma/reproba rtc/th/imu.
5. Se o console ficar mudo de novo, o ultimo `beat:` (ou a ultima linha
   `epd: r#...`) e' o que localiza a fase.  O esperado agora e' que o
   console **volte** mesmo com o painel/I2C preso, porque o `uartputc`
   tem teto curto e o BUSY cede a CPU.
6. O que observar no log: `i2c: ... timeout ... fase=endereco|registrador|dados`
   (fase), `espera=` perto de 4000 us (clock stretching/barramento preso),
   `mortos=0x..` no `stats`, e se `beat` continua enquanto `ev/rd/poll`
   param (touch/wm) ou se tudo para junto (escalonador).

### 68.7 Artefatos

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-inferno-hangfix.bin` (16 MB, wm) | 16.777.216 | `9f60f425ff143c7df8bfb781a4e9441431696f7883adef347f3c3df4e1e1ace3` |
| `inferno-os/os/esp32s3/kernel.bin` | 459.088 | `524ba65bb585a79560538cd2de79dd294b411c5116644ed6da4148b5b1cda955` |
| `inferno-os/os/esp32s3/rootfs.img` | 257.792 | `9cbf5661440fb6224f72f8f60a407aa1458bc364727ad21f7ede501f2172c2e0` |
| `out/flash-inferno-hangfix-shell.bin` (shell) | 16.777.216 | `d2ef13e0896e726eedcda8096f00736d3ab1012ad79bdda2b921eaa4067488db` |

Gravar:

```
./scripts/flash.sh out/flash-inferno-hangfix.bin /dev/cu.usbmodem5CBC4437941
```

ou, para o boot de shell (regressao):

```
./scripts/flash.sh out/flash-inferno-hangfix-shell.bin /dev/cu.usbmodem5CBC4437941
```

O `kernel.bin` da arvore volta a ser o de wm (`INITMOD=/dis/wm/wmstart.dis`);
o de shell fica so' na imagem `...-shell.bin`.


## 69. Round 70: o relógio do kernel (SYSTIMER, nível 1, janelas)

Esta rodada atacou a fundação que o WiFi exige e que o port nunca teve:
**interrupção de verdade**.  Saiu um tick de 100 Hz no SYSTIMER, um
dispatcher de nível 1, os seis handlers de janela de registrador e — de
brinde — `sys->sleep()` funcionando e preempção.  O que **não** saiu: o
esqueleto da vtable do WiFi (ficou para a próxima; ver 69.8).

### 69.1 O diagnóstico: o que faltava, e um erro do recon

O `clock.c` já lia o SYSTIMER (o `epd.c` usa o UNIT0 como cronômetro desde
o §61), mas ninguém chamava `checkalarms()`: o `tsleep()` do
`Sys->sleep` inseria o processo na lista do `talarm` e **nunca acordava**.
O `talarm` era um stub no `stubs.c` e o `addclock0link` também (o
`accountant` do Dis e o `randomclock` nunca rodavam).  Do lado das
interrupções, `trap.S` mandava os 16 vetores para um `_vec` que imprime
`EXCCAUSE/EPC1/EXCVADDR` e para — ou seja, o kernel rodava com tudo
mascarado e qualquer interrupção era fatal.

Um detalhe do `docs/wifi-recon.md` §5 estava errado e vale corrigir:
**o nível 1 do S3 não tem vetor próprio**.  O `core-isa.h` do S3 não
define `XCHAL_INTLEVEL1_VECOFS`; uma interrupção de nível 1 entra pelo
**vetor de exceção** (0x300 com `PS.UM=0`, 0x340 com `PS.UM=1`) com
`EXCCAUSE=4` (`Level1Interrupt`), `EPC1` = PC interrompido e o `a0` do
interrompido em `EXCSAVE1` (o próprio vetor começa com
`wsr a0, excsave1`).  O "VECBASE+0x40" do recon é o **WindowUnderflow4**.
Layout confirmado no `core-isa.h` do S3 e no `sections.ld.in` da IDF
(o linker script pula 0x380 justamente porque o nível 1 não mora lá).

Números que o código usa (todos conferidos no `core-isa.h`):

| o quê | valor |
|---|---|
| linhas de nível 1 | `XCHAL_INTLEVEL1_MASK = 0x000637FF` → 0..10, 12, 13, 17, 18 |
| linha do relógio | **1** (livre; a IDF reserva 0 para o MAC e 4 para o BB) |
| fonte do SYSTIMER T0 | 57 (`ETS_SYSTIMER_TARGET0_INTR_SOURCE`) |
| matriz | `0x600C2000 + 4*fonte`, 5 bits = linha de CPU |
| SYSTIMER | UNIT0 a 16 MHz (XTAL 40 / 2.5), `COMP0` em modo período |

### 69.2 A infraestrutura de interrupção (`intr.c` + `trap.S`)

`intr.c` (novo) tem o controlador: tabela de 32 linhas com nível e handler,
`intrinit` (tudo mascarado), `intrenable`/`intrdisable` (handler + bit no
`INTENABLE`), `ints_on`/`ints_off` (máscara crua, para o shim do WiFi),
`intrclear` (`wsr intclear`), `intrroute` (matriz), `intrget*` e
`intrdispatch`.  O dispatcher lê `INTERRUPT & INTENABLE & mascara_nivel1`,
atende do bit mais alto para o mais baixo (no Xtensa o número maior tem
prioridade dentro do nível) e tem dois contadores de proteção:
`intrspurious` (linha sem handler: mascara a linha em vez de reentrar para
sempre) e `intrstuck` (fonte de nível que não drena: sai depois de 64
voltas em vez de travar o kernel).

O `trap.S` virou a tabela completa:

```
0x000 WindowOverflow4    0x040 WindowUnderflow4
0x080 WindowOverflow8    0x0c0 WindowUnderflow8
0x100 WindowOverflow12   0x140 WindowUnderflow12
0x180..0x2c0  níveis 2..7 / NMI: _vec_fatal (imprime e para)
0x300  KernelException  -> _kernelvec (EXCCAUSE==4 -> _lvl1, senão _exc)
0x340  UserException    -> _kernelvec
0x3c0  DoubleException  -> _vec_fatal (com DEPC, que é onde o PC fica)
```

O `_lvl1` é o coração:

- salva **a0..a15** (o `a0` real vem de `EXCSAVE1`), `PS`, `EPC1`, `SAR`,
  `LCOUNT`, `LBEG`, `LEND`.  Os três últimos não são paranoia: com `-Os` o
  GCC usa `loop` de hardware (o `LCOUNT` é vivo entre instruções) e o
  `SAR` é operando implícito de `ssr/sll`;
- **16 bytes de folga** antes do quadro: `addi a1, a1, -(96+16)`.  Os 16
  bytes logo abaixo do SP são a *base save area* do contexto interrompido,
  onde o handler de WindowOverflow derrama a janela viva (a0-a3).  Começar
  o quadro em SP-96 sobrescrevia essa área e o `retw` do interrompido
  restaurava lixo — foi um double exception de verdade no teste de janela.
  A Linux (`arch/xtensa/kernel/vectors.S`) faz `a2 = a1 - 16 - PT_KERNEL_SIZE`
  pelo mesmo motivo;
- PS do C: `INTLEVEL=1`, `EXCM=0`, `WOE=1`, **preservando `OWB`, `CALLINC`,
  `UM` e `RING`** do contexto interrompido.  Zerar `OWB`/`CALLINC` (como o
  `_xt_lowint1` da IDF faz, mas lá ele derrama a janela e zera o
  `WINDOWBASE` logo depois) deixa PS e `WINDOWBASE` incompativeis quando a
  janela está rotacionada: o próximo `entry`/`retw` do código windowed
  calcula a janela errada.  `EXCM=0` é obrigatório para o handler poder
  passar por WindowOverflow/Underflow (EXCM=1 transforma qualquer uma em
  double exception);
- as chamadas a C são `l32r` + `callx0` (o `j` do vetor alcança `_lvl1`,
  que está no mesmo objeto, ~30 KB adiante no IROM).

O `exchandler` agora recebe um `Ureg*` (o quadro do `trap.h`/`ureg.h`, que
virou o Ureg do Xtensa: a0..a15, ps, pc, sar, lcount, lbeg, lend, cause,
vaddr).  O `trap.c` tem um `typedef char[...]` que confere, no build, que o
C e o `trap.S` concordam nos offsets.

Saída de console de ISR: `intrputs`/`intrdecputs`/`intrhexputs` escrevem
byte a byte no `uartputc` (que tem teto de 2000 voltas e não trava).  O
`print()` **não** pode ser usado de ISR: ele pega o `fmtl`, e um ISR que
espera um lock segurado pelo processo interrompido trava a máquina (single
core, sem preempção de verdade dentro do spin).

### 69.3 O relógio (`clock.c`)

O `clockinit()` agora arma o UNIT0 do SYSTIMER com `COMP0` em **modo
período** de `16.000.000/HZ` ticks (160.000 = 10 ms) e liga a interrupção
na linha 1.  A ordem importa e está documentada no código:

1. `intrroute(57, 1)` e `intrenable(1, clockintr, ...)` **antes** de armar
   o comparador — o modelo de matriz do QEMU 9.2.2 só entrega a linha
   quando o *periférico* levanta a IRQ; ele não reavalia quando o `_MAP`
   muda (o silício é combinacional, então a ordem correta vale nos dois);
2. desarma `TARGET0_WORK_EN`, zera `INT_ENA` e o pendente;
3. configura `TARGET0_CONF` (período + `PERIOD_MODE`) e aplica com
   `COMP0_LOAD`;
4. arma `TARGET0_WORK_EN` e depois `INT_ENA` — a mesma sequência do
   `systimer_hal_set_alarm_period` da IDF.

O handler faz o que os outros ports fazem no tick: `m->ticks++`,
`m->proc->pc = ur->pc`, `checkalarms()` (que agora vem de verdade do
`os/port/alarm.c`, incluído no `PORT`), os callbacks do `clock0link` (o
`addclock0link` real — `dis.c` conta quantum do Dis e `random.c` mexe no
RNG) e a preempção, se ligada.  O período é do hardware: um handler lento
não perde o ritmo, o pendente acumula e o próximo ISR paga a dívida
(`clocklost` conta isso; o primeiro ISR só marca a referência, porque
entre armar o alarme no boot e o primeiro processo ligar as interrupções
passam vários períodos e isso não é perda).

Bits de PS que o port passou a garantir:

- **`PS.WOE=1` no `_startup`** (bit 18).  Sem WOE, um window overflow vira
  double exception.  A ROM normalmente entrega WOE=1 (o `ps=` do boot
  mostra `WOE=1`), mas o kernel chama código windowed desde o init da
  PSRAM; forçar tira a dependência do bootloader;
- **`main()` começa com `splhi()`**: nenhum ISR antes de o kernel estar de
  pé (o boot inteiro roda mascarado, como antes);
- **`kproctramp` faz `rsil a4, 0`**: o `gotolabel` do Inferno não restaura
  PS, então um processo novo nascia com o PS do contexto que o escalonou
  (o `sched()` vem de `splhi`, INTLEVEL=15).  `rsil 0` zera só o
  INTLEVEL, preservando WOE/UM/EXCM.

Preempção: `sched()` no ISR, **só se `WINDOWBASE==0`**.  Com uma janela
rotacionada (dentro de um `callx8` para a ROM) o `setlabel`/`gotolabel` do
Inferno não salva `WINDOWBASE` e trocar de processo ali corromperia os
registradores.  Ligada por `CLOCKPREEMPT=1`; as imagens desta rodada saem
com ela ligada (ver 69.6).

### 69.4 Janelas de registrador (WindowOverflow/Underflow 4/8/12)

Os seis handlers estao nas posicoes que o hardware exige (VECBASE
0x000..0x140), mas **nao** usam o algoritmo canonico da IDF/Linux.  Esta
secao conta por que, porque o caminho canonico nao funciona neste port.

**O que o silicio disse (round 70, WINTEST=1 no Sticky).**  A primeira
versao usava os handlers canonicos (`s32e a0, a9, -16` /
`l32e a0, a1, -12` / `s32e a4, a0, -32`).  O aparelho deu:

```
*** fault: double exception depc=4200048f epc1=42055f3b vaddr=ffffffe0
```

`depc` cai exatamente no `s32e a4, a0, -32` do `_WindowOverflow8`, e
`vaddr=0xffffffe0` = `a0 - 32` com `a0 = 0`: o handler leu `[SP-12]` (o
"caller A1 spill slot" da ABI) e achou zero.  O QEMU 9.2.2 da o mesmo
resultado numa pilha nova.  Ou seja: **nem o `ENTRY` do silicio nem o
`HELPER(entry)` do QEMU escrevem esse slot**, e o GCC tambem nao emite
store nenhum (`entry a1, N` e' a instrucao inteira).  A Zephyr documenta o
layout (`arch/xtensa/include/xtensa_asm2_context.h`: SP-16..SP-1 sao os
slots do *chamador* para a0..a3, e o de SP-12 guarda o SP dele) -- e' o
*chamador* windowed que mantem esses slots.  O kernel e' call0: nao tem
slot nenhum, e a cadeia de chamadas do blob tambem nao teria.

**O que o port faz agora: pilha LIFO de derrame, sem depender da pilha.**
Em vez de gravar a janela "no fim do quadro do chamador" (que precisa do
linkage), cada spill empilha os registros da janela numa tabela estatica e
cada fill desempilha:

```
spill (Overflow4/8/12):  empilha a0..a(N-1) + WINDOWBASE  em _windowspill[n++]
fill  (Underflow4/8/12): confere a base do topo e restaura a0..a(N-1)   [n--]
```

Por que LIFO e' correto: uma janela derramada so' pode voltar quando a
cadeia desenrola, e as cadeias de chamada sao LIFO.  O caso que quebrou a
primeira tentativa (indice pelo SP da janela) foi a **reutilizacao do
mesmo slot fisico**: com 24 niveis e 8 janelas de call8 o arquivo da'
volta 3 vezes, e o `a1` lido no fill e' o da janela *mais nova* que ocupou
aquela posicao -- o gdb mostrou spill em `sp=3c82e0c0` e fill em
`sp=3c82dfc0` (0x100 abaixo) para a mesma base.  A pilha LIFO nao olha
para registrador nenhum no fill: o que importa e' a ordem, e a base
gravada no topo valida a ordem (se nao casar, fault com codigo 0x40 em vez
de corrupcao silenciosa).

Detalhes que a implementacao teve que acertar (todos verificados no QEMU,
e cada um deles e' uma armadilha real):

1. **`a1` nao pode ficar clobberado no spill.**  O `entry` que sofreu o
   overflow e' re-executado pelo `rfwo` e calcula o SP do calado como
   `a1 - framesize`; se o handler deixar o endereco da tabela em `a1`, a
   cadeia inteira de SPs desaba (foi o primeiro sintoma: fill com
   "SP" dentro de `_windowspill`).  O canonico so' clobbera `a0`; aqui
   `a1` e' salvo em `EXCSAVE3` e restaurado antes do `rfwo`.
2. **A janela do chamador call0 tem que estar viva no `WINDOWSTART`.**
   Numa ABI toda windowed quem garante isso e' o `entry` do chamador.  No
   `psram_romcall` (a unica ponte call0->windowed) o bit da janela atual e'
   marcado antes do `callx8`; sem isso o `retw` do calado levanta
   `WindowUnderflow` para uma janela que nunca foi derramada (fill com
   topo vazio).
3. **Pilha de excecao no caminho de falha.**  Com a pilha de derrame
   cheia/vazia o `a1` pode ser lixo; o `.Lspillbad` troca para
   `_exc_stack` antes de chamar `fatalfault` (senao o proprio fault vira
   double exception, como aconteceu no teste de 160 niveis).
4. Limite: **128 janelas derramadas ao mesmo tempo** (~136 niveis de
   call8).  Estourar nao corrompe: fault limpo `nivel 64`.  Para comparar,
   o blob do WiFi nao chega perto disso.

**Resultado no QEMU** (`WINTEST=1`: teste do boot + 200 voltas no kproc,
pilha em PSRAM, com o tick de 100 Hz rodando e preempcao ligada):

```
wintest: boot ok (24 call8, r=0)
wintest: 24 call8 x 200 voltas: ok (0 falhas)
```

Tambem passou com 64 niveis (56 derrames simultaneos) e, com 160, falhou
*limpo* no limite da pilha.  O teste e' auto-verificavel: cada nivel
confere, depois do retorno do filho, que o valor esperado (num
callee-saved, portanto na janela) sobreviveu; qualquer corrupcao vira
-1/-2 em vez de silencio.  `wtest.c` e' compilado na ABI windowed de
proposito (`-mabi=windowed`), entao cada nivel e' um `entry` + `call8`
de verdade.

Falta a confirmacao no silicio: a imagem `out/flash-inferno-wintest.bin`
tem `WINTEST=1`.  O esperado no Sticky sao as duas linhas `wintest:` acima
(e nenhum `*** fault:`).

### 69.5 O que mudou no kernel

| arquivo | mudança |
|---|---|
| `intr.c` (novo) | controlador de interrupções, matriz, dispatcher de nível 1, saída de ISR |
| `trap.h` (novo) | offsets do quadro salvo (usado pelo `trap.S` e pelo C) |
| `trap.S` | tabela completa, `_lvl1`, `_exc`, `_vec_fatal`, window handlers |
| `trap.c` | `exchandler(Ureg*)`, checagem de layout no build, tabela de causas corrigida (0=illegal, 1=syscall, …) |
| `clock.c` | SYSTIMER periódico + `clockintr` + `clock0link` + `clockdiag`/`clockstatstr`; `clockmhz`/`cpuset`/`delay` intactos |
| `stubs.c` | saíram `talarm` e `addclock0link` (agora são de verdade) |
| `l.s` | `_startup`: `rsil 15` + `WOE=1`; `kproctramp`: `rsil 0`; `psram_romcall`: marca a janela do chamador viva no `WINDOWSTART` antes do `callx8` (69.4) |
| `main.c` | `splhi()` no começo, `intrinit()`, print do PS de boot, `kprocchild` alinhado em 16, hooks do WINTEST |
| `fns.h` | protótipos novos (`intr*`, `clock*`, `wintest`) |
| `Makefile` | `intr.o`, `alarm` no `PORT`, regra do `wtest.o` (windowed), flags `IRQTEST`/`CLOCKPREEMPT`/`WINTEST` (+ no `.imgconf`) |
| `devsensors.c` | `/dev/i2cctl`: `irq on`, `irq off`, `irq stats` |
| `Inferno/xtensa/include/ureg.h` | Ureg do Xtensa (era o do x86) |
| `appl/cmd/sleeptest.b` → `/dis/sleeptest.dis` | teste do sleep/millisec no FS |

O `alarm.c` do `os/port` entrou no build; é ele que acorda o `tsleep`
(`checkalarms` percorre o `talarm` e faz `wakeup` em quem estourou).
`chandevinit`/`links`/etc. não mudaram.

### 69.6 Validação no QEMU (evidência)

Boot (imagem de shell):

```
ps: 6092f (INTLEVEL=15 EXCM=0 WOE=1 UM=1)
clock: ps=6092f (...) ok HZ=100 int=1 systimer ps=c7000000
clockdiag: 496 us (esperado ~35000) st_st=1 ena=1 route=1 intr=2 intenable=2 ticks=0 intsw=2
```

(O `%lud us` do `clockdiag` mede o tempo *emulado*, não o de parede: no
QEMU o laço do `delay()` roda ~40x mais rápido que no silício — 35 ms de
intenção viram 0,5 ms de relógio emulado.  O que importa na linha é
`st_st=1` (o alarme do SYSTIMER disparou), `route=1` (matriz) e `intr=2`
(o pendente chegou ao CPU).  O `intsw=2` é o autoteste de interrupção de
software: `wsr intset` + leitura do `INTERRUPT`, sem periférico nenhum.)

Com `echo irq on > /dev/i2cctl` (uma linha por segundo, direto do ISR):

```
irq: 1500 t=1500
irq: 1600 t=1600
...
i2cctl: clock: ticks=2366 irqs=2366 lost=0 preempt=1 trace=0 ps=6092f intenable=2 pending=0 spurious=0 stuck=0
```

`/dis/sleeptest.dis`:

```
sleeptest: millisec inicial 14630
sleeptest: sleep(1000) -> 1000 ms (millisec 14640 -> 15640)
sleeptest: sleep(250) -> 250 ms
sleeptest: sleep(250) -> 250 ms
sleeptest: sleep(250) -> 250 ms
sleeptest: 10x sleep(100) -> 1000 ms
```

Precisão de 10 ms (HZ=100).  O `lost` (ticks que chegaram com mais de um
período de atraso) fica em 0 no silício; no QEMU pode aparecer 1
esporádico quando o processo do QEMU é escalonado para fora pelo host e o
relógio *virtual* salta — não é perda do kernel (o `ticks` e o `irqs`
continuam casados).

Regressão do wm (imagem de wm, `CLOCKPREEMPT=1`): `wmstart`, `wm: ctxt ok`,
`window ok`, `makescreen ok`, `wmsrv init ok`, `spawned command`,
`toolbar: menu last index=0`, `task Log`, refreshes do epd e `beat`
normal.  A mesma imagem de shell roda `wmstart` a mão e chega no mesmo
lugar.

O `sys->millisec` é `TK2MS(m->ticks)` = múltiplo de 10 ms: é o que o
`devcons` e o `/dev/time` já usavam; a resolução não mudou, o que mudou é
que agora anda.

### 69.7 Roteiro no Sticky

1. Gravar `out/flash-inferno-clock.bin` (wm) ou `...-clock-shell.bin`
   (shell) em 0x0, 16 MB (comando em 69.9).
2. No boot, conferir:
   - `ps: ... WOE=1` — se vier `WOE=0`, o `_startup` força e o print é do
     valor da ROM, então só anota;
   - `clock: ... ok HZ=100 int=1` e `clockdiag: ... st_st=1 ... route=1
     intr=2`.  Se `st_st=0`, o SYSTIMER não está armando; se `intr=0`
     com `st_st=1`, a matriz não está roteando (o QEMU antigo tinha esse
     comportamento; o silício é combinacional);
3. No shell (`...-clock-shell.bin`):
   - `/dis/sleeptest.dis` → `sleep(1000) -> ~1000 ms` e `10x sleep(100)`.
     **É o marco desta rodada**: antes o programa ficava parado para
     sempre;
   - `echo irq on > /dev/i2cctl` → `irq: N` uma vez por segundo, com o
     shell respondendo entre as linhas; `echo irq stats > /dev/i2cctl`
     mostra `ticks/irqs/lost` (o normal é `irqs == ticks` e `lost=0`);
   - `echo irq off > /dev/i2cctl` para o console voltar a ficar limpo;
   - `wmstart` a mão → o wm sobe como antes (toolbar/Log).
4. `uptime`/`date` no shell: agora andam (o `devcons` conta em ticks).
5. Se algo travar, o `/dev/i2cctl irq stats` (do shell) e o último `beat`
   dizem se o tick parou junto (`ticks` congelado) ou não.
6. **Janelas de registrador** (imagem `out/flash-inferno-wintest.bin`,
   `WINTEST=1`): o boot tem que imprimir `wintest: boot ok (24 call8, r=0)`
   e, ~1 s depois, `wintest: 24 call8 x 200 voltas: ok (0 falhas)`.  Se
   sair `*** fault: ...` ou `wintest: ... FALHOU (n falhas)`, me mande a
   linha inteira (depc/epc1/vaddr/ps/wb/ws) -- e' o unico ponto do round
   que ainda depende do silicio.  Depois dessa imagem, regravar a de uso
   (`...-clock.bin` ou `...-clock-shell.bin`), que nao tem o teste.

### 69.8 O que fica aberto

- **O linkage do `ENTRY`** (69.4): decidir no silício com `WINTEST=1`.
  É o bloqueio real do blob; sem isso o WiFi não roda fundo em pilha de
  kproc.  Experimentos prontos: `WINTEST=1` (boot + kproc) e `WINTEST=2`
  (só kproc).
- **Preempção no silício**: as imagens saem com `CLOCKPREEMPT=1`; se
  aparecer corrupção esporádica, `CLOCKPREEMPT=0` é o fallback (o
  `sched()` do ISR é o único caminho novo e arriscado).
- **Nível 2+**: os vetores 0x180..0x2c0 ainda imprimem e param.  O WiFi só
  usa nível 1, então não bloqueia; o BB do blob (linha 4) é nível 1.
- **Shim da vtable** (o item 4 da missão): não saiu.  Ordem sugerida
  continua a do `wifi-recon.md` §10, com o passo 1 agora **quase** pronto
  (falta o linkage) e o passo 2 (nível 1 + CCOMPARE/SYSTIMER) pronto.
  A tabela dos 120 slots e o `wifi_osi_funcs_register` ficam para a
  próxima rodada, junto com a validação de que o blob linka.
- O `SYSTIMER` do relógio e o `esp_timer` do blob usam o mesmo UNIT0: os
  alvos COMP1/COMP2 do SYSTIMER estão livres para o shim.

### 69.9 Artefatos

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-inferno-wintest.bin` (16 MB, shell + `WINTEST=1`) | 16.777.216 | `3b07315e973f86f6144955cd07282f071888ef6d4bd363e49e1f8b49273e5801` |
| `out/flash-inferno-clock.bin` (16 MB, wm + preempção) | 16.777.216 | `8cac925fad5870e7ad281046f8bd925aeb3172a507c264b87604b62bbc1fcbec` |
| `out/flash-inferno-clock-shell.bin` (16 MB, shell + preempção) | 16.777.216 | `0959928c7133b12f503a518849a666abbfa7352e59de2714b7b78fc226989ca1` |
| `inferno-os/os/esp32s3/kernel.bin` (shell) | 463.536 | `c39e56be9c8b4177b633192a8ead1fb10a0e10b9abd4e6e03962d860907ce2db` |
| `inferno-os/os/esp32s3/kernel.elf` (shell, debug) | — | `c89f8645757db50cec655bd15e7813bf8ee7a486da5920e3e41a4803cafb43c0` (o ELF com debug não é reprodutível byte a byte; o `kernel.bin` é) |
| `inferno-os/os/esp32s3/rootfs.img` (12 MB de partição) | 258.432 | `8204b78b412db8b8cd506c44198feacc4d9890a070970e1942586ff7f0a90895` |

Entry do app: **0x40378004** (`_startup` na IRAM; o `ckimage.py` confere a
imagem contra o ELF e passa).  A arvore fica com o `kernel.bin`/`kernel.elf`
da variante **de shell**; as outras saem de
`make image INITMOD=... [WINTEST=1]`.

Gravar:

```
# 1) teste de janela (e' o que falta no silicio)
./scripts/flash.sh out/flash-inferno-wintest.bin /dev/cu.usbmodem5CBC4437941
# 2) uso normal
./scripts/flash.sh out/flash-inferno-clock-shell.bin /dev/cu.usbmodem5CBC4437941
./scripts/flash.sh out/flash-inferno-clock.bin /dev/cu.usbmodem5CBC4437941
```

Recompilar as variantes de diagnóstico:

```
cd inferno-os/os/esp32s3
make image INITMOD=/dis/sh.dis CLOCKPREEMPT=1                    # esta rodada
make image INITMOD=/dis/sh.dis IRQTEST=1                         # irq: N desde o boot
make image INITMOD=/dis/sh.dis WINTEST=1                         # teste de janela (boot + kproc)
make image INITMOD=/dis/sh.dis WINTEST=2 CLOCKPREEMPT=0          # só o teste de janela no kproc
```

## 70. Round 71: o shim do WiFi — a vtable, os trampolins e o link do blob

Esta rodada fez a Fase A do shim: **o kernel linka os blobs do WiFi, a
vtable de 120 slots esta' preenchida, `wifi_osi_funcs_register()` devolve
0 e o blob executa codigo proprio** (validacao da vtable, versao da ROM,
`wifi_get_init_state`) sem faultar.  Nada liga radio, interrupcao do MAC
ou task: o que saiu e' o *esqueleto* que a Fase B vai usar.

O que o QEMU mostrou (imagem de shell, `WIFI=1`):

```
wifi: shim (Fase A) -- vtable + link do blob
[wifi] vtable: 120 slots, 480 B, versao 8, magic deadbeaf @+0x1dc
       (_wifi_zalloc @+0x174), 98 slots implementados
[wifi] net80211: OS adapter function version error! Version 8 is expected, but it is 7
wifi: teste versao errada -> 0x102 (ok)
[wifi] net80211: OS adapter function magic error! Magic -559038801 is expected, but it is 0
wifi: teste magic errado -> 0x102 (ok)
wifi: wifi_osi_funcs_register -> 0 (ok)
wifi: wifi_get_init_state() -> 1 (ok (estado inicial do blob))
wifi: slots chamados = 0:
wifi: ultimo slot = -1 (-)
```

As duas linhas de erro sao de proposito: sao o **blob** recusando uma
vtable com versao/magic errados, e para imprimir isso ele chama
`net80211_printf` -- ou seja, uma unica linha de log prova o trampolim
call0->windowed, a resolucao do simbolo, o rodata do blob (que mora no
DROM) e o `vseprint` do Inferno.

### 70.1 O que saiu, arquivo por arquivo

Tudo em `inferno-os/os/esp32s3/wifi/`.  Os arquivos marcados *(gerado)*
saem de script e nao se editam a mao (`make wifi-gen`).

| arquivo | o que e' |
|---|---|
| `gen.py` | le `esp-idf/.../esp_private/wifi_os_adapter.h` (a referencia autoritativa do IDF) e gera `osi.h`, `osi_stubs.S` e `osi_vtable.c` |
| `osi.h` *(gerado)* | `wifi_osi_funcs_t` com os 120 campos do S3, na ordem do IDF, com tipos do Inferno; `typedef char` que quebra o build se o layout mudar |
| `osi_vtable.c` *(gerado)* | `g_wifi_osi_funcs` preenchido posicionalmente (118 trampolins + versao + magic), a tabela de nomes dos slots e o contador `wifi_osi_calls[]` |
| `osi_stubs.S` *(gerado)* | 118 trampolins windowed->call0, um por slot |
| `osi.c` | as implementacoes: 35 slots de SO, 6 de ISR, 5 de timer, 10 de heap, 12 de NVS, PHY/MAC/tempo/random/log, e o `osi_stub_null` dos 20 restantes |
| `gensyms.py` *(gerado)* | `syms_stubs.S`: 23 trampolins para os simbolos externos (9 nossos + 14 stubs de mesh) |
| `syms.c` | os 28 simbolos externos: dados (`WIFI_EVENT`, `g_mt`, `g_espnow_user_oui`), log (`net80211/pp/phy_printf`), libc (`puts`, `sprintf`), PHY (`phy_enter/exit_critical`), `hexstr2bin`, `coex_pti_print` |
| `gen_reg.py` -> `regdata.c` *(gerado)* | `regulatory_data`/`regdomain_table` extraidos de `esp_wifi/regulatory/esp_wifi_regulatory.c` (metade sem 5 GHz), com o layout replicado (3 B / 4 B / 10 B) |
| `extract.py` | `ar x` dos 5 `.a` + `objcopy --redefine-sym` das 17 referencias de libc/soft-float + `--rename-section .rodata*=.wifiro*` |
| `genrom.py` -> `rom.ld` *(gerado)* | 2302 `PROVIDE()` com os enderecos de interface da ROM (`esp_rom/esp32s3/ld/*.ld`) + `rom_<nome>` das 17 renomeadas |
| `wifi.c` | o teste de boot (`wifishiminit`) e a tabela de roots que forca o linker a puxar o pull minimo |

### 70.2 A vtable: 120 slots, gerados do cabecalho do IDF

O struct do S3 tem 120 palavras: `_version` em +0, 118 ponteiros e
`_magic` em +0x1dc.  O gerador resolve os quatro `#if` do cabecalho para
o alvo S3 (sem `phy_common_clock`, sem os campos de C6/C5/C61, sem os de
HE, com `_slowclk_cal_get`) e confere:

* 120 campos, `_version` primeiro, `_magic` ultimo;
* `_wifi_zalloc` no slot 93 (offset 0x174);
* `sizeof == 480`, `_magic` em 0x1dc -- via `typedef char[...]` no
  `osi.h`, e de novo em runtime no `checklayout()`.

Os 118 slots-funcao tem implementacao assim distribuida (98 com
implementacao propria, 20 no `osi_stub_null`):

| grupo | slots | como ficou |
|---|---|---|
| semaforo, mutex, recursivo, fila, event group | 23 | de verdade (malloc do kernel), **sem bloquear** -- ver 70.8 |
| task (create/delay/prio/current/yield/thread-sem) | 8 | `_task_create*` devolve falha e loga; o resto responde |
| heap (`_malloc`, `_*_internal`, `_wifi_*alloc`) | 10 | `malloc/mallocz/realloc/free` do kernel |
| NVS | 12 | tabela em RAM (24 chaves, 4 KB/blob, 24 KB de teto), `commit` e' no-op |
| ISR (`_set_intr/_clear_intr/_set_isr/_ints_on/_ints_off/_is_from_isr`) | 6 | matriz + tabela do `intr.c`; o handler do blob e' chamado por `wifi_osi_isr_dispatch` |
| timers (`ets_timer`: setfn/arm/arm_us/disarm/done) | 5 | lista propria; `wifi_timer_poll()` (Fase B) dispara os vencidos |
| spin lock, `_wifi_int_disable/_restore` | 4 | `splhi/splx` (nao toca na janela) |
| tempo, random, log, mac, phy, coex, dport, `_env_is_chip`, `_version`/`_magic` | 50 | tempo = SYSTIMER; random = `randomread`; log = `vseprint`; MAC = efuse; PHY/coex = stub que loga uma vez |

`_timer_*` **nao** usa a ROM: o IDF mapeia esses slots para
`ets_timer_*`, que nao existe mais como simbolo da ROM neste IDF (foi
para `esp_rom` em fonte).  O struct `ETSTimer` (20 B) e' respeitado.

### 70.3 A ABI: tres fatos medidos (e um off-by-one que o teste pegou)

O blob e' **windowed** (`call8`); o kernel e' **call0**.  Medido com o
toolchain desta arvore e conferido no QEMU:

1. **`call8` nao gira a janela.**  Ele poe a rotacao em `PS.CALLINC` e
   nos dois bits altos do endereco de retorno, e escreve o retorno no
   `a0` *do chamado* -- o `a0` do chamador fica intacto (por isso o
   codigo windowed do GCC nao salva `a0` antes de chamar).  Quem gira e'
   o `entry` do chamado; e' o que o `l.s` ja' documentava no
   `psram_romcall`.
2. **Os argumentos 1..6 caem em `a2..a7` nos dois lados.**  Para o
   `call8`, o chamador os poe em `a10..a15` (que sao o `a2..a7` do
   chamado); para o call0, o chamador os poe em `a2..a7`.  Ou seja: um
   slot da vtable **nao pode** ser uma funcao C call0 -- ela leria os
   argumentos de `a2..a7`, que no chamado windowed sao outra coisa.
   Precisa de trampolim.
3. **Os argumentos 7+ ficam em `0(a1)` do chamador**, e o chamado os le
   em `framesize + 0(a1)`.  Como o nosso trampolim faz `entry a1, 16`
   antes de chamar o call0, os argumentos de pilha ficam 16 bytes acima
   de onde a implementacao os procura -- por isso o trampolim copia
   (so' os slots com mais de 6 argumentos, e os variadicos, pagam isso).

O trampolim, entao, e' sempre o mesmo (12 instrucoes, ~30 B):

```
	entry	a1, 16		/* gira a janela e reserva 16 B      */
	mov	a12, a0		/* guarda o retorno do blob           */
	movi	a8, N		/* osi_lastslot = N (diagnostico)     */
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts	/* wifi_osi_calls[N]++                */
	addi	a10, a9, 4*N
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
	l32r	a8, .Limpl+4*pool
	callx0	a8		/* a implementacao e' call0           */
	mov	a0, a12
	retw.n			/* devolve para a janela do blob      */
```

Detalhes que importam (todos necessarios, nao estilo):

* **`a12` e' scratch no lado do chamado.**  Para um `call8`, o `a8..a15`
  do chamado sao a *proxima* janela (livre); `a0..a7` sao o `a8..a15` do
  chamador.  Logo `a12` nao pertence a ninguem e serve para segurar o
  retorno enquanto a implementacao call0 roda (no call0 `a12..a15` sao
  callee-saved, entao ela devolve o valor intacto).
* **`entry` tem que estar em endereco de 4 bytes.**  O assembler recusa
  `entry` desalinhado ("unaligned entry instruction"); cada trampolim
  comeca com `.align 4`, e o `entry` e' a primeira instrucao (antes dele
  o codigo roda na janela do chamador).
* **A copia dos argumentos de pilha** usa `entry a1, 16` (o minimo sem o
  warning "stack decrement < 16"): le de `16(a1)` e grava em `0(a1)`,
  ate' 4 palavras (os variadicos copiam 4; `_task_create_pinned_to_core`
  copia 1; os outros nenhuma).
* **`retw.n`, nao `ret`.**  O `retw` usa os dois bits altos do retorno
  para desfazer a rotacao; o `ret` deixaria a janela girada e o proximo
  `retw` do blob iria para o lugar errado.

O off-by-one que o teste pegou: o primeiro `osi_stubs.S` indexava o pool
de implementacoes pelo *indice do campo*, mas `_version` e `_magic` nao
entram no pool.  Resultado: o slot N chamava a implementacao de N+1.  No
QEMU isso apareceu como `_mutex_create()` devolvendo o *endereco do
proprio trampolim* (o blob deixa o ponteiro da vtable em `a10` antes do
`callx8`, e a implementacao errada -- um `_delete` -- o devolvia como se
fosse o resultado) e um `semphr_delete: 42009e38 nao e' um semaforo
nosso`.  Com o contador por slot (`wifi_osi_calls[]`) o diagnostico e'
imediato: `wifi: slots chamados = 8: 8(1) 9(1) 18(1) 19(2) ...`.

### 70.4 O link: extrair, renomear, e o que vem da ROM

O problema de link nao e' o numero de simbolos, e' a **colisao de ABI**:
o kernel define `memcpy`, `memset`, `str*` e os `__divdf3` da vida
(libkern/libgcc) em **call0**, e o blob chama esses mesmos nomes em
**windowed**.  Se o linker resolver a referencia do blob para o nosso
simbolo, a chamada passa lixo nos argumentos -- corrupcao silenciosa, sem
erro de link.  Tres solucoes foram consideradas:

1. `--wrap`: nao serve, ele reescreve *toda* referencia indefinida,
   inclusive as do kernel e das libs;
2. renomear os simbolos do **kernel**: blast radius grande (libdraw,
   libinterp, libkern...);
3. **renomear a referencia dentro dos objetos do blob** (escolhida):
   `wifi/extract.py` faz `ar x` dos 5 `.a` num diretorio de build e roda
   `objcopy --redefine-sym memcpy=rom_memcpy ...` nos 106 objetos.  Nada
   nos `.a` do IDF e' tocado (os hashes estao em 70.10), e o `rom_ld`
   aponta `rom_memcpy` para o endereco de *interface* da ROM.

Sao 17 nomes: `memcpy memmove memset memcmp strcpy strncpy strncmp strlen`
e `__bswapsi2 __divdf3 __divdi3 __fixdfsi __floatsidf __moddi3 __subdf3
__udivdi3 __umoddi3`.  Todos viram `rom_<nome> = 0x...` no `rom.ld`, com
o endereco que o IDF usa (os stubs `l32r a9, lit; jx a9` de
`esp32s3.rom.ld`; eles clobberam so' o `a9` do chamador, que na ABI
windowed e' exatamente o slot do `a1` do chamado -- inofensivo).

O `rom.ld` gerado tem os **2302** simbolos de `esp_rom/esp32s3/ld/*.ld`
como `PROVIDE()` (uma definicao nossa ganha, como no link do IDF), o que
resolve os dados compartilhados que o recon identificou: `g_osi_funcs_p`
(0x3fcef940), `g_ic_ptr`, `net80211_funcs`, `g_wifi_global_lock`,
`g_intr_lock_mux`, `mac_list_lock`...  Nada disso pode ser redefinido por
nos: o blob e a ROM compartilham esses ponteiros.  E' por isso que a
faixa `0x3FCEF800..0x3FCEFA00` continua proibida (o linker do Inferno
termina a DRAM em 0x3FCEF000).

Os 28 simbolos externos do recon §2.3 ficaram assim:

| simbolo(s) | onde esta' agora |
|---|---|
| `WIFI_EVENT`, `g_mt`, `g_espnow_user_oui` | `wifi/syms.c` (dado) |
| `net80211_printf`, `pp_printf`, `phy_printf`, `puts`, `sprintf`, `hexstr2bin`, `phy_enter_critical`, `phy_exit_critical`, `coex_pti_print` | `wifi/syms.c` + trampolim em `syms_stubs.S` |
| `regulatory_data`, `regdomain_table` | `wifi/regdata.c` (gerado do fonte do IDF, 184 paises/20 perfis) |
| `mesh_*` (8), `ieee80211_vnd_mesh_*` (4), `ieee80211_init_mesh_assoc_ie`, `mt_get_peer_info` | stub `wifi_stub0` em `syms.c` (libmesh/libespnow ficam de fora: 180 KB) |
| os outros (`ic_*`, `pm_*`, `wdev_*`, `pp*`, `hal_*`, `misc_nvs_*`, `g_log_*`) | definidos pelo proprio conjunto net80211+pp+core + ROM |

O resultado do link: **nenhum simbolo indefinido**, e os tres objs do
`libcore` (o `misc_nvs`) entraram sem ajuste.

### 70.5 O `wifi_osi_funcs_register`

O simbolo e' do blob (`ieee80211_api.o`, 28 instrucoes).  Ele:

* se `g_osi_funcs_p` (dado da ROM) ja' for nao-nulo, devolve 0 sem olhar;
* recusa `NULL`, versao != 8 e magic != 0xDEADBEAF com `0x102` e uma
  linha de `net80211_printf`;
* grava o ponteiro em `g_osi_funcs_p` e devolve 0.

O nosso `wifi_shim_register()` valida o *nosso* struct antes (para o log
ser claro: "versao %d, esperada 8" / "magic 0x%ux em +0x1dc") e chama o
do blob por `wifi_callw` (= o `psram_romcall` do `l.s`).  O teste de boot
exercita os tres caminhos: versao 7 -> 0x102, magic 0 -> 0x102, e o
registro de verdade -> 0.

### 70.6 Memoria: IROM, DROM e DRAM (numeros medidos)

O kernel tem tres janelas: `.irom` (0x42000020, 4 MB), DROM
(0x3C400020, uma pagina de 64 KB por causa do bootloader) e DRAM
(0x3FC89000..0x3FCEF000, 0x66000 = 417.792 B, com a pilha de 16 KB no
topo).  A estrategia:

| o que | onde | por que |
|---|---|---|
| `.text`, `.literal`, `.iram1`, `.wifi0iram`... do blob | **IROM** | o port roda com o cache de instrucao ligado o tempo todo; a unica IRAM e' o trampoline de boot (4 KB) |
| `.rodata*` do blob (renomeado `.wifiro*`) | **DROM** | ~35 KB que nao gastam DRAM; cabe na pagina de 64 KB (um `ASSERT` no `linker.ld` avisa se passar) |
| `.data`, `.bss`, `.dram1` do blob | **DRAM** | 23,5 KB no total (data+bss+rodata do kernel crescem junto) |
| buffers de RX/TX, pilha da `ppTask` | DRAM (pool) | Fase B: 10-42 KB, cabem nos 187 KB livres |

Medido na mesma arvore, variante de **wm** (a que fica no `kernel.bin`):

| | sem WiFi | com `WIFI=1` | delta |
|---|---:|---:|---:|
| `.irom` | 360.902 | 572.282 | **+211.380** |
| DROM (`.rodata`) | 256 | 35.320 | **+35.064** |
| `.dramro` (DRAM) | 60.600 | 66.144 | +5.544 |
| `.data` | 41.009 | 46.816 | +5.807 |
| `.bss` | 84.428 | 96.636 | +12.208 |
| `kernel.bin` | 463.536 | 721.328 | +257.792 |
| `_bss_end` | 0x3fcb66cc | 0x3fcbc2bc | +0x5bf0 |
| DRAM livre (com a pilha) | 215.348 | 191.812 | **-23.536** |

Dos 211 KB de IROM, **~19 KB sao o shim** (7.526 do `osi.c`, 5.078 dos
trampolins, 3.500 da vtable, 1.156 do `wifi.c`, 2.033 dos simbolos) e
**~190 KB sao codigo do blob** -- bem menos que os 287 KB que o
`linkgraph.py` do recon estimou, porque o link real tem
`--gc-sections` e descarta *funcao* a funcao, enquanto o recon simulava
o pull por *membro* de arquivo.

O app tem 721.328 B (3,28 MB dos 4 MB da particao `factory` livres) e a
DROM ficou em 35.320 B de 64 KB (sobram 28 KB para crescer o rodata
antes de precisar de outra pagina).

### 70.7 Validacao no QEMU (evidencia)

Todas as imagens passaram pelo `ckimage.py` (entry 0x40378004, DROM com
1 pagina, um segmento IROM, congruencia de 64 KB, checksum e sha256).

**`WIFI=1` + shell** (`out/flash-inferno-wifi.bin`): o log de 70.0 e,
depois, o boot normal ate' o shell:

```
wifi: wifi_osi_funcs_register -> 0 (ok)
wifi: wifi_get_init_state() -> 1 (ok (estado inicial do blob))
wifi: slots chamados = 0:
```

(`wifi_get_init_state` devolve 1 porque o proprio `.data` do
`ieee80211_api.o` tem `01000000` em `.data.s_wifi_init_state` -- 1 e' o
estado inicial do blob, nao um erro.)

**`WIFI=1` + wm** (`out/flash-inferno-wifi-wm.bin`): o mesmo log de WiFi
e o wm subindo inteiro com o shim linkado:

```
wm: ctxt ok / wm: window ok / wm: startinput ok
wm: makescreen ok / wm: wmsrv init ok / wm: file2chan ok
wm: spawn command argv=nil
```

**`WIFI=2`** (chama `esp_wifi_init_internal` com um `wifi_init_config_t`
de 38 palavras): o blob vai muito alem do registro --

```
[wifi] chamando esp_wifi_init_internal (config 38 palavras)
[wifi] pp: pp rom version: e7ae62f
[wifi] net80211: net80211 rom version: e7ae62f
[wifi] esp_wifi_init_internal -> 0x102
wifi: slots chamados = 8: 8(1) 9(1) 18(1) 19(2) 20(1) 41(4) 44(3) 88(3)
wifi: ultimo slot = 41 (_task_get_current_task)
```

As duas linhas "rom version" sao o blob chamando a **ROM**
(`esp_pp_rom_version_get`, `esp_net80211_rom_version_get`) e imprimindo
pelo nosso `pp_printf`/`net80211_printf`: prova de que a resolucao de
simbolos da ROM esta' certa.  Os slots exercitados de verdade foram 8
(`_spin_lock_create`), 9 (`_spin_lock_delete`), 18 (`_mutex_create`), 19
(`_recursive_mutex_create`), 20 (`_mutex_delete`), 41
(`_task_get_current_task`), 44 (`_free`) e 88 (`_calloc_internal`) --
todos devolveram ponteiros validos (nenhum "nao e' um semaforo nosso"
depois do conserto do 70.3).

### 70.8 O que o `WIFI=2` mostrou: o `g_wifi_menuconfig`

O `0x102` (`ESP_ERR_INVALID_ARG`) **nao** e' falha nossa: vem de
`wifi_menuconfig_init()`, que valida o struct global `g_wifi_menuconfig`
do blob (campos em +4 = 44, +8 = 1, +52 <= 0x400, +60 <= 63, entre
outros) e o encontra zerado.  No IDF quem preenche esse struct e'
`esp_wifi_init()` -- que e' **codigo-fonte** (`esp_wifi/src/wifi_init.c`),
nao esta' no blob.  Chamar `esp_wifi_init_internal` direto pula essa
etapa.  Para a Fase B: preencher `g_wifi_menuconfig` (o struct esta'
descrito em `esp_wifi/src/wifi_init.c`) a partir do nosso
`wifi_init_config_t` antes de chamar o init; e' o primeiro item do
caminho.

Os outros itens que faltam para a Fase B, na ordem em que o init os
encontra:

1. **`g_wifi_menuconfig`** (acima) -- sem isso o init para em 0x102;
2. **a `ppTask` de verdade** (`_task_create_pinned_to_core`): hoje
   devolve 0 (pdFAIL) e loga.  Criar a kproc e' facil; o problema e' o
   *chaveamento* dentro de uma janela rotacionada (ver abaixo);
3. **bloqueio nos slots de SO** (`_semphr_take`, `_queue_recv`,
   `_event_group_wait_bits`, `_mutex_lock` em contencao): hoje devolvem
   0 e logam uma vez.  O motivo: o `setlabel/gotolabel` do Inferno nao
   salva `WINDOWBASE`; trocar de processo dentro de um `callx8` do blob
   corromperia os registradores.  Solucao (uma das duas):
   * (a) spill/restore de *todas* as janelas vivas no chaveamento
     (`WINDOWSTART` diz quais; a tabela LIFO do `trap.S` ja' sabe
     derramar/restaurar uma janela), ou
   * (b) o trampolim derrama a janela do blob e roda o kernel com
     `WINDOWBASE=0` -- mais barato, mas so' para chamadas que bloqueiam.
4. **ISR do MAC/BB**: `_set_intr` (matriz), `_set_isr` (handler) e
   `_ints_on` ja' estao ligados ao `intr.c` (`intrsethandler` novo), e
   `wifi_osi_isr_dispatch` chama o handler do blob pelo caminho
   windowed -- mas nada foi armado no silicio ainda: falta a PHY
   (`_phy_enable`) e o `wifi_hw_start`;
5. **PHY/clock/reset**: `_phy_enable/_disable`, `_wifi_clock_*`,
   `_wifi_reset_mac` sao stubs que logam.  A PHY e' o
   `register_chipv7_phy_init_param` + `phy_init_data.c` (fonte, 2.463 B);
6. **NVS**: por enquanto RAM; a Fase B grava na particao `nvs` ou no
   root FS;
7. **event loop**: `_event_post` devolve OK sem fazer nada.

O que ja' esta' pronto para a Fase B: a vtable inteira, os 28 simbolos,
o link, o `rom.ld`, o `intrsethandler` (ISR sem ligar a linha), a tabela
de timers com `wifi_timer_poll()`, o heap sobre o pool do kernel e a
instrumentacao (`wifi_osi_calls[]`, `wifi_osi_lastslot`, log por slot).

### 70.9 O que nao mudou (regressao)

* **Sem `WIFI`, nada muda**: os objetos do blob so' entram no link com
  `WIFI=1`; o `main.c` chama `wifishiminit()` dentro de `#ifdef WIFI`;
  as secoes novas do `linker.ld` (`.iram1`, `.wifi*iram`, `.wifiro*`,
  `.rodata_*`, `.dram1`) nao casam com nenhum objeto do kernel, e o
  `ASSERT` do DROM vale para a imagem sem WiFi tambem (256 B).
* Build sem WiFi refeito nesta rodada: `kernel.bin` 463.520 B (shell) e
  463.536 B (wm), `_bss_end` 0x3fcb66cc, `ckimage.py` ok.  No QEMU a
  imagem de shell sem WiFi boota ate' o shell com **zero** linhas
  `wifi:` no log -- os objetos do blob nao entram no link.  (O sha256
  nao e' o do §69.9: a arvore andou desde entao -- `.dramro` mudou de
  tamanho com a string do INITMOD, por exemplo -- mas o tamanho e a
  sequencia de boot sao os mesmos.)
* `ckimage.py` passa em todas as imagens; entry 0x40378004; DROM com 1
  pagina; app 721.328 B < 4 MB; FS na particao intacto (12 MB).
* O relogio/tick (§69) continua: o shim nao toca no SYSTIMER (usa
  `clockus()` so' para ler).

### 70.10 Artefatos e como reproduzir

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-inferno-wifi.bin` (16 MB, shell + `WIFI=1`) | 16.777.216 | `7a160b5176302acfe10fee579c2cfdce783c6690c8b0f2b730f3a1ebb1eaff75` |
| `out/flash-inferno-wifi-wm.bin` (16 MB, wm + `WIFI=1`) | 16.777.216 | `fa5bc43c875d3e05ad52547c924c20b627f45402ddc87d4f80a5334d19b41c8b` |
| `inferno-os/os/esp32s3/kernel.bin` (wm + `WIFI=1`, ELF correspondente na arvore) | 721.328 | `80c099d012c50ecf3582f7e5634bfb658278441234cdd6841ac2d5a9a9a309ff` |

Blobs do IDF usados (sha256 dos `.a`, que **nao** foram modificados):

```
f672ae92c821e58be03eb24f1cba360809b640bd2d05e30ad18f9591885e2672  libnet80211.a
cc74c574e7db5fa7ebb5831b7855c575f6efeee2872bab9527a63d6dc802d22d  libpp.a
02b0c0c669ef8672c987d39884a67705b99de020441594d277b853be95a525ca  libcore.a
1bf520efb7185067daa101baf08ad7e144ee55edb013b422fc568cfa2daa7d39  libwapi.a
038ac2bc37dc297e295811bc095d2b360a49aa0dddaa51cc4b60ce2d1b2b73f  libphy.a
```

(IDF v5.5.6; `python3 wifi/extract.py --check` imprime os hashes.)

Gravar e observar:

```
./scripts/flash.sh out/flash-inferno-wifi.bin        /dev/cu.usbmodem5CBC4437941
./scripts/flash.sh out/flash-inferno-wifi-wm.bin     /dev/cu.usbmodem5CBC4437941
```

No boot da imagem de shell, o esperado e' o bloco de 8 linhas de 70.0
(`wifi: shim`, `vtable: 120 slots`, os dois `0x102 (ok)`, `-> 0 (ok)`,
`wifi_get_init_state() -> 1 (ok`, `slots chamados = 0`), e **nenhum**
`*** fault:`.  Na de wm, o mesmo bloco e o wm subindo.

Recompilar:

```
cd inferno-os/os/esp32s3
make wifi-gen                                    # regenera os .h/.S/.ld (opcional)
make image INITMOD=/dis/sh.dis WIFI=1            # shell + shim
make image INITMOD=/dis/wm/wm.dis WIFI=1         # wm + shim
make image INITMOD=/dis/sh.dis WIFI=2            # experimento: esp_wifi_init_internal
```

### 70.11 O que fica aberto nesta rodada

* **Silicio**: toda a evidencia e' QEMU 9.2.2.  O caminho
  `entry a1,16` + `callx0` + `retw.n` e' o mesmo mecanismo validado no
  silicio pelo `wintest` (§69.4) -- mas com a diferenca de que ali o
  chamado era compilado windowed.  Se o Sticky der `*** fault` no bloco
  de WiFi, o primeiro suspeito e' o `entry`/`retw` do trampolim, e a
  imagem alternativa e' `WIFI=2` (que exercita 8 slots de verdade).
* `wifi_menuconfig` (70.8) e' o proximo passo concreto da Fase B.
* O bloqueio em janela rotacionada (70.8 item 3) e' o item de risco.
* Os `.wifiro*` no DROM ocupam 35 KB de 64 KB; quando o pull crescer
  (mesh/espnow/BT) vai precisar de uma segunda pagina DROM ou voltar
  para DRAM (o `ASSERT` avisa).
* `_log_writev` imprime o formato mas **nao** expande o `va_list` (a
  representacao do `va_list` do Xtensa e' um struct de 12 B com area de
  spill de registradores; o layout do windowed e do call0 so' coincide
  para os 6 primeiros argumentos).  Um unico sitio no caminho puxado.

## 71. Round 72: o Sticky na bateria (latch de energia U3 + wake do GT911)

O pedido desta sessao foi curto: **usar o Sticky hoje a' noite na bateria,
sem USB**.  Duas coisas impediam isso, e nenhuma delas aparece com o cabo
plugado:

1. o **latch de energia** (U3, 74AHC1G79) nunca foi fechado pelo firmware
   -- na bateria o trilho de 3,3 V so' fica de pe' enquanto o usuario
   segura o Power, e o aparelho cai ao soltar (no USB o D2 de `VIN_5V`
   segura o `PWR_EN` e mascara o problema);
2. o **touch morre em ocioso** (~1 min sem toque): com `lowpwr=3` o GT911
   entra em green mode e o toque seguinte pode nao virar report.

Este round fecha os dois, gera a imagem de wm (toolbar + About + Log) e
deixa o roteiro de teste na bateria.  Nada do que ja' funcionava mudou:
wm/toolbar/About/Log, touch, sensores, e-ink, timer/IRQ, FS na particao,
`ckimage.py` e o entry `0x40378004`.

### 71.1 Por que so' agora: o USB esconde o latch

O esquematico oficial (Seeed, KiCad, Rev 01 de 2026-06-05) tem uma folha
so' de energia (`Power.kicad_sch`, 6/10).  La' convivem dois caminhos para
o `PWR_EN` do buck-boost TPS631000 (U2, que gera o `VDD_3V3`):

```
VIN_5V --D2--> PWR_EN                      (USB plugado: trilho sempre ligado)
VSYS --Q2--D5-> PWR_EN                     (bateria: Q2 precisa conduzir)
```

O botao Power (K3) fecha o no' da tecla no GND; esse no' puxa o gate do
Q2 para baixo (via D1 + R1 10K) **enquanto a tecla esta' apertada**.  Ou
seja: na bateria, soltar o Power derruba o `PWR_EN` -- a menos que o
latch U3 esteja armado para segurar o Q2 ligado depois.  Era exatamente o
risco levantado no §63.6 do repo da sessao de botoes ("na bateria pode
desligar ao soltar").  Todo teste deste port ate' aqui foi com o cabo, e
por isso o problema nunca apareceu.

### 71.2 O latch: o que o esquematico diz (e a polaridade)

Bloco "Power up latch" / "Button power up/Power hold" da folha 6:

| pino do U3 (74AHC1G79GW) | net | chega em |
|---|---|---|
| 1 -- D  | `PWR_HOLD` | **GPIO45** do ESP32-S3 |
| 2 -- CP | `PWR_LOCK` | **GPIO46** do ESP32-S3, com **R17 1M para GND** |
| 3 -- GND | -- | GND |
| 4 -- Q  | (sem nome) | gate do **Q7** (LN237N3T5G), com **R6 100K para GND** |
| 5 -- VCC | `VDD_3V3` | saida do buck, via **D27** (o D28, de VSYS, esta' **DNP** -- cruzado no desenho) |

O caminho do Q ate' o `PWR_EN`:

```
U3.Q (pino 4) -> gate do Q7 (N-MOS, source no GND)
Q7 ligado    -> no' do gate do Q2 vai a GND (R2 100K puxa para VSYS)
Q2 (P-MOS, source em VSYS) ligado -> D5 -> PWR_EN = 1
```

A "Function Table" do proprio esquematico: na **borda de subida do CP**,
`Q = D`; com CP em 0, `Q` segura o valor (`Q0`).  Logo:

* `Q = 1` **segura** o trilho (Q7 conduz, Q2 conduz, `PWR_EN=1`);
* `Q = 0` **desliga** o trilho;
* para armar: **`PWR_HOLD` = 1 primeiro** e depois **`PWR_LOCK` 0 -> 1**
  (o repouso do CP e' 0 por causa do R17, entao "46 = 1" ja' e' a borda).

O `VCC` do U3 ser o proprio `VDD_3V3` (via D27) explica a ordem: no
power-up quem liga o trilho e' o **botao** (caminho analogico do Q2);
so' depois de o ESP32 subir o latch passa a se sustentar.  E' por isso
que o firmware tem que fechar o latch **cedo** -- ver 71.3.

Duas fontes independentes confirmam a atribuicao dos pinos e a
polaridade:

* o esquematico acima (D/CP = 45/46, Q=1 = ligado);
* o manifest do **solar_os** para esta placa
  (`boards/manifests/seeed_reterminal_sticky.toml`):

```
SOLAR_OS_BOARD_POWER_LATCH_PINS = '{GPIO_NUM_45, GPIO_NUM_46}'
SOLAR_OS_BOARD_BOOT_OUTPUTS = '{{.pin = GPIO_NUM_45, .level = 1},
                                {.pin = GPIO_NUM_46, .level = 1}, ...}'
```

  ou seja, o solar_os tambem sobe **45=1 e 46=1** no boot, e o
  `board_power_off()` dele (`src/services/solar_os_board_boot.c`) baixa os
  dois e ativa o `gpio_hold`.

**Cuidado de strapping**: GPIO45 e' o strap do `VDD_SPI` (0 = 3,3 V) e
GPIO46 tambem e' pino de strapping.  Eles so' sao amostrados no reset;
depois do bootloader sao GPIO normal.  A placa tem R17 de 1M no 46 (nivel
0 no reset) e o proprio firmware de fabrica dirige os dois -- e' o uso
previsto pelo desenho.  Mesmo assim, o `powerhold()` so' roda **depois**
de o bootloader ter carregado o app (nunca antes do flash ser lido).

### 71.3 Onde o latch e' fechado: `power.c`, no comeco do `main()`

Arquivo novo `os/esp32s3/power.c`.  `powerhold()` e' a **primeira coisa**
do `main()`, antes do `memset` do Mach, da PSRAM, do epd e do console:

```c
	bootps = splhi();
	powerhold();            /* PWR_HOLD=1, PWR_LOCK 0->1 */
	memset(m, 0, sizeof(Mach));
```

A sequencia, em registradores (sem `delay()` nem `print()` -- o clock e o
console ainda nao existem nesse ponto):

```c
	i2cpinset(PHOLD, 1); i2cpinconf(PHOLD, 0, 0);   /* D = 1 (latch de saida antes de habilitar) */
	spin(20);
	i2cpinset(PLOCK, 0); i2cpinconf(PLOCK, 0, 0);   /* CP = 0 */
	spin(20);
	i2cpinset(PLOCK, 1);                            /* borda: Q = D = 1 */
```

`i2cpinconf`/`i2cpinset`/`i2cpinread` sao do `i2c.c` e so' mexem em
IO_MUX/GPIO (nao dependem do barramento nem de init), por isso servem tao
cedo.  O `spin()` e' um laco de nops, nao o `delay()` (que depende do
SYSTIMER ja' calibrado).

Depois de armar, o `powerhold()` **religa o buffer de entrada dos dois
pads** (`FUN_IE`) sem desligar a saida: e' o que permite ler o nivel de
verdade no silicio (`i2cctl power`).  No QEMU esse readback sai 0 porque
o modelo de GPIO nao faz loopback de saida para entrada -- no Sticky ele
tem que sair `45=1 46=1`.

No `kdemoproc` (console ja' no ar) o boot imprime:

```
power: latch=assumido PWR_HOLD(gpio45)=1 PWR_LOCK(gpio46)=1 Power(gpio4)=1
```

### 71.4 Desligar de verdade e o botao de panico

`powerdown()` faz o inverso -- `PWR_HOLD = 0`, `PWR_LOCK` 0 -> 1 -- e
espera 2 s: se o trilho cair (caso normal), a CPU morre ali mesmo; se
**nao** cair (USB plugado, que segura o `PWR_EN` pelo D2), ele imprime
`power: o trilho nao caiu (USB plugado?); rearmando o latch`, **rearma o
Q para 1** e devolve -1 sem travar o sistema.  O rearme e' de proposito:
sem ele, um `poweroff` (ou um panico) com o cabo plugado deixaria o latch
em Q=0 e o aparelho morreria no instante em que o USB fosse removido.

Caminhos para chamar:

* `/dev/i2cctl`: `echo poweroff > /dev/i2cctl` desliga;
  `echo power > /dev/i2cctl` imprime o estado (latch e niveis).
* **panico pelo botao**: `powerkproc` (kproc "power") le' o GPIO4 a cada
  100 ms e desliga se o Power ficar **4 s** apertado.  Duas travas para
  nao desligar sozinho no boot: os primeiros **5 s** sao de graca (o
  usuario ainda esta' segurando o botao que ligou o aparelho) e so' conta
  depois de ver o botao **solto** uma vez.

**Conflito a resolver no merge**: esta arvore **nao tem** `buttons.c` (ele
existe na sessao paralela, `esp32-buttons`/`esp32-mesa`, e usa o GPIO4
como tecla de menu).  Se os dois forem juntados, o panico de 4 s tem que
sair (basta nao criar o kproc "power" em `kdemoproc`) -- senao um "4 long"
na gaveta do sistema vira desligamento.  O `powerhold()`/`powerdown()` em
si nao conflitam com nada.

### 71.5 O wake do GT911 em ocioso

O config de OTP desta placa tem `lowpwr=3`; depois de alguns segundos sem
toque o GT911 entra em green mode e o toque seguinte pode ser perdido (o
I2C responde, o chip esta' vivo, mas nao ha' report).  O `touch.c` ganhou
tres coisas:

1. **wake periodico**: a cada `WAKEIDLE` = 250 polls (~5 s a 20 ms por
   poll) **sem nenhum evento** e com o dedo fora (`touchb == 0`), pulsa o
   INT -- 3 ms dirigindo 1 e depois solta (entrada), a mesma sequencia
   que o `TOUCHDIAG` usou e que acordou o chip no silicio (§57.9).  Depois
   do pulso le' o status ate' 3 vezes e limpa um release pendente, sem
   injetar ponteiro nenhum.  Nao roda com o dedo na tela, entao nao corta
   toque em curso;
2. **auto-rearme**: `WAKERETRY` = 12 wakes (~60 s) sem nenhum evento e o
   chip e' rearmado inteiro pelo mesmo caminho do
   `echo touch > /dev/i2cctl` (`i2crevive` + `touchinit`, que faz ciclo de
   EN + reset e recarrega o config de OTP).  Se falhar, `touchok=0` e o
   kproc dorme (o console ainda pode rearmar);
3. **comandos novos** no `/dev/i2cctl`, para testar sem rebuild:
   `echo touchwake > /dev/i2cctl` (pulso agora) e
   `echo lowpwr N > /dev/i2cctl` (0..15; grava o config com
   `Config_Fresh=1` e o boot seguinte restaura o 3 do OTP).

O log do silicio deve mostrar, no primeiro ocioso:

```
touch: wake#1 (5 s ocioso) int=1 ok=1
touch: wake#2 (5 s ocioso) int=1 ok=1
...
```

Se o toque voltar depois de 2 min parado, o wake funcionou.  Se **nao**
voltar, o proximo passo e' `lowpwr 0` (desliga a varredura lenta; gasta
mais) -- o comando existe justamente para isso, mas precisa de console
(USB), entao nao da' para fazer na bateria.

**Por que nao `lowpwr=0` por default**: o significado exato do campo 0
nao esta' documentado no que temos do datasheet, e 0 pode virar "nunca
varre" (perderia o touch de vez).  O wake e' cirurgico e mantem o green
mode, que e' o que economiza bateria.

### 71.6 A imagem de hoje a' noite

```
cd inferno-os/os/esp32s3
make rootfs
make image INITMOD=/dis/wm/wmstart.dis WIFI=1 BEAT=1
cd ../.. && ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin \
        out/flash-inferno-power-wm.bin inferno-os/os/esp32s3/rootfs.img
```

| grandeza | valor | limite |
|---|---|---|
| app `kernel.bin` | **723.952 B** | < 4 MB (particao `factory`), 17,3% |
| DRAM livre no boot | **188 KB** | > 150 KB |
| IROM mapeado | 573.862 B (`0x8c1a6`) | -- |
| DROM | 35.320 B (`0x89f8`) | 64 KB |
| root FS | 119 qids, 104 arquivos, 257.652 B (imagem 258.432 B) | particao 12,2 MB |
| entry | **0x40378004** | `ckimage.py` ok |

`WIFI=1` foi mantido (o shim linka +211 KB de IROM e o boot continua com
188 KB de DRAM livres; nao atrapalhou o orcamento).  `BEAT=1`: o beat
continua ligado (uma linha a cada 5 s, filtrada da janela do Log), porque
na primeira noite na bateria ele e' o unico sinal de vida se algo travar;
para economizar, `BEAT=0` e' um rebuild.

**Nada do boot mudou**: a imagem usa o mesmo `wmstart` (`wm` + toolbar +
About + Log), o mesmo FS na particao, o mesmo kernel (timer/IRQ/janelas/
WiFi shim).  O que entrou foi so' o latch (dois pinos) e o wake do touch.

Artefatos (nomes para o pai gravar):

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-inferno-power-wm.bin` (16 MB) | 16.777.216 | `b2d06016a7b797672bd0053fdc3af2f1363cb93207a92ca7dceb2d99169182e8` |
| `inferno-os/os/esp32s3/kernel.bin` | 723.952 | `66cab25b3c637d81f2b5261158d83169853f20a14cb61f6035e815de582d375e` |
| `inferno-os/os/esp32s3/rootfs.img` | 258.432 | `8204b78b412db8b8cd506c44198feacc4d9890a070970e1942586ff7f0a90895` |

Obs.: esses tres arquivos sao do **mesmo build** (o `kernel.bin` acima e'
o que esta' dentro da imagem de 16 MB; o `rootfs.img` e' o do `make
rootfs` desta rodada).  O log do QEMU dessa imagem e'
`out/boot-power-final-qemu.log`; a copia do kernel para comparacao e'
`out/kernel-inferno-power-wm.bin`.  Build reproduzivel: repetir os dois
comandos acima da' os mesmos sha256 (conferido).

### 71.7 Validacao no QEMU

`out/boot-power-final-qemu.log` (65 s, `scripts/runqemu.sh`):

```
esp32s3: 8252 KB livres (188 KB DRAM + 8064 KB PSRAM), 2063 paginas
rootfs: particao 0x410000 (12224 KB): 119 qids, 104 arquivos, 257652 bytes (imagem 258432), soma d42a94e0 ok
power: latch=assumido PWR_HOLD(gpio45)=0 PWR_LOCK(gpio46)=0 Power(gpio4)=0
...
Initial Dis: "/dis/wm/wmstart.dis"
wmstart: wm + /dis/wm/toolbar.dis
wm: makescreen ok
wm: req id=2 n=31 !reshape . -1 0 0 284 210 place      (About)
wm: req id=1 n=8 task Log
wm: req id=1 n=8 delete .                               (Log nasce iconificada)
...
epd: r#3 gen=59 dirty=48+0 [0 0 400 208] draw=1172037us wait=402283us ...
beat: 12 ev=0 rd=0 poll=0 ref=3 draw=272 mem=885KB/4142 idle=48s
```

Nenhum `*** fault`/EXCCAUSE no log inteiro (0 ocorrencias), e o epd
chegou a' terceira atualizacao com desenho do wm (o QEMU emula o painel
o suficiente para o refresh -- lento, mas prova o caminho).

Os `0` no `power:` sao o QEMU (nao
emula pull-up nem loopback de saida/entrada); o que importa ali e' que a
sequencia de registradores nao derrubou o boot.  O touch nao e' emulado,
entao `poll=0` e o wake nao roda no QEMU -- ele so' se prova no silicio.

### 71.8 Roteiro no Sticky (hoje a' noite, na bateria)

Gravar (com USB, uma vez):

```
./scripts/flash.sh out/flash-inferno-power-wm.bin /dev/cu.usbmodem5CBC4437941
```

e **tirar o cabo**.  A partir daqui e' so' bateria:

1. **Ligar**: apertar o Power por ~1 s e soltar.  A tela deve mostrar o
   About (logo do Inferno) e a barra embaixo.  **Se apagar ao soltar, o
   latch nao armou** -- e' o unico teste que responde a pergunta; a tela
   de e-ink guarda a ultima imagem, entao "apagou" = ficou a imagem
   congelada e o aparelho nao responde mais.
2. **Barra**: tocar em "Log" abre a janela com o console do kernel desde o
   boot; o X fecha; "Log" reabre.  O About tem o botao de maximizar (□).
3. **Touch em ocioso** (o teste do wake): tocar uma vez (a marca do wm
   aparece), esperar **2 min sem tocar**, tocar de novo.  Deve responder
   na hora.  Se morrer, anotar depois de quanto tempo parou.
4. **Panico**: segurar o Power por ~4 s (depois de ter soltado uma vez
   desde o boot).  O aparelho desliga (imagem congela).  Apertar de novo
   liga.  Se nao desligar, o caminho do Q=0 nao esta' cortando (anotar).
5. **Autonomia**: anotar a hora do boot e a hora em que a bateria
   reclamar/morrer, com o tipo de uso (parado na tela do About vs. wm/log
   sendo usado).  Sem light sleep o consumo e' o do §64 (beat/refresh a
   cada 1,4 s quando ha' desenho); a tela parada e' o caso economico.

Se algo falhar, o que interessa para o proximo round e' **qual passo** e
**o que a tela mostrava**.  Sem USB nao ha' log; com USB o
`out/boot-*.log` do console resolve.

### 71.9 O que fica aberto

* **Polaridade do latch no silicio**: a analise do esquematico (Q=1
  segura) e o manifest do solar_os concordam, mas a confirmacao e' o
  passo 1 do roteiro.  Se o aparelho cair ao soltar, a alternativa e'
  inverter a sequencia (`PWR_HOLD=0` e a borda) -- uma linha em
  `power.c` --, mas isso contraria o desenho (Q7 e' N-MOS com source no
  GND), entao o mais provavel seria outro problema (ex.: o botao nao
  chegar a ligar o trilho).
* **Consumo medido**: nao ha' medicao de corrente nesta rodada; a
  autonomia real e' a do passo 5.  Light sleep continua fora (risco).
* **`BEAT=0`**: se a autonomia decepcionar, o primeiro corte e' o beat
  (rebuild com `BEAT=0`), depois o wake do touch mais espacado.
* **`lowpwr=0`**: testar so' com console (USB), via `echo lowpwr 0 >
  /dev/i2cctl`; se resolver o toque em ocioso sem o wake, da' para
  trocar o default.
* **Merge com a sessao de botoes**: desligar o kproc "power" (panico)
  quando o `buttons.c` entrar -- ver 71.4.
* **`/dis/sys.dis`** (repo `esp32-sys`) tem um comando `powerkey`; a
  integracao de um "desligar" na gaveta do sistema fica para o merge,
  chamando o mesmo `powerdown()` por um device de controle (o caminho
  mais curto e' o `/dev/i2cctl` acima).

## 72. Round 73: o latch nao segurava no silicio (o pad nao dirigia)

O §71 entregou o latch (PWR_HOLD=GPIO45, PWR_LOCK=GPIO46) e o teste na
bateria falhou: **ao desconectar o USB o aparelho morre**, mesmo com o
boot imprimindo `PWR_HOLD(gpio45)=1 PWR_LOCK(gpio46)=1`.  O panic
(Power 4 s) parecia desligar com o USB plugado.  Este round investiga,
corrige a configuracao do pad e deixa o diagnostico para o silicio.

### 72.1 O que o readback mentia

`powerstatus()` lia `GPIO_IN1` (o nivel do pad) e via 1 nos dois pinos.
Isso parecia provar que os pads dirigiam -- mas o `i2cpinconf()` do
i2c.c so' mexe em duas coisas:

1. IO_MUX (`MCU_SEL = GPIO`);
2. `GPIO_ENABLE_W1TS` (habilita o driver de saida).

Para a saida chegar no pad, o **GPIO matrix** precisa de mais:

* `GPIO_FUNCn_OUT_SEL_CFG = 256` (`SIG_GPIO_OUT_IDX`): sem isso o pad e'
  dirigido pelo *sinal selecionado no matrix*, e nao pelo registrador
  `GPIO_OUT`.  Escrever `GPIO_OUT_W1TS` nao muda nada no pino; e o
  `GPIO_IN` le' o nivel do outro driver -- **1 nos dois pinos**, que foi
  exatamente o que o log mostrou;
* `GPIO_PINn_REG.PAD_DRIVER = 0` (push-pull).  Com 1 (open-drain), "1"
  solta o pad em vez de dirigir 1.

Sem uma borda de verdade no CP, o 74AHC1G79 nunca amostra o D -- Q fica
em 0 (R6 puxa o gate do Q7), o Q2 nao conduz e o `PWR_EN` so' fica alto
enquanto o USB segura pelo D2.  Bate com o sintoma: **no USB fica, na
bateria morre**.  (O panic nao cortava o trilho de verdade; a tela de
e-ink fica parada e parece desligado.)

Referencias conferidas no IDF local
(`components/soc/esp32s3/register/soc/`): `GPIO_FUNC45_OUT_SEL_CFG_REG =
0x608` / `FUNC46 = 0x60C` (`0x554 + 4*pino`), `GPIO_PIN45_REG = 0x128`
(`0x74 + 4*pino`), `PAD_DRIVER = BIT(2)`, `SIG_GPIO_OUT_IDX = 256`
(`soc/gpio_sig_map.h`), `GPIO_ENABLE1_W1TS = 0x30`, `GPIO_IN1 = 0x40`.

### 72.2 O que mudou no `power.c`

`padout(pino, nivel)` agora faz a configuracao **explicita e na ordem
certa**:

```
1. latch do valor em GPIO_OUT / GPIO_OUT1 (antes de habilitar o driver)
2. GPIO_PINn_REG.PAD_DRIVER = 0                 (push-pull)
3. GPIO_FUNCn_OUT_SEL_CFG = 256                 (a saida vem do GPIO)
4. IO_MUX: MCU_SEL=GPIO(1), FUN_DRV=3, FUN_IE + FUN_PU
5. GPIO_ENABLE / GPIO_ENABLE1 (W1TS)            (habilita o driver)
```

e o arme virou `powerarm(mode)` com estrategias selecionaveis em runtime:

| modo | sequencia | para que |
|---|---|---|
| 0 (A) | D=45=1, 1 ms, CP=46 0->1 | o caso do esquematico (default) |
| 1 (B) | D=46=1, 1 ms, CP=45 0->1 | se as nets estiverem trocadas |
| 2 (C) | D=45=1, CP=46 1->0->1 | borda dupla (CP ja' alto no boot) |
| 3 (D) | A + GPIO39=0 | `EN_BAT_CHGn` como o solar_os (habilita carga) |
| 4 (E) | A com duas bordas no CP (~5 ms entre elas) | se uma borda so' nao pegar |
| 5 (F) | D=45=0, CP=46 0->1 | se a polaridade estiver invertida (Q=0 segura) |

**Keeper**: o kproc "power" rearma o latch a cada **500 ms**
(`powerarm(latchmode)`, idempotente: D=1 + borda).  Cobre o caso de o U3
perder o estado num glitch do trilho (troca VBUS->bateria) enquanto o
ESP32 continua vivo.  `powerdown()` desliga o keeper antes de cortar.

O `powerhold()` continua sendo a primeira coisa do `main()` (antes do
console): no boot o pad e' configurado e o latch armado em ~250 ms.

### 72.3 Diagnostico no console

| comando (`echo ... > /dev/i2cctl`) | o que faz |
|---|---|
| `pads` | dump cru: `GPIO_OUT1`, `GPIO_ENABLE1`, `GPIO_IN1`, `GPIO_STRAP` e, por pino, `IO_MUX`, `OUT_SEL`, `PINn_REG` (PAD_DRIVER), IN/OUT/EN |
| `padtest` | poe 0 e le' o IN, poe 1 e le' o IN; imprime `DIRIGE`/`NAO DIRIGE` |
| `holdtest` | solta os dois pads (Hi-Z) e espera 2 s: se sobreviver, **quem segura e' o U3** (Q=1), nao o ESP32 |
| `arm 0..4` | arma com a estrategia da tabela acima e imprime o estado |
| `power` | `latch=assumido modo=N keeper=1 PWR_HOLD=.. PWR_LOCK=.. Power=..` |
| `poweroff` | Q=0 (corta), com rearme se o USB segurar |
| `beepbeat on\|off` | tique de 2 s no buzzer: **sinal de vida sem UART** (o unico jeito de saber, na bateria, se o trilho caiu ou se o chip so' reiniciou) |

No boot, `kdemoproc` imprime o `powerstatus()` **e** o `powerdump()`:

```
power: latch=assumido modo=0 keeper=1 PWR_HOLD(gpio45)=1 PWR_LOCK(gpio46)=1 Power(gpio4)=1
power: modo=0 latch=assumido
power: gpio out1=... en1=... in1=... strap=...
power: gpio45 iomux=... outfsel=00000100 pinreg=... (pad_driver=0) in=1 out=1 en=1
power: gpio46 iomux=... outfsel=00000100 pinreg=... (pad_driver=0) in=1 out=1 en=1
```

O que se espera no Sticky: `outfsel=00000100` (256), `pad_driver=0`,
`en=1` nos dois, IO_MUX com `MCU_SEL=1` e IE+PU.  No QEMU tudo sai 0
(o modelo nao implementa IO_MUX/OUT_SEL) -- o dump so' vale no silicio.

### 72.4 Matriz de teste na bateria

Antes de qualquer codigo, o teste que separa os caminhos:

1. com o USB ligado, **desconectar segurando o Power**: se continuar vivo
   enquanto segura e morrer ao soltar, o caminho analogico (botao ->
   Q2 -> PWR_EN) e a bateria estao bons e o problema e' so' o latch; se
   morrer mesmo segurando, o problema e' outro (caminho da bateria).
2. boot com a imagem nova (USB) e desconectar: o keeper + `OUT_SEL`
   devem segurar.
3. se morrer: replugar e, no console, `arm 1`, desconectar; depois
   `arm 2`, `arm 3`, `arm 4` -- cada um muda a estrategia sem recompilar.
4. `padtest` e `pads` dizem se o pad dirige e o que os registradores tem;
   `holdtest` mostra se o U3 sozinho segura.
5. **beepbeat** (o teste sem UART): com o USB ligado,
   `echo beepbeat on > /dev/i2cctl`; desconectar.  Se o tique de 2 s
   continuar, o aparelho esta' vivo na bateria (o problema nao e' o
   trilho).  Se parar e voltar depois de ~2 s, houve **reset** (o chip
   reiniciou, o trilho ficou).  Se parar de vez, o trilho caiu -- ai' e'
   o latch de verdade.

### 72.5 Artefatos

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-power-diag.bin` (16 MB, imagem do round 73) | 16.777.216 | `3fc077e5d601d2c938ea23a7de534620cd634612e690aac5c1c3a9518cd6fb77` |
| `inferno-os/os/esp32s3/kernel.bin` | 726.064 | `4a982d8eec8d57896060f034b2e458464f47ecb63122485a0f8f0469fe093594` |

A imagem do §71 (`out/flash-inferno-power-wm.bin`, `b2d06016...`) fica
como referencia do que falhou; **a de teste e' a `flash-power-diag.bin`**.
Versoes intermediarias (`4863c574...`, `574c1c98...`) chegaram a ser
enviadas; nesta ficaram o modo 5 (polaridade invertida) e o `beepbeat`.
Quem gravou a `4863c574` pode testar os modos 0..3 e **nao deve usar
`arm 4`** (aquela versao dirigia o GPIO40, que e' entrada).

### 72.6 O que fica aberto

* **Confirmar no silicio** que `outfsel=256`/`pad_driver=0` fazem o pad
  dirigir (`padtest`) e que o latch segura (`holdtest`/bateria).
* Se o pad dirigir e o latch ainda nao segurar: o suspeito passa a ser o
  U3 (VCC via D27, Q -> Q7) e o caminho de medida e' o `holdtest` com o
  USB fora; nesse caso a alternativa e' o modo 1 (nets trocadas).
* O panic de 4 s e' seguro apenas se o Q=0 cortar de verdade; com o USB
  plugado ele nao corta e o `powerdown()` rearma (comportamento
  documentado no §71.4).

### 72.7 Arvore de decisao (resultado do silicio -> proximo passo)

| observacao no silicio | leitura | proximo passo |
|---|---|---|
| `padtest` diz **NAO DIRIGE** | o pad nao esta' sendo dirigido (OUT_SEL/PAD_DRIVER/IO_MUX) | comparar o dump `pads` com o esperado (`outfsel=100`, `pad_driver=0`, `en=1`) e corrigir o `padout()` |
| `padtest` **DIRIGE** e `holdtest` imprime "sobreviveu 2 s" | o U3 esta' armado (Q=1) com o USB | testar na bateria **ligando pelo botao** (nao desconectando com ele ligado) |
| `beepbeat` continua na bateria | o trilho esta' de pe': o problema nao e' o latch | investigar o reset na troca de VBUS (teste do reset) |
| `beepbeat` para e volta ~2 s depois | houve reset, nao queda de trilho | idem |
| `beepbeat` para de vez | trilho caiu: o latch nao segura | `arm 5` (polaridade invertida); se funcionar, `POWERMODE=5` no default |
| `arm 5` tambem cai | nem Q=1 nem Q=0 seguram | `arm 1` (nets trocadas) e, se nada, o problema e' eletrico (U3/Q7/D27) |

`make image ... POWERMODE=N` (0..5) grava a estrategia de arme no boot, para
a imagem final nao depender de comando no console.

### 72.8 Variantes prontas por `POWERMODE` (para nao depender de comando)

Como o `arm N` precisa de console (USB), as variantes com a estrategia no
boot ja' estao construidas -- mesma imagem, so' o `powerhold()` muda:

| arquivo | POWERMODE | boot arma com | sha256 | app sha256 |
|---|---|---|---|---|
| `out/flash-power-diag.bin` | 0 (default) | D=45=1, CP=46 0->1 | `3fc077e5d601d2c938ea23a7de534620cd634612e690aac5c1c3a9518cd6fb77` | `4a982d8e...93594` |
| `out/flash-power-mode5.bin` | 5 | D=45=0, CP=46 0->1 (polaridade invertida) | `366823f1d7f71aa43fe6d2a2fecdf40d6f7950f1cfbf093918432deb808a3584` | `6895a410...5ec1` |
| `out/flash-power-mode1.bin` | 1 | D=46=1, CP=45 0->1 (nets trocadas) | `e82df9451c31a10cd6ed00731113d99f36471f549af21744226139604828d9e4` | `b593cc9c...0f69` |

O `Makefile` ganhou `POWERMODE=N` (0..5) e a dependencia
`power.o: power.c $(IMGSTAMP)` -- sem ela o make reusava o `power.o` da
build anterior e as variantes saiam identicas (aconteceu na primeira
tentativa).

## 73. Round 74: a Mesa 2 no kernel atual (latch + touch + WiFi)

O round 72 da Mesa (`/Users/anderson/repos/esp32-mesa`) foi validado no
QEMU sobre um **snapshot do round 69** do kernel, sem `power.c`,
`touch.c` wake nem WiFi.  Esta rodada integra os deltas da Mesa no kernel
**atual** (round 69-73), sem trocar o kernel deles.  O objetivo e' um so':
o Sticky ligar na bateria (latch), acordar com touch e abrir a Mesa com
`INITMOD=/dis/mesa.dis` -- e o partial do epd funcionar de verdade.

### 73.1 O que veio do `esp32-mesa` (e o que nao veio)

| arquivo | mudanca |
|---|---|
| `os/esp32s3/epd.c` | 3 correcoes do R1 (`out/mesa2-epd.patch`): `prevfb` alocado no r#1, `snapfb` (frame congelado do refresh), full forcado quando a uniao suja cobre >90%; `epdbusy()` |
| `os/esp32s3/conf.c` | `&buttonsdevtab` no `devtab[]` (#B) |
| `os/esp32s3/buttons.c` | **novo**: 3 botoes (GPIO4 Power/5 Up/6 Down), debounce/long/repeat, `/dev/buttons{,ctl,info}`; **nao** toca GPIO45/46 |
| `os/esp32s3/main.c` | `#B` no bind (B=7), `buttonsinit()`/kproc depois de `sensorsinit()`, bloco `MESATEST` (tap/swipe/fbdump, so' QEMU) |
| `os/esp32s3/Makefile` | `buttons.o` em AOBJ/clean, `BUTTONSTEST`, `MESATEST` no CFLAGS/IMGCONF, `buttons.o: buttons.c $(IMGSTAMP)` |
| `os/esp32s3/fns.h` | `buttonsinit/kproc/ok`, `epdbusy()` |
| `rootimg/` | `dis/mesa.dis` (31.352 B), `dis/lib/{yaml,mesaschema}.dis`, `etc/mesa.yaml`, `fonts/{mesa(9),lucida(20),notoemoji(2)}`, `icons/tk/{maxf,ok,task,vitasmall}.bit`, `mnt/mesa/` vazio |

**Nao copiados**: `main.c`/`epd.c`/`conf.c`/`Makefile`/`fns.h` inteiros,
`clock.c`, `intr.c`, `trap.*`, `l.s`, `linker.ld`, `devsensors.c` e os
`wm`/`tkclient`/`titlebar` da Mesa -- o repo ja' tinha os rounds 67/69/71
mais novos e o `power.c` do round 73 e' o dono do latch.  O
`power.c`/`touch.c`/shim WiFi **nao foram tocados** nesta rodada.

O FS da Mesa nao tem os `.b` (o repo principal nao tem `appl/mesa/`);
`rootimg/dis/mesa.dis` e' o artefato compilado do round 72.

### 73.2 FS e build

```
make rootfs
#   rootfs.img 413.856 B: 160 qids, 139 arquivos, 412.848 B de dados,
#   soma 09a800c9 -- /mnt/mesa existe como diretorio vazio (bind do #s)
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1
#   kernel.bin 733.424 B, 5 segmentos, entry 0x40378004, ckimage OK
```

`WIFI=1` **cabe**: o app usa 733 KB da particao `factory` (4 MB) e o FS
de 414 KB fica na particao `rootfs` (12 MB).  `.imgconf` final:
`/dis/mesa.dis||||||||||1||||1||||||1|` (EPDPARTIAL=1, BEAT=1, WIFI=1;
`POWERMODE` default 0).  `MESATEST` fica **fora** da imagem entregue (o
roteiro sintetico so' existe no build de teste).

### 73.3 QEMU

Boot da imagem final (`out/mesa-night-boot-qemu.log`), sem fault:

```
bind c=1 p=2 s=3 e=-1 i=4 m=5 S=6 B=7
power: latch=assumido modo=0 keeper=1 PWR_HOLD(gpio45)=0 PWR_LOCK(gpio46)=0 Power(gpio4)=0
buttons: os tres gpios em 0 -- sem botoeira (QEMU nao emula o pull-up); driver desligado
rootfs: particao 0x410000 (12224 KB): 160 qids, 139 arquivos, 412848 bytes ... soma 09a800c9 ok
mesa: /etc/mesa.yaml ok (7 workspaces)
mesa: input: pointer=1 buttons=0 log=1
mesa: /mnt/mesa/status e /mnt/mesa/ctl prontos
mesa: refresh #1 full (primeiro frame, init)
epd: r#1 ... part=0 nchg=0
mesa: refresh #2 partial (clock) 44/96000 px 0% bands=1 [336 11 343 21]
epd: r#2 ... part=1 nchg=44
```

`power:` sai com os registradores em 0 **no QEMU** (o modelo nao
implementa IO_MUX/OUT_SEL; ver §72.3).  No silicio o esperado continua
`outfsel=00000100`, `pad_driver=0`, `en=1`; esta imagem usa o `power.c`
do round 73, sem alteracao.

Roteiro sintetico (`MESATEST=1`, so' QEMU) -- `out/mesa-night-dump2-qemu.log`,
9 gestos, 20 refreshes, **sem panic/fault**; a Mesa e o epd concordam no
`part` (tabela em `out/mesa-night-refresh.tsv`):

| gesto | Mesa | epd |
|---|---|---|
| tap ficha 01 | full 18807 px | `part=0 nchg=18807` |
| ack pestana 02 | partial 218 px | `part=1 nchg=218` |
| tap ficha 02 (log) | full 8779 px | `part=0 nchg=8779` |
| swipe vertical no log | partial 7208 px | `part=1 nchg=7208` |
| tap mesa | full 21966 px | `part=0` (cinza no destino) |
| ack pestana 03 | partial 60 px | `part=1 nchg=60` |
| tap ficha 03 | full 20348 px | `part=0 nchg=20348` |
| swipe p/ ficha 04 | full 3394 px | `part=0 nchg=3394` |
| ficha 07 (4 tons) | full 27756 px | `part=0` (cinza) |
| voltar a mesa | full 37142 px | `part=0` (L2/cinza) |

Sete dos nove `MESADUMP` sairam limpos (o relogio de 1 min dispara um
partial durante o dump longo e corrompe o RLE de dois deles -- artefato
do QEMU, nao da Mesa).  A home e' **pixel a pixel** a da referencia:
`out/mesa-night2-01-home.png` tem a mesma sha256 de
`esp32-mesa/out/mesa2-01-home.png` (`73866e5e...`).  Ficha 02, log
rolado, mesa com foco, ficha 04, ficha 07 e mesa2 estao em
`out/mesa-night2-0*.png`; as diferencas para os PNGs da Mesa sao o
relogio (00:01 vs 00:04) e o proprio log do `MESATEST`.

### 73.4 Artefatos e gravacao

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-mesa-night.bin` (16 MB) | 16.777.216 | `4dd01518d49fe588652d5676767732aa447636f1f07b0c731bbf6071c9be72e0` |
| `inferno-os/os/esp32s3/kernel.bin` | 733.424 | `a9f53a5a29e33bfe52b8f21c0263cfca699cde069b98503bee5cc9e2a132f714` |
| `inferno-os/os/esp32s3/rootfs.img` | 413.856 | `9019170ea777a119cec39de63e9bcbb1118d2d01156dbc13c7dd20a58127a851` |
| `rootimg/dis/mesa.dis` | 31.352 | `c618bae67482e5f45d397773f2f60bc09fdf34a9190926b019b6d3ada03cb5e2` |

```
./scripts/flash.sh out/flash-mesa-night.bin /dev/cu.usbmodem5CBC4437941
# ou: python -m esptool --chip esp32s3 --port <porta> --baud 921600 \
#     write_flash --flash_mode dio --flash_size 16MB 0x0 out/flash-mesa-night.bin
```

`ckimage.py`: OK, 5 segmentos, entry **0x40378004**, checksum `0x40`;
saida em `out/ckimage-mesa-night.txt`.  A imagem de 16 MB e' a mesma que
foi bootada no QEMU (sha identico ao do `out/mesa-night-boot-qemu.log`).

### 73.5 O que esperar no Sticky

1. Boot na bateria: `power: latch=assumido ...` (com `outfsel=100`,
   `en=1`), `bind ... B=7`, `buttons: gpio 4(power) 5(up) 6(down)`,
   `mesa: /etc/mesa.yaml ok (7 workspaces)`,
   `mesa: input: pointer=1 buttons=1 log=1`,
   `mesa: /mnt/mesa/...`, `mesa: refresh #1 full`, `epd: r#1`.
2. A tela e' a mesma de `out/mesa-night2-01-home.png` (a home da fase 1).
3. Toque numa ficha: abre full; **pestana 02**: workspace 02 com o log;
   swipe vertical rola; **‹ mesa** volta.  Ack/tick/relogio saem
   `partial`; abrir/fechar ficha sai `full` (cinza no destino ou >90%).
4. Botoes: ↑/↓ movem foco/rolam, Power curto abre/volta, Power longo
   volta; o tick do release e' do `buttons.c`.
5. Se o painel nao responder, o boot segue (mesmo contrato dos outros
   drivers); `/dev/buttonsinfo` mostra `ok 1` no silicio.

Limitacoes: o parcial foi validado no QEMU (decisao + planos), **nao no
painel**; o `wave=`/fantasma continuam para a bancada.  O shim WiFi
continua so' a vtable/teste (`slots chamados = 0`), sem link.  O `/mnt/sys`
do `esp32-sys` nao foi integrado (fora do escopo).  O `mesa.b`/`yaml.b`
nao vivem neste repo -- so' os `.dis` no `rootimg`.

---

## 74. Round 75: som desligado por padrao e a ficha 06 (SISTEMA) interativa

Duas mudancas de produto nesta rodada: (1) a botoeira fisica nao podia
mais apitar sozinha no release -- o `beep(2000, 20)` do `buttons.c` era
ligado por padrao e o usuario quer o silencio; (2) a ficha 06 "sistema"
deixava de ser um metric estatico do YAML e virava a lista de ajustes do
design (`out/vl-sistema.png`), com o toggle do som coerente com o kernel.
O FS da raiz e' read-only e **nao** houve escrita em flash: o som volta a
off no reboot (comportamento desejado e documentado em §74.7).

### 74.1 Arquivos alterados

| arquivo | mudanca |
|---|---|
| `inferno-os/os/esp32s3/buttons.c` | global `sound` (default **0**); `/dev/buttonsctl` aceita `sound on\|off` e `tick on\|off` (e `0\|1`); o beep do release so' toca com `sound && tick`; log de boot; `buttonsinfo` com `sound N`/`tick N` na frente; `BUTTONSTEST==2` (so' teste) |
| `inferno-os/os/esp32s3/main.c` | `MESATEST==3` (so' QEMU): abre a ficha 06, liga/desliga o som pelo toque e abre a ficha 07 pelo "sobre" |
| `esp32-mesa/inferno-os/appl/mesa/mesa.b` | ficha 06: `drawsystem()` com som/bateria/memoria/sobre, alvos de 32 px, toggle coerente com o kernel; `kernelgetsound()`/`kernelsetsound()`; `readbattery()`; `ctl sound` grava no global; `mesa: som ...` no boot |
| `rootimg/dis/mesa.dis` | recompilado (35.284 B) |
| `inferno-os/os/esp32s3/rootfs.img`, `rootfs-full.c`, `rootfs-full.h` | `make rootfs` |
| `docs/port-plan.md` | esta secao |

**Nao tocados**: `epd.c`, `power.c`, `touch.c`, o shim WiFi, `flash.c`, o
FS e o `ckimage.py`.  O `mesa.b` continua no repo da Mesa (este repo nao
tem `appl/mesa/`); so' o `.dis` compilado entra no `rootimg`.

### 74.2 Kernel: o global `sound` (`buttons.c`)

```c
/*
 * Global do som: 0 = desligado (padrao).  O release so' apita com
 * sound==1.  E' o estado do sistema, nao um detalhe do driver.
 */
int	sound = 0;
```

- O `tick` continua separado (nasce 1); o apito efetivo e'
  `sound && tick`.  Assim `tick off` continua sendo o "mudo so' do
  release" e `sound off` e' o mudo mestre que a ficha 06 controla.
- `buttonsinit()` imprime, em **qualquer** caminho (inclusive no QEMU,
  antes de detectar "os tres gpios em 0"):

  ```
  buttons: som desligado (padrao)
  ```

- `/dev/buttonsctl`:

  | escrita | efeito |
  |---|---|
  | `sound on` / `sound off` | liga/desliga o global na hora; `1`/`0` tambem valem; na mudanca imprime `buttons: som ligado` ou `buttons: som desligado` |
  | `tick on` / `tick off` | permite/proibe o tick do release (o `tick 0\|1` antigo continua valendo) |
  | `debug`, `debounce`, `long`, `repeat`, `reset` | como antes |

- `/dev/buttonsinfo` mudou de ordem por um motivo concreto: o parser
  `fields()` do `mesa.b` devolve no maximo 8 tokens, e a Mesa precisa ler
  `sound`.  O comeco da linha agora e'

  ```
  ok 1 test 0 sound 0 tick 1 gpio 4(power) 5(up) 6(down) level ...
  ```

  O `buttonspresent()` (que so' olha `ok`) e o resto dos campos nao
  mudaram de significado.
- O estado e' **so' RAM**: nao ha' setor de configuracao, `/etc` e'
  read-only e um write de flash enquanto a particao `rootfs` esta' mapeada
  nao e' aceitavel sem um setor/CRC proprios.  `sound on` vale ate' o
  reboot; depois dele o boot volta a `som desligado (padrao)`.
- O global e' `extern`-visivel (nao `static`); se um dia um
  `/mnt/sys/sound`/`devsys` precisar ler o estado, e' `extern int sound`.

### 74.3 Mesa: a ficha 06 (SISTEMA)

O corpo da ficha continua `ficharect()` = (8,36)-(392,195), 384x159.  A
ficha 06 agora tem **4 linhas de 32 px** + rodape de 13 px:

| linha | y | esquerda | direita | acao |
|---|---|---|---|---|
| 0 | 36..68 | `som` | `ligado`/`desligado` + caixa 16x16 | **alvo**: alterna o global |
| 1 | 68..100 | `bateria` | `/mnt/sys/battery` ou `—` | leitura |
| 2 | 100..132 | `memória` | `dram 41 KB · psram 2,1 MB` (do YAML) | leitura |
| 3 | 132..164 | `sobre` | `4e` + chevron desenhado | **alvo**: abre a ficha 07 |

O rodape (168 px) e' `orientação · escala: em breve`, texto sem alvo --
nao ha' consumidor para orientacao nem escala nesta fase e o design manda
nao inventar um controle falso.  O alvo do toque e' a **linha inteira**
(384x32 >= 32 px); a linha de leitura nao pinta nada, a de acao e' a
unica que muda.

**Estado do toggle (R18).**  Desligado = caixa 16x16 vazia (borda 1 px) e
o texto `desligado`; ligado = caixa **invertida** (L0 cheio) com a marca
em papel e o texto `ligado`.  Tudo L0/L3, entao o commit e' parcial de
tinta; nao ha' switch deslizante nem cinza.  O toque na linha 0 escreve
`1 - st.sound` no kernel, releitura antes (`kernelgetsound()`) para o
estado exibido nunca mentir; a linha 3 chama `openws(st, 6)` (a ficha 07,
4 tons/full).

**Coerencia com o kernel.**  `st.sound` e' so' espelho:

- no init: `st.sound = kernelgetsound()`; log `mesa: som desligado
  (global do kernel; ficha 06 alterna)`;
- ao abrir a ficha 06 (`openws`), ao tocar a linha e no `ctl sound`, o
  valor e' relido/escrito em `/dev/buttonsinfo` / `/dev/buttonsctl`;
- o `tick(st)` da propria Mesa (tap/swipe) usa o mesmo `st.sound`: com o
  toggle desligado, a Mesa nao pia em gesto nenhum; ligando, o proprio
  commit do toggle apita (ack) e os gestos seguintes tambem.

**Bateria.**  `readbattery()` abre `/mnt/sys/battery`, pega a primeira
linha e mostra; o `/mnt/sys` do `esp32-sys` ainda nao esta' integrado,
entao a linha mostra `—` (travessao; o GenPunct da fonte cobre U+2014) e
o log diz `mesa: bateria: /mnt/sys/battery ausente`.  Quando o arquivo
existir, o valor aparece sem recompilar a Mesa.

**Memoria.**  Vem do tile da ficha 06 no YAML (`source` = `⚙ 78 %|dram 41
KB;psram 2,1 MB`): o `|` separa o resumo do painel do detalhe; o `;` vira
` · `.  O painel 06 da mesa continua mostrando o resumo do YAML.

**Sobre.**  O valor `4e` e' o `source` do tile da ficha 07 (o `drawabout`
ja' fazia isso); o chevron e' desenhado com dois fios (nao depende de
glifo).  O toque abre a ficha 07, que e' 4 tons e sempre full -- o mesmo
caminho da pestana 07.

**`/mnt/mesa/ctl`.**  `sound on|off` agora chama `kernelsetsound()` (antes
so' mexia no `st.sound` local) e, se a ficha 06 estiver aberta, redesenha.
O help do ctl e o `status` (`sound N`) continuam.

### 74.4 FS e build

O `.b` vive em `/Users/anderson/repos/esp32-mesa` (o repo principal nao
tem `appl/mesa/`).  Compilar e copiar **so'** o `.dis`; nada de kernel da
Mesa:

```
cd /Users/anderson/repos/esp32-mesa/inferno-os
../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
cp ../rootimg/dis/mesa.dis /Users/anderson/repos/esp32/rootimg/dis/mesa.dis

cd /Users/anderson/repos/esp32/inferno-os/os/esp32s3
make rootfs
#   rootfs.img 417.792 B: 160 qids, 139 arquivos, 416.780 B de dados,
#   soma 0x9ba90694 -- /mnt/mesa existe como diretorio vazio (bind do #s)
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1
#   kernel.bin 733.824 B, 5 segmentos, entry 0x40378004, ckimage OK
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin \
    out/flash-mesa-config.bin inferno-os/os/esp32s3/rootfs.img
```

`.imgconf` final: `/dis/mesa.dis||||||||||1||||1||||||1|` (EPDPARTIAL=1,
BEAT=1, WIFI=1; `POWERMODE` default 0).  **`MESATEST`/`BUTTONSTEST` ficam
fora da imagem entregue**: o `MESATEST==3` e o `BUTTONSTEST==2` sao codigo
de teste compilado so' nos builds de validacao (confirmado com
`strings kernel.bin | grep -c 'BUTTONSTEST\|mesatest3\|MESADUMP'` = 0).

### 74.5 QEMU

Boot da imagem final (`out/mesa-config-boot-qemu.log`), sem fault:

```
bind c=1 p=2 s=3 e=-1 i=4 m=5 S=6 B=7
power: latch=assumido modo=0 keeper=1 ...
buttons: gpio 4(power) 5(up) 6(down), pull-up interno, nivel inicial 0 0 0
buttons: som desligado (padrao)
buttons: os tres gpios em 0 -- sem botoeira (QEMU nao emula o pull-up) ...
mesa: /etc/mesa.yaml ok (7 workspaces)
mesa: input: pointer=1 buttons=0 log=1
mesa: som desligado (global do kernel; ficha 06 alterna)
mesa: /mnt/mesa/status e /mnt/mesa/ctl prontos
mesa: refresh #1 full (primeiro frame, init)
epd: r#1 ... part=0 nchg=0
```

Roteiro sintetico `MESATEST=3` (`out/mesa-config-test3-qemu.log`, imagem
de teste `out/flash-mesa-config-test3.bin`): abre a ficha 06, toca a linha
do som (liga), abre a ficha 07 pelo "sobre", volta e desliga o som.  A
tabela Mesa/epd:

| gesto | Mesa | epd |
|---|---|---|
| abrir a ficha 06 pela pestana | ack partial 60 px + full 21605 px | `r#2 part=1 nchg=60`; `r#3 part=0 nchg=21605` |
| som desligado -> ligado | **partial 197 px** `bands=2 [28 45 389 213]` | `r#4 part=1 nchg=197` |
| sobre -> ficha 07 | full 29615 px | `r#5 part=0` (full; `nchg=0` e' a contagem do epd, o full manda o frame) |
| som ligado -> desligado | **partial 174 px** `bands=1 [310 45 389 59]` | `r#10 part=0` (o epd promoveu a full por `gmax=1,57 s` no QEMU; no painel o esperado e' partial) |

Trechos do log que provam o encadeamento (ordem real):

```
mesatest3: tap na linha som (200,52) -> ligar
buttons: som ligado            <- kernel, durante o write do ctl
mesa: som ligado (global do kernel)
buzzer: 2000 Hz por 20 ms      <- ack da Mesa, ja' com o global ligado
mesa: refresh #4 partial (tap) 197/96000 px 0% bands=2 [28 45 389 213]
...
mesatest3: tap na linha som (200,52) -> desligar
buttons: som desligado
mesa: som desligado (global do kernel)
mesa: refresh #11 partial (tap) 174/96000 px 0% bands=1 [310 45 389 59]
```

Nao ha' `buzzer:` depois do `som desligado` -- o toggle off e' silencioso e
o visual confirma.  Os screenshots do QEMU sao
`out/mesa-config3-01-sistema-off.png` (caixa vazia, "desligado") e
`out/mesa-config3-02-sistema-on.png` (caixa invertida com X, "ligado");
sao a mesma composicao dos dumps `MESADUMP sistema-off/sistema-on`.

O gate do beep do kernel foi validado em separado, com a imagem de shell
`BUTTONSTEST=2` (release de Down a cada ~7 s simulados):
`out/buttons-sound-qemu.log`.  Antes do `echo sound on > /dev/buttonsctl`
os pares `6 down`/`6 up` saem **sem** `buzzer:`; depois do write cada
release sai com `buzzer: 2000 Hz por 20 ms`; depois do `echo sound off`, os
pares voltam a sair sem beep:

```
buttons: som desligado (padrao)
... 6 down / 6 up ...            (sem buzzer)
echo sound on > /dev/buttonsctl
buttons: som ligado
... 6 down / 6 up ...
buzzer: 2000 Hz por 20 ms        (release depois do sound on)
...
echo sound off > /dev/buttonsctl
buttons: som desligado
... 6 down / 6 up ...            (sem buzzer)
```

Nota de teste (nao e' bug desta rodada): no roteiro `MESATEST=3` os tres
taps finais precisaram de 1,2 s de espaco.  A fila de cliques do
`os/port/devpointer.c` (codigo herdado) pode deixar o ultimo evento preso
quando o app esta' mais lento que a injecao sintetica; o toque humano
normal (>=120 ms entre gestos) nao chega nesse estado.  Nao foi alterado.

### 74.6 Artefatos e gravacao

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-mesa-config.bin` (16 MB) | 16.777.216 | `f8701b237a82f594b341d8fac823d9adbe1fca56150cf1f8d3630b2668648176` |
| `inferno-os/os/esp32s3/kernel.bin` | 733.824 | `c7be0f6d6d3333dba2675beb4df5951e7079a96a84eba8d1e740e4c71651fd70` |
| `inferno-os/os/esp32s3/rootfs.img` | 417.792 | `3791137e7623a4804b266a891155e77393c64c7905d2639f6764230449c78a4d` |
| `rootimg/dis/mesa.dis` | 35.284 | `4766443e2e5e181151d8063b5747483f854972827bb094cf0d62c3780f30c77c` |

```
./scripts/flash.sh out/flash-mesa-config.bin /dev/cu.usbmodem5CBC4437941
# ou: python -m esptool --chip esp32s3 --port <porta> --baud 921600 \
#     write_flash --flash_mode dio --flash_size 16MB 0x0 out/flash-mesa-config.bin
```

`ckimage.py` (via `mkflash.sh`): OK, 5 segmentos, entry **0x40378004**,
checksum `0x67`, `.iram`/`.irom` conferem com o ELF; saida em
`out/mkflash-mesa-config.txt`.  O FS tem 160 qids / 139 arquivos e a soma
`0x9ba90694` confere no boot.

### 74.7 Persistencia (decisao)

**Nao foi implementada, de proposito.**  O FS da raiz e' uma particao
read-only e o kernel nao tem um setor de configuracao com CRC; escrever
4 KB na flash com a particao `rootfs` mapeada/cacheada e' risco sem
ganho.  O `sound` e' RAM: no reboot volta a `0` e o boot e' silencioso de
novo -- comportamento aceitavel e desejado (o usuario pediu "desligado
por padrao"; um mute persistente que sobrevive ao reboot nao e'
necessario agora).

Se um dia for preciso persistir, o caminho seguro e': setor dedicado (4
KB) com `magic + versao + sound + crc`, lido em `buttonsinit()` **antes**
do primeiro release e gravado so' quando o usuario alterna o toggle (nao
no boot).  O `/dev/buttonsctl` continua sendo a interface de runtime.

### 74.8 O que esperar no Sticky (roteiro de teste)

1. Gravar `out/flash-mesa-config.bin`; ligar.  O log mostra
   `buttons: som desligado (padrao)` e
   `mesa: som desligado (global do kernel; ficha 06 alterna)`.  O boot
   inteiro e' silencioso e **apertar/soltar os tres botoes nao apita**
   (sound==0).
2. A tela abre a mesa.  Tocar a ficha **06** (pestana 06 ou o painel 06):
   a ficha SISTEMA mostra `som desligado` com a caixa vazia, `bateria —`,
   `memória dram 41 KB · psram 2,1 MB`, `sobre 4e ›` e o rodape
   `orientação · escala: em breve`.  A abertura e' full.
3. Tocar em qualquer ponto da linha **som**: o texto vira `ligado`, a
   caixa fica cheia com o X, e o commit e' **partial** (so' a area do
   texto/caixa).  O proprio toggle apita uma vez (ack).  A partir daqui,
   cada tap/swipe da Mesa apita e cada release dos botoes fisicos apita
   (`buzzer: 2000 Hz por 20 ms` no log).
4. Tocar de novo a linha **som**: vira `desligado`, caixa vazia, partial e
   **sem** apito; os gestos e releases seguintes voltam ao silencio.
5. Tocar **sobre**: abre a ficha 07 (4 tons, full); `‹ mesa` volta.  O
   som continua no estado em que estava (a ficha 06 e' a dona do ajuste).
6. Reboot: volta a desligado (sem persistencia).  Se um shell for aberto
   na bancada, `echo 'sound on' > /dev/buttonsctl` liga na hora e
   `echo 'sound off' > /dev/buttonsctl` cala; `/dev/buttonsinfo` mostra
   `sound 0`/`sound 1`.
7. Se o painel nao responder, o boot segue (contrato dos outros drivers):
   a ficha 06 so' usa o #B, que existe mesmo com `buttonsok=0`.

### 74.9 O que fica aberto

- **Bateria**: a linha mostra `—` ate' o `/mnt/sys/battery` do
  `esp32-sys` existir; o `readbattery()` ja' le a primeira linha.
- **Orientacao/Escala**: sem consumidor; ficam no rodape como "em breve"
  e nao sao alvos (nada de botao falso).
- **Parcial**: validado no QEMU (Mesa e epd); no painel ainda falta a
  bancada.  No QEMU o epd promoveu o ultimo toggle a full por `gmax`, o
  que e' a politica dele, nao a decisao da Mesa.
- **Fila do devpointer**: a nota de teste de §74.5 (taps sinteticos
  colados) fica para quem for mexer no `os/port/devpointer.c`; nao foi
  alterada nesta rodada.


## 75. Round 76: o teclado virtual (kbdin, a ficha 03 e o gesto 5+6)

A Mesa 2 (§73) tinha o *hook* do teclado -- a borda inferior ↑ e o
`ctl keyboard` -- mas nenhuma tecla: o `st.keyboard` so' aparecia no
carimbo ("· teclado") e no status.  Esta rodada fecha as tres pecas que
faltavam: a **porta de injecao no kernel** (`/dev/kbdin`), o **teclado
na ficha 03** (grade 10x4, 2 tons, pt-BR com acentos e uma camada de
simbolos) e o **gesto ↑+↓ por 4 s** (`/dev/buttons`).

Nada foi gravado no hardware; a validacao e' no **QEMU**, e a imagem
entregue **nao** tem MESATEST/BUTTONSTEST (como nas rodadas anteriores).
A copia isolada `/Users/anderson/repos/esp32-kbd` foi usada; o repo
principal (sessoes do WiFi/Mesa) nao foi tocado.

### 75.1 Onde o teclado mora (a decisao de forma)

O pedido dizia "gaveta na parte inferior (sobre a lombada) ou ficha
flutuante, seguindo o design-language".  As duas regras do
`docs/design-language.md` que decidem:

- a **gaveta** (§4.9) tem 40 px (carimbo 16 + lombada 24) e **nunca
  cobre o corpo**;
- a **tecla de texto** (§4.7) e' 38x28 e a grade de 30 teclas ocupa
  380x84 -- nao cabe em 40 px.

Ou seja: um teclado de alvos >= 32 px nao cabe na gaveta, e cobre-lo
sobre o palco seria exatamente o overlay que a lingua proibe.  A saida
e' a do proprio mockup **`vl-notas.png`**: o teclado e' o **estado de
edicao da ficha 03** (anotacoes), desenhado **dentro do palco**, logo
acima do carimbo -- o palco e' recomposto, nao coberto.  A "gaveta" do
pedido fica sendo a faixa de edicao que sobe do rodape: campo de 32 px
em 36..68 e grade de 72..200 (4 x 32), com a lombada e o carimbo
intactos por baixo.

O layout foi para **4 linhas** (o mockup tem 3) para caber, com
alvos de **38x32** (>= 32 px do pedido), tudo o que a missao pede:
26 letras + `ç`, digitos e simbolos, os acentos `á é í ó ú ã õ ç`,
`espaço`, `del`, `retorno`, `⇧` (maiusculas) e `123/abc`.  A camada
`123` e' tambem a camada de acentos (uma tecla a mais do que a de
simbolos puros); a fileira de acoes e' a mesma nas duas camadas.

| peca | retangulo (logico) | observacao |
|---|---|---|
| campo | 384x32 em (8,36) | borda 2 + caret 2x16 no foco; borda 1 sem teclado |
| grade | 380x128 em (10,72) | 10 colunas x 4 linhas de 38x32, 1 px compartilhado |
| espaco | 190x32 (5 colunas) | "espaço" |
| modo | 76x32 (2 colunas) | `123` nas letras, `abc` nos simbolos |
| del | 76x32 (2 col.) nas letras, 38x32 nos simbolos | injeta `\b` |
| retorno | 76x32 (2 colunas) | injeta `\n` |
| status | `mesa: ... · teclado` no carimbo | R18: estado inequivoco |

Com o teclado fechado a ficha 03 mostra o campo (borda 1, sem caret) e
o resumo das notas; **tocar o corpo** abre o teclado.  Com ele aberto o
campo ganha borda 2 + caret (foco) e a grade toma o lugar do resumo.
Abrir o teclado por qualquer caminho (gesto, borda, `ctl keyboard`)
leva a' ficha 03: teclado sem campo em foco nao teria onde escrever.

### 75.2 Kernel: `/dev/kbdin` (`os/port/devcons.c`)

Device novo no `consdevtab` (`#c`, ja' bindado em `/dev`), **0222**
(so' escrita; leitura devolve `Ebadusefd`):

```
"kbdin", {Qkbdin}, 0, 0222
```

O write decodifica **UTF-8 em runas** (`chartorune`) e chama
`kbdputc(kbdq, runa)` para cada uma -- o mesmo `kbdq` que o UART0
alimenta (o `uart.c` faz `qwrite(kbdq)` direto; a leitura continua
`/dev/keyboard`, sem mudanca).  Assim o teclado virtual, o UART e
qualquer teste entram pelo **mesmo fluxo**; o app que tem o foco de
teclado (o `kbdproc` do wm, ou a propria Mesa) le' a runa de volta.

O contrato e' "uma runa por write" (o teclado virtual escreve runa a
runa); uma string UTF-8 inteira tambem funciona, porque o laco do
`conswrite` decodifica todas.  `kbdputc` cuida do eco e das debugkeys:
com um consumidor cru (`/dev/keyboard` aberto, como a Mesa faz) o
`kbd.raw` esta' ligado e o eco nao aparece no console -- o campo do app
e' o eco.

### 75.3 Mesa: a ficha 03 e a injecao (`appl/mesa/mesa.b`)

- **Leitura**: `kbdreader()` le' `/dev/keyboard` e decodifica UTF-8 em
  runas.  Cuidado que custou uma rodada: no Limbo `len s` conta
  **runas** e `s[i]` e' uma runa (o `string` e' UTF-8 por dentro), entao
  o acumulador de bytes tem que ser `array of byte` -- a decodificacao
  e' manual (`utf8byte()`), com o cuidado de guardar uma runa partida
  entre duas leituras.  A primeira versao tratava bytes como runas e
  transformava `á` em `ï¿½`; o log `mesa: nota (...) olá mundo` passou a
  provar o contrario.
- **Escrita**: cada tecla faz `sys->write(/dev/kbdin, array of byte
  runestr(runa))`; o `runestr()` do Limbo acrescenta a runa (UTF-8).
- **Campo**: `st.note` (string de runas), limite de **80 caracteres**
  (design §4.7/R13), `del` tira a ultima runa, `retorno` grava a nota no
  log (`mesa: nota (N car.): ...`) e mantem o texto no campo.  A cauda
  que nao cabe e' cortada em `…` (`kbdtail()`), com o caret no fim.
- **Camadas**: `st.kbdlayer` 0 = letras, 1 = simbolos/digitos/acentos;
  `st.kbdshift` alterna maiusculas (so' letras ASCII; acentos
  maiusculos ficam para depois).  `⇧` e' desenhado (chevron + haste) e
  invertido quando ativo; `123`/`abc` mostra o modo.
- **Feedback**: no `down` a tecla inverte **1 linha** (2 px na base,
  `st.kbdack`); depois do release fica a marca 10x2 da ultima tecla
  (`st.kbdmark`), como no design.  O commit da tecla e' o que ja'
  existia: tinta L0/L3 -> parcial mono; a abertura do teclado e' full
  (muda ~25% da tela e o palco inteiro).
- **Estado**: o carimbo ganha "· teclado" (ja' existia) e o status do
  `/mnt/mesa/status` ganha `kbdlayer`, `kbdshift`, `note N/80` e a
  `nota`.  O `ctl keyboard` agora usa o mesmo `kbdset()` (log
  `kbd: ctl -> teclado on/off`).

### 75.4 O gesto ↑+↓ (4 s) e a borda ↑

`handlebtn()` (o leitor de `/dev/buttons`) mantem `b5`/`b6`; quando os
dois estao pressionados, arma `gestt0` e um ticker de 200 ms
(`kbdgestproc`) checa `nowms()-gestt0 >= 4000` no loop principal.  O
**Power nunca entra**: so' 5 e 6 contam.

Conflito com a navegacao ↑/↓: enquanto o **teclado esta' aberto**, 5/6
nao navegam (o campo e' o unico foco); e o **segundo** botao do acorde
nao dispara a acao do primeiro (o primeiro ainda dispara, porque nao da'
para prever o acorde).  Com o teclado fechado, o primeiro `down` pode
fechar a ficha/swipe antes dos 4 s -- o toque resultante e' o esperado
(abrir a ficha 03 com o teclado) e o log mostra a sequencia.

Log (o pedido): `kbd: gesto 4s -> teclado on/off`, precedido de
`kbd: ↑+↓ pressionados; 4 s alternam o teclado`.  A **borda inferior ↑**
(swipe de 24 px comecando nos 8 px de baixo) chama o mesmo `kbdset()` e
loga `kbd: borda -> teclado on/off`; o `ctl keyboard` loga
`kbd: ctl -> ...`.

### 75.5 QEMU (roteiro, dumps e o tempo)

`make image INITMOD=/dis/mesa.dis MESATEST=4 BUTTONSTEST=4
EPDPARTIAL=1 WIFI=1 BEAT=1` compila o roteiro **so' de teste**:

1. `MESATEST=4` injeta 5+6 por 4,7 s (`btninject()`, tempo real) ->
   `kbd: gesto 4s -> teclado on`; dump `kbd-open`.
2. 12 toques sinteticos nas teclas (700 ms de espaco) digitam
   `olá mundo` (o `á` pela camada 123 e volta), `retorno` grava:
   `mesa: nota (9 car.): olá mundo`; dump `kbd-typed`.
3. gesto curto (1,8 s) **nao** alterna; a borda ↑ fecha
   (`kbd: borda -> teclado off`) e reabre (`kbd: borda -> teclado on`);
4. gesto de 4 s fecha (`kbd: gesto 4s -> teclado off`); dump
   `kbd-closed` (ficha 03 sem a grade, campo com a nota).

`BUTTONSTEST=4` existe para o QEMU (que nao tem botoeira): o driver nao
cria o kproc de amostragem e expoe `btninject(gpio, down)`, que passa
pelo mesmo `emit()`/fila do `/dev/buttons`.  `buttonsinit()` poe
`buttonsok=1` e o `main.c` pula o kproc.  Fora do teste, nada disso e'
compilado.

**Tempo (a armadilha desta rodada)**: o fbdump e' uma rajada de ~100 KB
no UART e qualquer `epd: r#` no meio corrompe o RLE; o `testdump()`
espera o painel quieto.  O teto do `tsleep` do roteiro **nao** anda na
mesma escala do relogio do epd no QEMU (o silencio de ~1,8 s do epd
pode valer mais que 10 s de `tsleep`), e a primeira versao deu dumps
truncados (96.810 bytes em vez de 96.000).  O laco agora espera
`epdbusy()` por ate' 120 s de `tsleep` e exige 1 s de folga.  Pelo
mesmo motivo, o acorde do teste espera o painel quieto antes de
injetar: com um refresh de 1,4 s em curso o kproc do epd segura a CPU e
o tick do gesto atrasa (no dedo, o painel esta' quieto porque ↑/↓ nao
agem com o teclado aberto).

Os toques tambem precisam de espaco (700 ms): a fila do `devpointer`
pode deixar o ultimo evento preso quando o app esta' mais lento que a
injecao (§74.5).  Com isso o texto saiu completo em duas rodadas.

Artefatos de tela: `out/kbd-open.png` (teclado aberto, campo com o
placeholder), `out/kbd-typed.png` (olá mundo + caret + marca do
retorno) e `out/kbd-closed.png` (FECHADO, campo com a nota e o resumo).
O dump do `kbd-closed` da rodada anterior tinha saido com o teclado
aberto (o gesto nao disparou por causa do refresh em curso); o roteiro
passou a esperar o painel.

### 75.6 Artefatos e gravacao

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-kbd.bin` (16 MB) | 16.777.216 | `4dfe0cb03e98abe51ebf24687957e6cef457a2f67f48621c0347db00ef297049` |
| `inferno-os/os/esp32s3/kernel.bin` | 733.920 | `ab5c4ed5b9c80dec395482298c22e712b9c1e3c8e4fc3aaf948a1140674fffca` |
| `inferno-os/os/esp32s3/rootfs.img` | 424.224 | `5174eef1d2b55b6b2cd0022b10be40ddc39a6a034e675d6f737fa1ad7450ac26` |
| `inferno-os/appl/mesa/mesa.b` | 72.900 | `132ad9d171f10a81bb9ea1fa07aa605883bcb07c2e4d92c667df8fd6dfa9aee9` |
| `rootimg/dis/mesa.dis` | 41.724 | `6f2291b4b2a867d7686aa30e7898b2f75fa2981af2045b4b0e5cfdfd19a914c4` |
| `inferno-os/os/port/devcons.c` | — | `9fa31d371c38f39395b4c8f79f30edc3a0652199d2d753ba23a4d72cfe5b2bd5` |

`ckimage.py` (via `mkflash.sh`): **OK**, 5 segmentos, entry
**0x40378004**, `.iram`/`.irom` conferem com o ELF.  O `.imgconf` final:
`/dis/mesa.dis||||||||||1||||1||||||1|` (EPDPARTIAL=1, BEAT=1, WIFI=1;
sem MESATEST/BUTTONSTEST).

```
cd /Users/anderson/repos/esp32-kbd/inferno-os
../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
cd os/esp32s3
make rootfs && make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin \
    out/flash-kbd.bin inferno-os/os/esp32s3/rootfs.img
```

### 75.7 O que esperar no Sticky (roteiro)

1. Gravar `out/flash-kbd.bin`; ligar.  O log mostra
   `mesa: teclado: kbdin=1 (injecao) teclado=1; ↑+↓ 4 s ou borda ↑`.
2. Tocar a ficha **03** (pestana ou painel): a ficha abre com o campo
   "escreva uma nota" (borda 1) e o resumo das notas.  Tocar o corpo
   abre o teclado: borda 2 + caret no campo, grade 10x4 e
   `03 · anotações · teclado` no carimbo.
3. Digitar: cada tecla inverte 1 linha na base e o texto aparece no
   campo (parciais de tinta; a cada 10 parciais o epd faz um full, como
   em qualquer tela 2 tons).  `123` troca para digitos/simbolos/acentos
   (`á é í ó ú ã õ ç`); `abc` volta; `⇧` alterna maiusculas; `del`
   apaga; `retorno` grava `mesa: nota (N car.): ...` no log e mantem o
   texto; `espaço` e' a tecla larga.
4. Fechar: segurar **↑+↓ por 4 s** (`kbd: gesto 4s -> teclado off`) ou
   arrastar de baixo para cima na borda da lombada (`kbd: borda ->
   teclado off`).  A ficha 03 continua com o campo e o resumo; o texto
   da nota fica no campo ate' o reboot (sem persistencia, fase 3).
5. Abrir de novo: o mesmo gesto/borda (`-> teclado on`) leva a' ficha 03
   com o campo/caret (se a ficha estava fechada, ela abre).
6. O **Power** continua fora do gesto: o `4` faz o de sempre
   (menu/tarefas).  Sem botoeira (QEMU), o driver desliga e so' a borda
   ↑ funciona; a Mesa loga `mesa: input: ... buttons=0`.

### 75.8 O que fica aberto

- **Persistencia da nota**: o campo e' RAM (a ficha 03 nao grava em
  arquivo).  Gravar em `/mnt/sys`/`/lib/notas` fica para a fase 4.
- **Ficha 04 (leitor)**: nao tem campo de texto nesta fase; o teclado
  so' escreve na ficha 03 (a missao previa "03, 04 ou um campo de
  teste"; 03 e' o campo).
- **Acentos maiusculos** (`Á É Í...`): so' as minusculas; o shift so'
  afeta A-Z ASCII.
- **Repeticao de tecla** (segurar para repetir): nao existe (cada toque
  e' um parcial; segurar nao repete).
- **`/dev/kbdin` no wm**: o wm tambem pode consumir a porta; nada no
  kernel muda para ele.  Se um dia houver wm + teclado na tela, o
  teclado deve escrever em `/dev/kbdin` e o wm continua lendo
  `/dev/keyboard` -- o caminho ja' e' esse.

## 76. Round 77: o touch que perdia o up e o `ref=0` do boot (Mesa 2)

### 76.1 O sintoma relatado (e o que o log prova)

No Sticky, com a imagem `flash-kbd.bin` (4dfe0cb0, Mesa 2 + teclado), o
usuario tocou a pestana 02: a Mesa pintou o ack do `down`, **nao abriu a
ficha** e parou de responder.  O `beat` mostrou, nos primeiros ~55 s:

```
beat: 8  ev=0 rd=0 poll=257 ref=0 draw=77
beat: 11 ev=0 rd=0 poll=341 ref=0 draw=229
```

A leitura inicial foi "o epd nao refresca (`ref=0`) e o touch nao
reporta (`ev=0`)".  Duas coisas mudam essa leitura:

1. **`beat` e' cumulativo desde o boot.**  `poll=257` em 40 s da' **5,6
   polls/s**, nao os 50/s que o driver documentava.  `poll` conta polls
   do GT911 que responderam; se o kproc estivesse parado, `poll` nao
   andaria.  Ele andava -- devagar.
2. **`ref=0` nesses 55 s e' o boot, nao o incidente.**  Nesta imagem o
   `compose` inicial da Mesa e' caro: no QEMU ele leva ~4,2-4,9 s
   (`mesa: redraw(init) compose ok (4140 ms)`), e o primeiro `flush` so'
   acontece no fim do `commit`.  No silicio os mesmos ~400 draws sao
   muito mais lentos: nos logs de hardware desta arvore
   (`out/boot-mesanight-hardware.log`, `out/boot-kbd-hw.log`,
   `out/boot-kbd-restore.log`) `draw` chega a 90 em 45 s **sem nenhum
   `mesa: loop start`** e sem `epd: r#` completo.  Ou seja: durante o
   periodo citado a Mesa ainda estava compondo o primeiro frame; o painel
   mostrava a **imagem retida do boot anterior**.

O usuario nao tinha captura do momento do travamento (relato verbal; o
aparelho foi reiniciado depois), entao **nao existe log do incidente**.
O que da' para afirmar com os dados:

- o `down` chegou (o ack foi pintado);
- o `up` nao foi processado (a Mesa ficou em `downb=1` e todo toque
  seguinte vira "move");
- `ev=0/rd=0` depois disso significa que **nenhum report novo do GT911**
  chegou ao kernel -- nao e' a fila do `/dev/pointer` (essa aparece em
  `ev`/`rd`), e' o chip/up.

As duas causas candidatas continuam as do pedido: (a) a corrida
status/ponto/clear no driver perdia o release; (b) o chip para de
reportar no green mode e o wake antigo nao alcancava.  Esta rodada
conserta as duas de forma defensiva e **instrumenta o caminho inteiro**
para o proximo log responder sem inferencia.

### 76.2 O caminho do evento, ponto a ponto

```
GT911 0x814E (bit7 + n pontos)
  -> touchpoll()            status, ponto 0, clear, injeta
  -> mousetrack()           devpointer.c: fila + mouse.Pointer + wakeup
  -> /dev/pointer read      ptrreader da Mesa (chan[32])
  -> handleptr()            down/up, ack, hittest
  -> release()/redraw()     compose -> commit
  -> st.img.draw()          escrita na imagem da tela (/dev/draw)
  -> dstflush()             devdraw.c (softscreen==0)
  -> flushmemscreen()       screen.c: epdmarkdirty + wakeup
  -> epdkproc               silencio -> dorefresh()
  -> beatrefresh()          `ref` do beat
```

Para separar onde o evento morre, o build agora tem:

| caminho | log | contador |
|---|---|---|
| GT911 report | `touch: down #N x= y=` / `touch: up #N x= y=` | `touchstats` no `/dev/i2cctl` |
| down sem up | `touch: down sem up ha N ms (...); release sintetico` | `touchstuck` |
| wake | `touch: wake#N (5 s sem report) int= int= ok= rep=` | `touchwakecnt` |
| ponteiro | `mesa: ptr downb= b= x,y` (12 primeiros) | -- |
| refresh | `mesa: refresh #N ...`, `mesa: frame 1 ok` | `commits` no `/dev/mesa/status` |
| flush | `flush#N r=...`, `beat ... flush=N` | `epdflushcalls` |
| refresh pulado | `epd: framebuffer identico ... (skip=N ...)` | `epdskiphash` |
| refresh em curso | `epd: r#N inicio ...` (antes do I/O) | `epdrefstart` |

### 76.3 Touch: as mudancas

#### 76.3.1 O poll de 50 Hz nao existia: eram 5,6 Hz

`touchkproc` fazia `delay(2); sched();` dez vezes por poll.  Com ~10
kprocs no sistema, cada `sched()` entrega a CPU a outro kproc que tambem
faz `delay(2)`; o "poll a cada 20 ms" virava 10 rodadas de round-robin,
~180 ms (5,6 polls/s no silicio -- os 257 polls em 40 s do beat).  Uma
janela de 180 ms entre amostras perde um tap inteiro e agrava qualquer
corrida no chip.

Agora e' **1 poll por volta** (o `delay(2); sched()` continua): o
intervalo passa a ser o proprio round-robin (~20-40 ms).  O poll de
entrada ficou barato: le' **so' o status (1 byte)**; se bit7=0, volta.
So' quando ha' report le' o ponto 0 (8 bytes em 0x814F, a sequencia
documentada) e **rele' o status antes do clear**.

#### 76.3.2 A corrida que perdia o up

O codigo antigo fazia duas transacoes:

```
1. regread(0x814E, &st, 1)        -> st = 0x81 (1 ponto)
2. regread(0x814F, p, 8)          -> ponto
3. regwrite(0x814E, 0)            -> clear
```

Se o dedo levantasse entre (1) e (3) -- a janela e' de ~1-2 ms, mas
existe -- o chip atualizava o buffer para o release (`st=0x80, n=0`) e o
clear apagava esse release **sem o host ter lido**.  O driver devolvia
`b=1` para sempre; a Mesa esperava o up para sempre.  E como `touchb`
ficava 1, o wake antigo (que so' rodava com `touchb==0`) **nunca mais
rodava**: o chip podia estar vivo e o toque nao voltava.

O caminho novo:

```
1. regread(0x814E, &st, 1)             porta barata; se bit7=0, sai
2. regread(0x814F, p, 8)               ponto 0 (sequencia documentada)
3. regread(0x814E, &st2, 1)            releitura ANTES do clear
   se st2 == 0x80|0 e havia ponto:
        DESCARTA o ponto e NAO limpa; o proximo poll entrega o release
   senao:
        limpa e injeta o ponto
```

A releitura antes do clear fecha o caso do release que chega durante a
leitura do ponto: o buffer nao e' liberado e o poll seguinte entrega o
up.  O ponto lido nessa janela e' descartado de proposito -- ele pode
ser o de um report que o chip ja' substituiu; e' melhor perder um tap
de ~1 ms do que injetar um down com coordenada velha.  A leitura e' a
sequencia documentada (status em 0x814E, ponto em 0x814F), sem leitura
atravessando os dois registradores.

#### 76.3.3 Watchdog de down sem up (<= 2 s)

`touchstuckrelease()`: se `touchb==1` e nao chega nenhum report por
`STUCKMS` (2 s):

1. se o wake automatico esta' ligado, pulsa o INT -- o GT911 costuma
   emitir o release pendente, e o `touchpoll()` do wake o **entrega**;
2. se o `touchb` continuar 1, injeta `mousetrack(0, ...)` (a Mesa volta
   na hora) e **rearma** o chip (`i2crevive` + `touchinit`: EN + RST +
   config de OTP).

O release sintetico tem `msec` do momento, entao a Mesa calcula uma
duracao > `TapMs` (700 ms) e **nao dispara o tap**: o gesto e' cancelado,
nao vira um clique falso.  O rearme custa ~300 ms e so' acontece nesse
caso (ou no rearme periodico de 30 s).

#### 76.3.4 Prazos em tempo, nao em polls (o wake era de ~45 s)

O wake antigo esperava `WAKEIDLE = 250` polls "de 20 ms" (~5 s).  Com os
5,6 polls/s reais, eram **~45 s**; e o auto-rearme de `WAKERETRY = 12`
wakes era **~9 min**.  No log de hardware
(`out/boot-mesanight-hardware.log`) o primeiro `touch: wake#1` aparece
so' no beat 7 (~35 s), confirmando a conta.

Agora os prazos sao medidos no SYSTIMER (`beatnowus()`, ja' ligado pelo
`epdinit`), com fallback de 20 ms por poll se ele nao andar:

| prazo | valor | o que faz |
|---|---|---|
| `WAKEIDLEMS` | 5 s | sem report -> pulso de wake |
| `STUCKMS` | 2 s | down sem up -> release + rearme |
| `WAKERETRY` | 6 wakes (~30 s) | rearme periodico de chip ocioso |

O wake tambem deixou de descartar o report: o antigo lia e limpava ate'
3 status sem injetar ponteiro; o novo chama `touchpoll()` ate' 3 vezes,
entao um toque ou um release que estava no buffer do green mode **chega
a Mesa**.  O INT e' solto como entrada **com pull-up** (havia 10K
externo, mas a entrada sem pull-up ficava ambigua).

#### 76.3.5 Knobs e comandos

Tudo em `/dev/i2cctl` (sem rebuild):

| comando | efeito |
|---|---|
| `echo touchstats > /dev/i2cctl` | down/up/stuck/wake/age/b/ultimo ponto/INT/status |
| `echo touchwake > /dev/i2cctl` | pulso de wake agora (e diz quantos reports entraram) |
| `echo touchwake off > /dev/i2cctl` | desliga o wake automatico (teste da hipotese "o wake atrapalha") |
| `echo touchwake on > /dev/i2cctl` | religa |
| `echo touchrearm > /dev/i2cctl` | forca o rearme mesmo com `touchok=1` |
| `echo lowpwr 0 > /dev/i2cctl` | teste do green mode (o boot restaura o 3 do OTP) |
| `echo touch > /dev/i2cctl` | rearme classico (so' com `touchok=0`) |

### 76.4 Mesa: logs e a rede que foi removida

Entraram:

- `mesa: ptr downb=%d b=%d %d,%d` nos 12 primeiros eventos: mostra se o
  down/up chegou ao app;
- `mesa: redraw(%s) #%d inicio`, `compose ok (N ms)`, `fim (N ms total)`
  e `mesa: commit #%d readframe ok (N ms)` nos 3 primeiros commits --
  separa compose de readpixels de escrita na tela;
- `mesa: frame 1 ok (N ms)`: a Mesa chegou a desenhar o primeiro frame
  (independente do `refresh #1`, que so' sai no fim do commit).

**A rede de seguranca no lado do app foi tentada e REMOVIDA.**  Ela
sintetizava um release quando `st.downb` durava > 2 s.  No QEMU do
`MESATEST=4` o app ficou ocupado num redraw de ~2 s e o downwatch
disparou no meio de um tap normal (o up ja' estava na fila do canal, mas
o laco principal nao o tinha processado): `mesa: down sem up ha 5460 ms;
release sintetico #1` em rajada, taps perdidos.  No silicio, onde um
frame completo e' bem mais lento, seria pior.  O watchdog **do kernel**
e' o lugar certo: ele sabe se o GT911 reportou, nao depende da fila do
app, e so' sintetiza quando o chip realmente parou de reportar.

### 76.5 epd: os contadores que faltavam

O `beat` agora responde "o desenho chegou na tela?" sem inferencia:

```
beat: 8 ev=0 rd=0 poll=257 ref=0(+0) draw=77 flush=0 skip=0/0/0 mem=... idle=2s
```

- `flush` = chamadas de `epdmarkdirty` (flushmemscreen).  **`draw` cresce
  e `flush=0` = a Mesa ainda esta' compondo no image fora da tela**; o
  primeiro flush so' vem no `commit`.
- `skip=h/a/n` = refreshes pulados por frame identico (h), framebuffer
  ainda 0xAA (a) e sem framebuffer (n).  O skip por hash so' acontece
  quando o frame inteiro e' identico, como o pedido.
- `ref=N(+d)` = refreshes completos e o delta da janela de 5 s.

Tambem:

- `epd: r#N inicio gen= dirty=+ part= nchg= [x0 y0 x1 y1] flush=` sai
  **antes** do primeiro I/O do refresh (nas 3 primeiras imagens e de 32
  em 32).  Se o painel travar, o log mostra que o refresh comecou -- o
  antigo so' imprimia no fim, e um travamento ficava invisivel;
- o watchdog `epdwatch()` (chamado pelo `uartkproc`) ja' abortava uma
  fase com mais de 6 s; agora ele tambem vigia **flush sem refresh**:
  se ha' `ndirty > 0` e nenhum refresh comecou em 3 s, imprime
  `epd: N flush(es) ha' X ms sem refresh; reacordando o kproc` e faz
  `wakeup(&epdr)` (uma vez a cada 5 s).

### 76.6 Validacao no QEMU

Boot da imagem final (`out/touchfix-final-qemu.log`), sem fault:

```
mesa: redraw(init) #1 inicio
mesa: redraw(init) compose ok (4140 ms)
mesa: commit #1 readframe ok (90 ms)
flush#1 r=[0 0] [400 240] (e-ink)
mesa: refresh #1 full (primeiro frame, init)
mesa: redraw(init) fim (4330 ms total)
mesa: frame 1 ok (4360 ms desde o inicio do redraw)
epd: r#1 inicio gen=1 dirty=1+0 part=0 nchg=0 [0 0 400 240] flush=1
epd: r#1 ...
mesa: loop start
beat: 2 ev=0 rd=0 poll=0 ref=1(+1) draw=399 flush=1 skip=0/0/0 ...
```

`MESATEST=3` (`out/touchfix-mt3-qemu.log`): os taps sinteticos chegam,
o ack e' partial, o tap e' full e nao ha' `down sem up` falso:

```
mesa: ptr downb=0 b=1 308,228
mesa: refresh #2 partial (ack) 60/96000 px ...
mesa: ptr downb=1 b=0 308,228
epd: r#2 inicio gen=2 dirty=1+0 part=1 nchg=60 ...
mesa: refresh #3 full (tap) 21605/96000 px ...
```

`MESATEST=4 BUTTONSTEST=4` (`out/touchfix-mt4b-qemu.log`): teclado,
gesto de 4 s e digitacao seguem funcionando depois da remocao do
downwatch do app (taps sinteticos de 700 ms sem release falso).  O
roteiro inteiro passou -- `kbd: gesto 4s -> teclado on`,
`mesa: nota (9 car.): olá mundo`, gesto curto de 1,5 s sem alternar,
borda ↑ fecha/reabre, gesto de 4 s desliga e `mesatest4: fim` -- com
**zero** `down sem up` no log (a rodada com o downwatch tinha 34
linhas de release sintetico em rajada, a primeira com 5.460 ms).

### 76.7 Artefatos

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-touchfix.bin` (16 MB) | 16.777.216 | `44f78ee510875f38ae837feffaf171f87e9481ba7cc5986adc74234420024dbc` |
| `inferno-os/os/esp32s3/kernel.bin` | 735.968 | `b581aa19d7ec61da8f386a6c1e3cbd4ed651ff053712b6970d824c3197352b4f` |
| `inferno-os/os/esp32s3/rootfs.img` | 424.976 | `4b4122a83ef2353f580f5314633233e65bc7ed548b03ec60975dda00429f9952` |
| `rootimg/dis/mesa.dis` | 42.474 | `bd37d0568010b65a0cc78f3b818ad756ca56f40b0d5a5519a375a8f3f475587d` |

`ckimage.py` (via `mkflash.sh`): **OK**, 5 segmentos, entry
**0x40378004**, checksum `0xbd`, `.iram`/`.irom` conferem com o ELF.
FS: 160 qids / 139 arquivos / 423.970 B, soma `0x501f04f8` ok no boot.
O `.imgconf` final: `/dis/mesa.dis||||||||||1||||1||||||1|` (EPDPARTIAL=1,
BEAT=1, WIFI=1; sem MESATEST/BUTTONSTEST).

```
cd /Users/anderson/repos/esp32/inferno-os
../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
cd os/esp32s3
make rootfs && make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin \
    out/flash-touchfix.bin inferno-os/os/esp32s3/rootfs.img
```

### 76.8 Roteiro no Sticky

1. Gravar `out/flash-touchfix.bin` em 0x0 (16 MB); ligar.
2. **Esperar o primeiro frame.**  O compose inicial no silicio e' lento
   (no QEMU, 4,9 s; no silicio, dezenas de segundos).  O painel mostra a
   imagem do boot anterior ate' o `commit`: procure no log
   `mesa: frame 1 ok` e `epd: r#1`.  So' depois disso o toque tem tela
   nova para responder.
3. No boot, o log deve mostrar:
   - `touch: GT911 0x5d pronto, bruto 480x800, mapa 3`
   - `mesa: teclado: kbdin=1 ...` e `mesa: loop start`
   - `beat: ... flush=N skip=0/0/0 ref=1(+1)`
4. Tocar a pestana 02.  Sequencia esperada:
   ```
   touch: down #1 x=... y=...
   mesa: ptr downb=0 b=1 ...
   mesa: refresh #N partial (ack) ...
   touch: up #1 x=... y=...
   mesa: ptr downb=1 b=0 ...
   mesa: refresh #M full (tap) ...
   epd: r#M ... part=0
   ```
   A ficha 02 abre e o painel atualiza.
5. **Se o up se perder** (o sintoma antigo): em <= 2 s o kernel loga
   `touch: down sem up ha 2000 ms (watchdog); release sintetico #1 +
   rearme` e a Mesa volta a responder (o gesto e' cancelado, nao vira
   tap).  Se isso acontecer com frequencia, anote o `touch: wake#` e o
   `touchstats` antes/depois.
6. **Green mode / wake** (hipotese 4): deixe o aparelho ocioso 2 min.
   Devem sair `touch: wake#N (5 s sem report)` a cada ~5 s (nao a cada
   45 s) e um rearme a cada ~30 s.  Para testar **sem** wake:
   `echo touchwake off > /dev/i2cctl`, use por alguns minutos e veja se
   o toque para.  `echo touchwake on` volta.
7. **`lowpwr`** (hipotese 3): com o touch vivo,
   `echo lowpwr 0 > /dev/i2cctl` desliga o green mode ate' o reboot.
   Se o toque parar de morrer com `lowpwr 0` e morrer com 3, o green
   mode e' o culpado; nesse caso o default pode virar 0 (gasta mais) ou
   o rearme de 30 s fica como rede.
8. **Contadores**: `echo touchstats > /dev/i2cctl` mostra
   `down/up/stuck/wake/age/b/ultimo ponto/INT/status`.
   `beat` com `flush` crescendo e `ref` parado + `skip=0/0/0` = o kproc
   do epd nao esta' rodando; `flush=0` com `draw` crescendo = a Mesa
   ainda esta' compondo (boot), nao e' bug do painel.

### 76.9 O que fica aberto

- **O log do incidente nao existe**: o diagnostico do up perdido e' por
  construcao (corrida + watchdog), nao por captura.  A imagem nova
  instrumenta o suficiente para o proximo evento ser conclusivo.
- **Poll de 50 Hz custa mais I2C/CPU** que os 5,6 Hz antigos (~1 byte por
  poll ocioso, 9 bytes por report).  Se o compose do boot ficar ainda
  mais lento no silicio, o proximo passo e' medir com `CPUMHZ=160` ou
  voltar a 2 voltas por poll (25 Hz).
- **Rearme periodico de 30 s** enquanto ocioso: e' a rede para o chip
  que para de reportar sem um down (indetectavel de outro jeito).  Custa
  ~300 ms de EN/RST a cada 30 s; se o consumo importar, subir para 60 s.
- **O primeiro compose continua lento** e o painel so' mostra a Mesa
  nova no fim.  Desenhar uma moldura antes (dois commits) foi
  considerado e nao entrou: e' mudanca de UX/energia e a prioridade
  desta rodada era o WiFi (pedido do usuario).  O log `mesa: frame 1 ok`
  deixa claro que a Mesa esta' viva nesse meio-tempo.
- **`epdok=0` apos dois refreshes abortados** continua sendo definitivo
  ate' o reboot (o `epdwatch` nao reabre o painel).  Nao foi tocado.
- **A ficha 03/teclado** nao foi alterada; o `/dev/kbdin` e a Mesa do
  teclado seguem os do round 76.

## 77. Round 80: consolidacao — performance + terminal + FS gravavel

Tres sessoes isoladas foram integradas na arvore principal:

| copia | round | o que trouxe |
|---|---|---|
| `esp32-perf` | 78/79 (§77/§78 daquela arvore) | portao do GC, fontes (flush por glifo, subfont exato, LOG2NFCACHE 7), fontpack, `setupio`, `diff` fora do commit, compose por banda, `epd` decide o parcial, instrumentacao `perf:` |
| `esp32-shell` | 78 | ficha **08 terminal** (`Ntab` 7->8, campo 304x32, historico, `file2chan /mnt/mesa/term`), `#|` no `devtab`, `dumpquiet` do fbdump, teto do `uartputc` |
| `esp32-fs` | 78 | `/tmp` (`#R`, `ramfs.c`), `/data` (`#P` + `flashwr.c` + particao `data`), attrdb em `/data/lib/ndb/local` |

O handoff completo (o que juntar, o que recompilar, o que esperar no
silicio) esta' no `MERGE.md` da raiz.  Esta secao registra as decisoes
que so' apareceram no merge.

### 77.1 O merge do `mesa.b` (perf x terminal)

O `mesa.b` foi o unico arquivo com conflito real.  Base = a versao da
arvore principal (08:47, a mesma de onde as duas copias sairam); as duas
pontas entraram por `git merge-file`:

- perf: `setupio` depois do primeiro frame, `commit` = um `draw` (sem
  `readframe`/`diff`), `redrawband` para o ack, `scany0/1`, `Verbose`,
  tabela hash de cobertura, `openfont2(pack, plain)`, `WarmGlyphs`;
- terminal: `Ntab` 8 / `TabW` 38, o estado da ficha 08, o `term*` e o
  `sh -c` por `file2chan`.

Unico conflito: o bloco de campos do `State` (o perf acrescentou
`scany0/1`, o terminal os campos `tin/tlines/termio/...`).  Resolvido
mantendo os dois.  O resto encaixou: o `commit` novo e' um so' `draw`;
o terminal chama `redraw(st, "term")` como qualquer outra acao e quem
decide o parcial continua sendo o `epd` (`monoable` + 40% +
`EPDPARTMAX`).

### 77.2 O `main.c` (tres pontas, zero conflito)

`main.c` juntou as tres sessoes sem conflito (cada uma mexeu em regiao
distinta): `perfmark()` do perf, `flashwrinit()`/`ramfsinit()` do fs e
os roteiros `MESATEST` do shell.  Dois ajustes:

- **`MESATEST`**: as duas copias usavam `MESATEST=5`.  Ficou o 5 = ficha
  08 (terminal, do shell), o 7 = troca de ficha (era o 5 do perf) e o
  novo **8** = ficha 06 + toggle do som.
- **Sem a pre-carga do fontpack no kernel.**  O `main.c` do perf lia os
  5 packs (~126 KB) antes do `disinit`.  O silicio mediu o contrario do
  esperado: `dis0` de 4,76 s para **6,58 s** (+1,8 s de leitura da
  janela da flash) e `mesa: init fonts` de 11,58 s para **16,22 s** (a
  PSRAM mais cheia e a disputa com o `lateinit` pioraram o conjunto).
  A pre-carga saiu; o ganho que fica e' o do `openfont` **sob demanda**
  (1 abertura do pack por familia; as 65 subfontes saem da RAM do
  pack, zero aberturas no compose).  `fontpackpreload()`/`fontpackdata()`
  continuam em `libdraw/fontpack.c` (nao chamados; o `openfont` consulta
  a tabela vazia e segue para o arquivo).

### 77.3 O `epd.c`: so' a decisao de parcial, o resto do watchdog/SPI2 fica

O `epd.c` da copia de performance era do round 76; a arvore principal ja'
tinha o round 77 (watchdog `down/up`, `EPDVER 63.2`, SPI2).  Foi aplicado
**so' o diff de decisao**:

- a regra de area (recusar o parcial quando o retangulo sujo passava de
  90% da tela) **saiu** -- era ela que transformava toda troca de ficha
  de texto num grey full de 1,42 s;
- `EPDPARTMAX` (10): um grey full a cada 10 parciais seguidos, contado
  no `epd.c` (a limpeza periodica que antes era o `st.partials >= 10` da
  Mesa).  Zera no full;
- `perfmark("ref1")`/`perfmark("ink1")` e o `klogconsole(1)`/`perfdump()`
  no fim do refresh #1 (a rede do console adiado; ver §77.5).

O `monoable()` + 40% ja' estavam nos dois lados e nao mudaram.

### 77.4 O FS gravavel: a particao `data` entrou

A rodada podia entregar so' `/tmp` (barato) e deixar a `data` para
depois.  Como o caminho estava validado na copia (inclusive o replay em
dois boots) e o FS ocupa 576 KB numa particao de 10 MB, a `data` entrou:

```
factory    app  factory  0x010000  0x400000
rootfs     data 0x40     0x410000  0xa00000   (era 0xbf0000)
data       data 0x41     0xe10000  0x1f0000   (nova, 1984 KB)
```

O **offset** do `rootfs` nao mudou (so' o tamanho declarado, com ~9,4 MB
de folga) e a `data` fica no fim dos 16 MB que o cache do S3 endereca.
A imagem entregue nasce com a `data` apagada (0xFF): o primeiro boot
cria a arvore (`replay: 0 registros` -> 6 nos) e os seguintes leem o log.

### 77.5 O console adiado (perf) ficou DESLIGADO

O `klogconsole(0)` do `main` (adiar ~7 KB de log para depois do primeiro
refresh) continua comentado: ainda estamos depurando o boot, e 0,6 s de
UART nao valem esconder o log.  O mecanismo inteiro ficou pronto
(`klog.c`, `kprintmute` no `devcons.c`, a chamada no `trap.c` e no
`beat.c` como rede de seguranca, o despejo no `epd.c` no fim do r#1),
entao ligar e' descomentar uma linha.  `klogconsole(1)` num console ja'
ligado e' inofensivo (volta na hora).

### 77.6 Os `sys->print` do init da Mesa viraram 1 linha

Cada `sys->print` de um prog Dis e' um `release()/acquire()`: no silicio
~325 ms.  O init da Mesa tinha ~18 linhas (fontes + fases + config):
~6 s.  Agora sai **uma** linha de init (fontes, image, yaml, setup,
frame 1, setupio) + uma de config + uma de dica + a de cobertura + a de
`loop start`.  O detalhe por fase (papel/regua/body/compose/commit) foi
para a constante `Verbose` do topo do `mesa.b` (`con 0` na entrega;
`con 1` e recompilar traz tudo de volta).  Os `mesa: redraw(...) #N
t=.. compose=.. commit=..` continuam (so' os 8 primeiros commits).

### 77.7 `conf.nproc` 16 -> 32 (o terminal esgotava a tabela)

Medido no QEMU com o terminal: `beat: ... procs=13/16` no boot, 15/16
depois do 1o comando e **16/16 no 3o**, com o `newproc` dormindo em
"no procs" (o sh e a Mesa congelam).  Cada comando da ficha 08 pede 1-2
maquinas do Dis (o `release()` cria e deixa em `isched.idlevmq`), e o
boot ja' gasta 13 slots (VM da Mesa, uart, power, epd, beat, lateinit,
touch, maquinas do Dis...).  `conf.nproc = 32` (PSRAM; ~96 KB de Proc +
8 KB de pilha por proc criado): o mesmo teste estabiliza em **18/32** e
passa de 10 comandos.  O `beat` passou a imprimir `procs=N/32` (funcao
`nprocs()` em `os/port/proc.c`) para acompanhar isso no silicio.

### 77.8 O primeiro frame: o que e' identico e o que nao e'

O A/B foi feito na propria arvore consolidada, trocando **so'** o
`mesa.b` (perf puro x perf+terminal), com o mesmo kernel:

| build | `epd: r#1` | runes |
|---|---|---|
| perf puro | `hi=058ce0ad lo=9741e1a5` | 198 |
| consolidado (com a ficha 08) | `hi=5b107669 lo=95390b01` | 200 |

O frame do perf puro e' **pixel-identico** ao pristino (os dois hashes).
A diferenca do consolidado e' a **lombada**: 8 pestanas de 38 px em vez
de 7 de 40 px.  O dump do framebuffer (`Ctrl-P`, `scripts/fbdumps.py`)
nos dois builds mostra **774 pixels diferentes (0,806%), todos em
y=216..239** (a faixa da lombada), 392 tinta->papel e 382 papel->tinta.
Acima de y=216 os dois frames sao byte a byte iguais.  Os 2 runes a mais
sao os dois digitos da pestana "08" (o `utf8()` conta runes desenhados
por frame, nao um conjunto fixo).  Ou seja: o requisito de "primeiro
frame identico" vale para o merge de performance (cumprido); a ficha 08
muda a lombada **de proposito** (e' o que o round 78 do shell entregou).

### 77.9 Validacao (QEMU, esta rodada)

| o que | log | resultado |
|---|---|---|
| boot da imagem entregue | `out/final-boot-qemu.log` | `epd: r#1 hi=5b107669`, `200 runes, 0 ausentes`, `fs: /tmp=8 /data=9`, `datafs: 6 nos`, wifi shim ok, `procs=13/32`, sem `panic`/`Broken` |
| perf puro (A/B) | `out/frame-perfonly-qemu.log` | `epd: r#1 hi=058ce0ad lo=9741e1a5` |
| comparacao de frames | `out/frame-{perfonly,merged}-01-dump.png.pgm` | 774 px, y=216..239 |
| terminal (teclado virtual) | `out/term-kbd-qemu.log` + `out/term-kbd-0*.png` | `echo oi` -> `oi`, `cat /dev/time`, `ls /dis` (9 linhas), historico `↑`, 5 dumps |
| terminal (UART + FS) | `out/term-fs2-qemu.log`, `out/term-fs-qemu.log` | `term: exec` de 10 comandos; `/tmp` e `/data` escritos; proc em 18/32 |
| FS (shell de console) | `out/shelltest-qemu.log` | `echo oi > /tmp/x`/`cat` -> `oi`, `echo oi | cat` -> `oi`, `ls /`, `/data/notas/n.txt` -> `salvo`, `cat /data/ctl` |
| persistencia | `out/final-persist-qemu.log` | 2o boot da mesma imagem: `datafs: replay: 8 registros, 7 nos, 338 bytes` |
| ficha 06 | `out/config-qemu.log` + `out/config-0*.png` | som desligado no boot; tap na linha 0 -> `mesa: som ligado`; de novo -> `mesa: som desligado`; `ficha06-off` == `ficha06-off2` (mesmo hash de frame) |
| parcial/troca de ficha | `out/term-kbd-qemu.log` | tap na pestana 08 -> `epd: r#3 ... part=1 nchg=24460`; ack -> `part=1 nchg=56`; teclas -> `part=1`; o 11o parcial -> `part=0` (`EPDPARTMAX`) |
| `ckimage.py` | build | 5 segmentos, entry `0x40378004`, checksum `0xd9`, FS soma `0xe2eefe18` |

### 77.10 O que fica para a proxima rodada

- **`lastprint`/`openws`**: o compose da ficha 08 ainda gasta ~770 ms no
  primeiro tap (QEMU); no silicio e' o Limbo do compose (~6 s do §77.14
  do perf) -- o proximo degrau continua sendo uma display list em C.
- **Console adiado** (0,6 s): ligar quando o boot estabilizar.
- **`fontpackpreload`**: nao usar (medido pior); o codigo ficou para
  quem quiser repetir a medicao.
- **`readframe`/`diff`/`swapbuf`/`scany`** ficaram no `mesa.b` como
  codigo morto (o `commit` novo nao os chama).  Remover exige cuidado
  com o `status`; o `.dis` carrega ~2 KB a mais.
- **`MESATEST=3`** do shell (UART) nao foi trazido; o 5/7/8 cobrem.

## 81. Round 81 (BUGFIX): o boot parava no `datafs` -- escrita da flash com o cache ligado

### 81.1 O sintoma no silicio

A imagem consolidada (`out/flash-final.bin`, sha `1dcd6662...`) parava
depois de `datafs: replay` (85 linhas em 120 s, nenhuma linha `mesa:`).
No QEMU a mesma imagem bootava a Mesa, o terminal e o FS.  O log do
silicio terminava assim:

```
flashwr: particao 'data' em 0xe10000 (1984 KB, 496 setores de 4 KB)
flashwr: JEDEC id ef4019 status 0x00
datafs: replay: 0 registros, 1 nos, 0 bytes de dados; append em 0x0+0
```

Nao era o `epd`, o `disinit`, o `fontpack` nem a janela da MMU do rootfs:
o boot morria **dentro do `datafsinit`**, mais precisamente no
`mkdefaults()` que cria os 6 nos padrao (`/data/ctl`, `notas`, `lib/ndb/local`),
porque cada create e' um `logappend` -> `flashwrprog` -> page program na
particao `data`.

### 81.2 A prova de que era a escrita (e nao o `epd`/MMU)

O primeiro boot deixou **um** registro no log (`create ctl`) e o segundo
boot leu `replay: 1 registros, 2 nos, 0 bytes`, mas com
**`append em 0x1000+0`** em vez de `0x0+64`.  O append so' pula o setor
quando os 4 bytes em `setor+used` **nao** sao `0xFF`: ou seja, o segundo
page program (registro `notas`, no offset 64) **comecou a programar e
parou no meio** -- um registro invalido, razao pela qual o replay nao o
aplicou.  Isso fecha o caso: o travamento acontecia durante o **page
program** da `data`, nao depois dele.

### 81.3 A causa: SPI1 escrevendo flash com os caches ligados

A flash e a PSRAM dividem o barramento MSPI.  A IDF exige que os caches
(ICache e DCache) estejam **suspensos** durante qualquer operacao de
leitura/escrita/erase pela SPI1 (documentacao "Concurrency Constraints
for Flash on SPI1", ESP32-S3); sem isso a PSRAM/pilha do kproc pode
disputar o barramento no meio de um page program e truncar o comando.
Era exatamente o que o `flashwr.c` fazia: chamava a ROM com `splhi`
(interrupcoes mascaradas), mas:

- a pilha do kproc (`kdemoproc`) esta' na PSRAM;
- o buffer `bounce[64]` do page program estava na pilha (PSRAM);
- o cache continuava ligado.

O primeiro page program (com as linhas de pilha ja' quentes) passava; o
segundo pegava uma linha de PSRAM/um fetch e o `SPI_MEM_CMD` da SPI1
nunca zerava -- a ROM ficava no laco de espera (`esp_rom_spi_cmd_start`,
0x4004e124) e o boot parava sem panic.

### 81.4 A correcao: `flashwr_safe` em IRAM

`l.s` ganhou uma copia IRAM do `psram_romcall` (`.iram.flash`, secao
propria no `linker.ld` **depois** do `.iram.text` para nao mover o
`_startup`/entry) que faz a sequencia da IDF:

1. troca para uma pilha estatica em DRAM (`safestack`, 2 KB);
2. `Cache_Suspend_ICache()`;
3. `Cache_Suspend_DCache()`;
4. chama `esp_rom_opiflash_exec_cmd` com os argumentos e o buffer em DRAM;
5. `Cache_Resume_ICache()` e `Cache_Resume_DCache()`;
6. volta para a pilha do kproc.

Durante a operacao **nada toca na PSRAM**: `romargs`, `flashio[64]`
(buffer do PP) e `safestack` sao `.bss` (DRAM); o codigo que roda esta'
em `.iram.flash` + ROM.  `flashcmd` usa esse caminho **so' quando
`wr != 0`** (WREN, PP, SE).  Leitura (0x03), RDID (0x9F) e RDSR (0x05)
continuam no `psram_romcall` antigo: sao curtas, ja' funcionavam no
silicio e, no QEMU, a leitura com o cache suspenso devolvia `0xFF`
(artefato do modelo) e ainda deixava um store logo depois sem efeito.

O `splhi`/`splx` continua em volta da chamada (uma unica vez, sem
caminho de retorno antecipado).  Este port **nao tem `m->intr`**: a
mascara e' o INTLEVEL do PS, e `islo()` le esse campo.  A checagem agora
sai em dois lugares: `boot: apos flashwr (int=...)` no `main` (ali o PS
ainda esta' mascarado pelo boot) e `fs: /tmp=.. /data=.. int=.. fw=..` no
`kdemoproc` (contexto normal de kproc, onde `int=1` prova que o
`flashwr` restaurou o PS).

### 81.5 Instrumentacao do boot (barata)

| marca | onde | o que significa |
|---|---|---|
| `boot: apos flashwr (int=.. ok=..)` | `main` | `flashwrinit` voltou; `islo()` ainda 0 (boot mascarado) |
| `boot: apos ramfs` | `kdemoproc` | `ramfsinit` ok |
| `datafs: replay: ...` + `datafs: defaults...` + `boot: apos datafs` | `ramfs.c`/`kdemoproc` | o replay passou; se parar em `defaults...` e' a escrita |
| `fs: /tmp=.. /data=.. int=.. fw=..` | `kdemoproc` | `int=1` = interrupcoes abertas; `fw=1` = particao `data` pronta |
| `boot: apos epdinit (ok=..)` | `kdemoproc` | `epdinit` voltou |
| `boot: apos disinit (vmachine)` | `emu/port/dis.c` | modulo inicial carregado; a VM vai assumir |
| `w/W`, `p/P`, `e/E`, `r/R`, `i/I`, `s/S` | `flashcmd` | comando em minuscula = comecou, maiuscula = voltou |
| `<`, `1`, `2`, `3`, `>` | `flashwr_safe` | `<` entrou; `1` ICache suspenso; `2` DCache suspenso; `3` comando voltou; `>` caches resumidos |

Nao ha uma etapa `fontpack` no kernel: a consolidacao (§77.2) removeu a
pre-carga e os packs sao lidos sob demanda pelo `openfont` da Mesa; o
que existe e' `mesa: init fonts`/`mesa: init ...` no log do Dis.

### 81.6 As duas imagens

| imagem | particoes | sha256 | entry | checksum | FS |
|---|---|---|---|---|---|
| `out/flash-bugfix-a.bin` | 5 (com `data`) | `bb75f8bbe1fcb3f9a02de9c7283e7bbeb9c52eadc5c9ca3335bc07f9dc2b6eb1` | `0x40378004` | `0x34` | soma `0xe2eefe18` |
| `out/flash-bugfix-b.bin` | 4 (sem `data`) | `ef8c37b61c185c38fd27e467512a79a4c9d29810ca7c976dbca819554dae48e0` | `0x40378004` | `0x34` | soma `0xe2eefe18` |

As duas usam o **mesmo kernel** (`kernel.bin` sha
`14482139db2c0ac2d076f6eaef0e69ea30e708e945a61b75c521e2c54821706f`);
muda so' a tabela de particoes.  A (a) tem a `data` e o caminho seguro
para investigar; a (b) e' a imagem de uso: sem a particao, o
`flashwrinit` devolve -2, `flashwrok=0`, o `datafs` sobe somente-leitura
(so' a raiz) e **nenhum comando de escrita/erase da SPI1 e' emitido**.
`/tmp`, pipes, terminal (ficha 08), perf, Mesa, WiFi shim, touch, som e
o resto ficam iguais.

`partitions-nodata.csv` (novo) e' a tabela da (b); o `mkflash.sh` passou
a aceitar `CSV=...` para nao precisar trocar o `partitions.csv` da raiz.

### 81.7 Validacao (QEMU, esta rodada)

| o que | log | resultado |
|---|---|---|
| boot da (a), primeira vez (data apagada) | `out/qemu-bugfix-a-final.log` | `datafs: /data pronto (6 nos, 332 bytes)`, `fs: ... int=1 fw=1`, `mesa: init ... frame 1 ok`, `epd: r#1 hi=5b107669`, sem panic |
| boot 2 da (a) (persistencia) | `out/qemu-bugfix-a-final2.log` | `datafs: replay: 6 registros, 6 nos, 332 bytes`, `append em 0x1000+0`, `int=1 fw=1`, frame `hi=5b107669` |
| boot da (b), sem `data` | `out/qemu-bugfix-b-final.log` | `flashwr: particao 'data' nao encontrada`, `fs: ... int=1 fw=0`, `datafs: sem a particao`, frame `hi=5b107669`, **zero** marcadores `<...>` de escrita |
| autoteste erase+PP+readback no QEMU | `out/qemu-wrtest5.log` | `flashwr: teste erase: ok, setor 0xff`; `teste leitura de volta ok (64 bytes iguais)`; `w<123>We<123>ErR` (leitura velha) |
| `ckimage.py` | `out/mkflash-bugfix-a.txt`/`-b.txt` | 5 segmentos, `entry 0x40378004`, checksum `0x34`, FS `0xe2eefe18` |

Observacao do QEMU: com o cache suspenso **tambem nas leituras** o
`flashwrread` devolvia `0xFF` e um store logo depois (o `flashwrok=1`)
nao persistia -- por isso o caminho seguro ficou restrito a `wr != 0`.
Com a escrita segura e a leitura antiga o autoteste de ida e volta passa
e a persistencia entre dois boots funciona.

### 81.8 O que esperar no Sticky

1. Gravar `out/flash-bugfix-b.bin` em 0x0 (16 MB, dio) e ligar: e' a
   imagem de uso.  O boot deve passar de `boot: apos datafs` para
   `boot: apos epdinit (ok=1)` e `boot: apos disinit (vmachine)`, e
   chegar a `mesa: init ... frame 1 ok` + `epd: r#1 hi=5b107669`.
   Nao deve aparecer nenhum `w<`/`p<`/`e<` (nao ha escrita de flash).
2. Para diagnosticar a `data`, gravar `out/flash-bugfix-a.bin` e capturar
   120 s.  O esperado e' ver 12 pares de escrita no primeiro boot
   (`w<123>W` + `p<123>P`) e `datafs: /data pronto (6 nos, 332 bytes)`.
   No segundo boot, `rR...` e `replay: 6 registros, 6 nos, 332 bytes`.
3. Se a (a) ainda parar, o ultimo marcador localiza o ponto:
   - sem `1`: travou no `Cache_Suspend_ICache`;
   - `<1` sem `2`: no `Cache_Suspend_DCache`;
   - `<12` sem `3`: a escrita nao voltou do `esp_rom_opiflash_exec_cmd`;
   - `3` sem `>`: travou no `Cache_Resume_*`;
   - `...>` mas sem a maiuscula (`P`/`W`/`E`): travou no retorno do
     `flashcmd` (improvável; o uppercase e' impresso logo depois do
     `splx`).
4. A (b) nao escreve na `data` por construcao: `/data` fica so' com a
   raiz (leitura), e' o preco de usar a imagem enquanto a escrita nao
   for confirmada no silicio.

### 81.9 Como reconstruir

```
cd inferno-os/os/esp32s3
make rootfs
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
cd ../../..
./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-bugfix-a.bin inferno-os/os/esp32s3/rootfs.img
CSV=$PWD/partitions-nodata.csv ./scripts/mkflash.sh inferno-os/os/esp32s3/kernel.bin out/flash-bugfix-b.bin inferno-os/os/esp32s3/rootfs.img
```

`FLASHSAFE=0` volta ao caminho antigo (comparacao); `FLASHWRTEST=1`
roda o autoteste de erase+PP+leitura no boot (so' QEMU, nao vai na
entrega).  O `flashwr.o` passou a depender do `.imgconf` -- sem isso um
`FLASHSAFE=0` deixava o objeto antigo na imagem seguinte.

### 81.10 O que fica aberto

- **Confirmar no silicio**: a (a) precisa de uma captura de 120 s.  Se o
  page program seguro passar, o proximo passo e' reativar a escrita da
  `data` na (b) e repetir o teste de persistencia.
- **Leitura segura**: no QEMU a leitura com o cache suspenso devolve
  `0xFF`; no silicio provavelmente funcionaria (a ROM ja' lia o replay
  antes), mas nao ha' motivo para trocar um caminho que funciona.  Fica
  documentado para quem quiser um dia suspender o cache em todas as
  operacoes.
- **Custo**: cada WREN/PP/SE agora suspende/retoma os dois caches e troca
  de pilha; e' ~algumas dezenas de microssegundos por comando, irrelevante
  para o log (poucos registros) e para o `compact` (496 setores).
- **`/data` na (b)**: o device `#P` continua no `devtab` e monta uma
  arvore vazia; se o usuario preferir nao ter `/data`, o caminho e'
  compilar `conf.c` sem o `datafsdevtab` (nao foi feito para nao mexer
  no que ja' funciona).

## 82. Round 82 (BUGFIX): a tela "lavada" (o cinza da estrutura) e a lentidao

Dois relatos do silicio sobre `out/flash-bugfix-b.bin` (`ef8c37b6`), que
boota e mostra a Mesa:

1. **tela "clarinha"/lavada**, com o histograma do primeiro refresh em
   `lev=41232/0/41208/301560` -- **L1 = 0**; a leitura do relato foi "o
   fundo da Mesa e' o nivel 1 e ele desapareceu";
2. **lento para usar** (o boot de ~40 s ja' era conhecido).

O resumo: o (1) **nao e' regressao do merge** -- o frame e' exatamente o
desenho aprovado e L1 = 0 e' o desenho (a Mesa usa papel L3 + banda L2).
O que "lava" a tela e' outra coisa: **no vidro deste Sticky o L2 (176)
quase nao se separa do papel**; a estrutura tem que ir para L1.  O (2)
tinha tres causas medidas: o `lateinit` queimando CPU (laco de `delay`)
no meio do primeiro frame, o **rearme do GT911 a cada ~30 s** com 6
`print`s (interface congelada por ~3 s) e prints de init/redraw a mais.

### 82.1 O L1 = 0 nao e' regressao: o frame e' o desenho

Tres provas independentes, todas com o *mesmo* histograma de 3 niveis
(L0/L1/L2/L3, sem L1):

| fonte | L0 | L1 | L2 | L3 |
|---|---|---|---|---|
| mockup aprovado `out/vl-mesa.png` (800x480) | 9,3% | **0,0%** | 11,4% | 79,3% |
| dump da Mesa que "funcionava" `out/mesa-night2-01-home.png` (400x240) | 10,7% | **0,0%** | 10,7% | 78,5% |
| `out/flash-bugfix-b.bin` no silicio (`lev=41232/0/41208/301560`) | 10,7% | **0,0%** | 10,7% | 78,5% |

O `docs/design-language.md` §"paleta" diz a mesma coisa: `fundo = L3
papel`, `superficie = L2 estrutura`, e **L1 (meia-tinta) so' existe no
campo de identidade da ficha Sobre e na moldura da Foto** -- nenhum
desses aparece no primeiro frame.  Ou seja: **L1 = 0 na home e' o
desenho**, nao um cinza que sumiu; o `mesa.b` nunca desenhou L1 na mesa.

O que *mudou* entre o perf puro e o consolidado e' so' a lombada (8
pestanas de 38 px em vez de 7 de 40 px): §77.8 mediu 774 pixels
diferentes, todos em y=216..239, e os dois hashes de plano do r#1
(`058ce0ad`/`9741e1a5` no pristino) diferem exatamente por isso.  O
`lev=` do consolidado (`41232/0/41208/301560`) e o do perf puro
(`41192/0/41208/301600`) diferem em 20 pixels de tinta (a pestana "08").

Conclusao: nao havia `monoable()`/`EPDPARTMAX` decidindo mono no
primeiro frame.  O log confirma: `epd: r#1 inicio ... part=0 nchg=0` e
`wave=1249216us` (o waveform grey de 1,22 s, nao o mono de ~0,5 s).

### 82.2 A causa do "lavado": L2 no vidro e' quase papel

A foto do painel desta unidade (`out/panel-photo.jpg`, a foto em que o
usuario validou o fundo cinza do wm) da', em tons de cinza da imagem:

| o que | valor no FB | tom na foto |
|---|---|---|
| papel (L3) | 250 | ~186 |
| **desktop do wm (L1, 0x77)** | 119 | **~154** |
| tinta (L0) | 0 | ~46 |

O L2 (176) cai **entre** o L1 e o papel: a ~8% do papel.  Com 78,5% da
tela em papel e 10,7% em L2, o vidro mostra uma folha quase branca com
tinta preta e as bandas de rotulo *quase invisiveis* -- exatamente o
"clarinha (lavada)" do relato.  O L1 do wm aparecia como cinza claro
porque esta' 17% abaixo do papel; o L2 esta' na metade disso.

Foi por isso que o relato "leu" o histograma como "o cinza sumiu": o
cinza que se ve' no vidro deste painel e' o L1, e o desenho usava L2.

### 82.3 A correcao: a estrutura vai para L1 (`BandLvl`)

Uma linha no `mesa.b`, com knob de A/B:

```
BandLvl:     con L1;                                   # era L2 (176)
...
st.grey = st.display.rgb(BandLvl, BandLvl, BandLvl);   # banda de rotulo
```

`st.half` (campo do Sobre/moldura da Foto) ja' era L1 -- agora as duas
coisas sao o mesmo cinza, o que neste vidro e' o *unico* cinza que se
separa do papel.  Para voltar ao desenho anterior: `BandLvl: con L2` e
recompilar o `mesa.dis`.

O que muda no frame (medido no QEMU, `out/fixscreen-01-home.png`):

| | bugfix-b | round 82 |
|---|---|---|
| valores distintos no FB | 3 (`0x00/0xb0/0xfa`) | 3 (`0x00/0x6e/0xfa`) |
| histograma (pixels de painel) | `41232/0/41208/301560` | **`41232/41208/0/301560`** |
| `epd: r#1 hi/lo` | `5b107669`/`95390b01` | **`95390b01`/`5b107669`** |

Os hashes **trocam de plano** porque o bit do cinza mudou de plano: L2
e' `0x24=0, 0x26=1`; L1 e' `0x24=1, 0x26=0`.  L0 (11) e L3 (00) sao
iguais nos dois planos, entao trocar o nivel da banda troca os dois
hashes inteiros -- e' a assinatura de que *so'* a banda mudou.  O
`lev=` do r#1 e' a prova que interessa: **L1 = 41208 (10,7%) e L2 = 0**.

Nada mais mudou na decisao de refresh: `monoable()` continua recusando
parcial quando o *destino* de um pixel que muda e' cinza (agora L1 em
vez de L2), e o `EPDPARTMAX` continua contando.  O que o L1 muda e' a
*leitura*: a banda e' o cinza que se ve', entao o `part=0` de "voltar
para a mesa" (que repinta as bandas) continua sendo o caminho certo.

### 82.4 A lentidao: tres causas, tres correcoes

**(a) O `lateinit` queimava CPU no meio do primeiro frame.**
`lateinitkproc` esperava o refresh *comecar* com
`for(i<500){ delay(10); sched(); }` -- `delay()` neste port e' **laco
ocupado** (§63), entao o kproc queimava 10 ms de CPU por volta.  No
silicio as 500 voltas levaram **19,2 s** (`late0=21,5 s`) e acordaram o
touch + os sensores (1,4 s + 5,7 s de `delay()`) **em cima do compose**
do primeiro frame (`compose=11390ms`).

Agora: `tsleep(&up->sleep, return0, nil, 10)` (o tick de 100 Hz acorda;
mesmo caminho do `testwait` do MESATEST) e a condicao passou a ser
`epdrefdone` -- um contador novo no `epd.c` incrementado quando o BUSY
do refresh baixa, exportado no `fns.h`.  Teto de 45 s, com saida na
hora se `epdok == 0` (painel fora) e com a rede do watchdog do beat
(dois refreshes abortados zeram `epdok`), entao o laco nao prende o
touch para sempre.  Efeito medido no QEMU: `late0` sai **2,3 ms depois
de `ref1`** (antes: 19 s depois do *inicio* do refresh).

**(b) O rearme do GT911 a cada ~30 s.**  `WAKERETRY = 6` (6 wakes de
5 s) fazia `i2crevive + touchinit` -- EN + reset + config de OTP, ~1,4 s
de `delay()` -- e o probe imprimia 4 linhas (pins/barramento/produto/
pronto) = ~1,3 s de Dis.  Parado, o aparelho congelava ~3 s a cada 30 s
e o primeiro toque podia cair no meio do rearme (chip resetado = toque
perdido).

- `WAKERETRY` 6 -> **24** (~2 min): o custo cai 4x e as defesas rapidas
  (wake de 5 s em 5 s e o watchdog de gesto `STUCKMS=2 s`) ficam;
- o probe do rearme fica **quieto** (`touchquiet`): so' "rearmando" e
  "rearme ok/falhou" saem;
- o print do wake caiu de 6 para 2 (`touchwakecnt <= 2`).

**(c) Prints.**  Cada `sys->print` de um prog Dis e' um handoff do
release/acquire (~325 ms no silicio, §77.6).  Cortes:

| onde | antes | agora |
|---|---|---|
| init da Mesa | 4 linhas (init, config, dica, texto UTF-8) | **2** (init+config+texto numa; dica na outra) |
| `mesa: redraw(...)` por commit | 8 primeiros | **4 primeiros** |
| probe do touch (rearme) | 4 | **0** |
| wake do touch | 6 | **2** |

O `mesa: redraw(...) t=.. compose=.. commit=.. total=..` continua saindo
nos 3 primeiros toques -- e' com ele que se mede o toque-ate-o-commit.

### 82.5 O que foi medido nesta rodada (QEMU) e a conta no silicio

QEMU da imagem final (`out/qemu-fixscreen-final.log`):

```
mesa: init t=480ms fonts=+30 [26=20 19=0 15=10 13=0 mono=0] image=+10 yaml=+30(7 ws) setup=+0
      | frame 1 ok (60 ms) setupio=+2190ms | po=1 btn=0 log=1 kbd=1/1 som=desligado | 200 runes, 0 ausentes
perf: boot/3 ink1=1284797(+186521) ref1=5251934(+3967137) late0=5254278(+2344)
epd: r#1 ... total=3653841us lev=41232/41208/0/301560
epd: r#1 hi=95390b01 lo=5b107669
fb: 400x240 chan=GREY8 valores=3 aa=0/96000      (Ctrl-P; L0 10308 / L1 10302 / L3 75390)
```

A conta do boot no silicio, com os numeros do `boot-bugfixb.log`.  O
fim do r#1 sai de dois lugares que concordam: o `gap=39488647us` do r#2
e o `mesa: redraw(clock) #2 t=85730ms` poem o fim do r#1 em **~46 s**
(o `total=3870032us` do r#1 poe o inicio em ~42 s; o `t=33740ms` do
redraw(init) + `total=11810ms` fecha o commit em 45,6 s):

| etapa | bugfix-b (silicio, medido) | round 82 (estimativa) |
|---|---|---|
| Mesa inicia | 5,77 s | 5,77 s |
| fontes (5 packs, com o `lateinit` competindo) | 21,5 s | ~16 s |
| image+yaml+setup | 6,5 s | ~5 s |
| compose do 1o frame | 11,4 s | ~6-7 s |
| quiet + refresh (planos+wave) | 3,9 s | 3,9 s |
| **primeiro pixel** | **~46 s** | **~35-40 s** |

O que da' para afirmar sem o silicio: `late0` deixa de cair aos 21,5 s e
vai para o fim do r#1, e as ~7 s de `delay()` do touch+sensores deixam
de rodar durante o compose.  A estimativa de -8 a -10 s no boot vem
disso; o numero exato sai no proximo `perf: boot/3` (agora com
`ref1` e `late0` colados).

Para o **toque** (~4 s hoje), as parcelas no silicio sao: compose
~1,5 s + commit 0,34 s + silencio 0,15 s + refresh ~2 s (init 0,04-0,06
+ planos 0,3-0,6 + waveform 1,25 s; o r#1 do bugfix-b gastou 3,9 s
porque o compose ainda rodava junto).  O round 82 corta ~0,3 s de print
no comeco de cada toque e elimina o rearme de 30 s; **o resto e' o Limbo
do compose e o piso do waveform** -- os dois itens de bancada de
§77.10/§61.9 (display list em C e LUT de 4 tons, ~500 ms).  O parcial
mono (`0x22=0xFC`, wave ~0,5 s) so' entra quando todo pixel que muda vai
para L0/L3; com as bandas em L1 isso continua valendo porque banda nao
muda em toque de tinta.

### 82.6 A imagem

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-fixscreen.bin` (**gravar em 0x0**, 16 MB, dio) | 16.777.216 | `98599af12540e6871e8e2e98bb4ec604648a2b47f86dfe571cdffb58a917230f` |
| `inferno-os/os/esp32s3/kernel.bin` | 754.880 | `4aeb2c611406069b90b6bf00c2e11332df5b0adfe0c1babf217b7aed26c4c6e0` |
| `inferno-os/os/esp32s3/rootfs.img` | 576.784 | `6640100a46d9c01bf58cd817cd92313b9d8373afa9f61e09026a069fc51f0748` |
| `rootimg/dis/mesa.dis` | 51.843 | `f8b9b5389b46dd4260eda64b333139c1ca3c5af602b9cdef60d01fda778c8aad` |

**entry `0x40378004`**, `checksum 0x50`, 5 segmentos, `.imgconf` =
`/dis/mesa.dis||||||||||1|||1|1|1||||||1|||` (EPDPARTIAL=1, CPUMHZ=1,
BEAT=1, LATEINIT=1, WIFI=1; sem MESATEST).  `ckimage.py`: OK (entry,
checksum, sha256 do segmento, `.iram.text` e `.irom` iguais ao ELF).
FS: **174 qids / 151 arquivos / 575.689 B** de arquivos (576.720 B
somados, imagem 576.784 B, soma `0x72e980c3`) -- a soma mudou em relacao ao bugfix-b (`0xe2eefe18`)
porque o `mesa.dis` mudou.

**Particao**: a mesma escolha da bugfix-b -- `partitions-nodata.csv`
(4 particoes, **sem** `data`): `flashwrinit` devolve -2, `fw=0`, `/data`
so' com a raiz e nenhum comando de escrita/erase da SPI1.  A `data`
continua para a proxima captura do §81 (a imagem com ela se refaz com
`partitions.csv`).

### 82.7 O que esperar no Sticky

1. Boot: a ordem do log muda de proposito -- `touch: pinos ...` e
   `i2c: scan ...` agora saem **depois** de `epd: r#1 hi=...`
   (`late0` colado em `ref1`).  Se o painel nao existir, o touch sobe
   igual (o laco sai na hora).
2. Primeiro frame: `epd: r#1 inicio ... part=0 nchg=0` e
   **`lev=41232/41208/0/301560`** -- *L1 = 41208, L2 = 0*.  Os hashes
   saem **`hi=95390b01 lo=5b107669`** (trocados em relacao ao bugfix-b;
   e' a assinatura da banda ter mudado de plano).
3. A tela deve mostrar as **bandas de rotulo em cinza visivel** (o
   mesmo cinza do desktop do wm na foto do painel), nao mais quase
   brancas.  Se ficar *escuro demais*, `BandLvl: con L2` volta ao
   desenho anterior.
4. Toque: abre ficha, pestana, teclado e o terminal (ficha 08) como
   antes; `mesa: redraw(...) compose=.. commit=..` sai nos 3 primeiros
   commits.
5. Sem atividade, o `touch: wake#N` sai nos wakes 1 e 2 e depois so' a
   cada 60; o `touch: rearmando` so' depois de ~2 min parado e com 2
   linhas (era 6).
6. Se o painel travar num refresh, o watchdog do beat aborta em 6 s e,
   em dois abortos, `epdok=0` -- o `lateinit` destrava na hora.

### 82.8 Como reconstruir

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
cd os/esp32s3 && make rootfs
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
cd ../../.. && CSV=$PWD/partitions-nodata.csv ./scripts/mkflash.sh \
   inferno-os/os/esp32s3/kernel.bin out/flash-fixscreen.bin inferno-os/os/esp32s3/rootfs.img
```

Conferencia no QEMU (30 s bastam para o boot):

```
./scripts/runqemu.sh out/flash-fixscreen.bin 40 | tee out/qemu-fixscreen-final.log
# Ctrl-P (0x10) no stdin despeja o framebuffer: `FBSTART 400 240` ... `FBEND`
python3 scripts/fbdumps.py <log> out/fixscreen       # precisa de Pillow
```

### 82.9 O que fica aberto

- **Compose (~1,5 s por toque)**: e' CPU de Limbo no silicio (~100k
  instrucoes/s).  O caminho continua sendo a display list em C (§77.10);
  cortar isso em Limbo nao tem onde -- o `diff`/`readframe` ja' sairam
  do commit.
- **Fontes (16-21 s no boot)**: o custo e' o numero de chamadas lib* --
  1 `open` + 1 `fstat` + 1-2 `read` por pack e ~2 por subfonte (35
  subfontes nas 5 familias).  Duas saidas para outra rodada: (a) um
  **unico** `mesa.pack` com as 5 familias (economiza 4 aberturas) e (b)
  o decode do pack como imagem **client-side** -- mas o glyph e' *fonte*
  de desenho para a tela (server-side), entao client-side provavelmente
  troca syscalls de carga por bytes por glyph; medir antes.
- **L2 no vidro**: a medicao da foto (§82.2) e' de uma unidade e de uma
  foto JPEG; se aparecer um segundo Sticky com outro lote de painel, o
  mesmo teste (`BandLvl` L1 x L2) decide.
- **`/data`**: a escrita segura do §81 continua sem confirmacao no
  silicio; a entrega segue sem a particao.

## 83. Round 83: um refresh por toque, o carimbo fora e a ficha 09 (energia)

Tres pedidos do usuario nesta rodada, em ordem de prioridade:

1. **P1 — interacao em 1 refresh**: tocar numa pestana gastava DOIS
   refreshes (o ack no down, a ficha no up).  No silicio cada refresh
   levava ~3,3 s (o ack) + ~3,2 s (a ficha): o toque inteiro ficava em
   6-8 s.
2. **P2 — sem carimbo, conteudo vivo**: a barra `ha N s · N tons` saiu do
   layout; no lugar dela cada superficie mostra **o dado de agora** e se
   repinta sob uma politica de throttle (1 refresh por janela, com o
   conteudo mais novo, coalescendo o que chegar no meio).
3. **P3 — ficha 09 "energia"** (carregando?, capacidade, autonomia,
   grafico de tendencia, uptime e perfil) + o icone da bateria na regua
   virou alvo; a linha "bateria" saiu da ficha 06.

Junto veio a **integracao do BQ27220** (o driver estava so' no
`esp32-sys`): `/dev/battery` no kernel e o gauge lido pela Mesa.

### 83.1 O incidente do `mesa.b` (e o que foi reconstruido)

O fonte do `mesa.b` da rodada 82 **foi perdido** no meio da rodada: um
comando meu (`git show HEAD:... > mesa.b`, para tirar um backup) truncou
o arquivo, e o repo **nao tem commits** (`fatal: invalid object name
'HEAD'`) -- o shell truncou antes do git falhar.  Nao havia backup, o
`mesa.b` nao esta' no index do git, e as copias irmaas
(`~/repos/esp32-{mesa,shell,fs,net,kbd,perf}`) sao de rodadas anteriores.
O binario (`mesa.dis`, sha `f8b9b538...`) existe na imagem entregue, mas
fonte nao.

**Reconstrucao** (validada no QEMU antes de qualquer mudanca nova):

- base = `esp32-perf/appl/mesa/mesa.b` (rodada 77: `commit` sem
  `readframe`/`diff`, `setupio` depois do 1º frame, `openfont2` do
  fontpack, cobertura em tabela hash, `redrawband`);
- enxerto da **ficha 08 (terminal)** do `esp32-shell` (o diff entre as
  duas pontas tem 54 hunks; os 11 de adicao pura entraram mecanicos, os
  demais -- `State`, `init`, `scrollmax`, `kbdset`, `scrollstep/jump`,
  `mkctl`/`/mnt/mesa/term`, `drawficha`, `release` -- a mao);
- redaplicados os deltas do §82: `BandLvl: con L1`, os cortes de print.

O resultado tem **5103 linhas** (mais comentario que o original: cada bloco novo explica o porque) e compila com o mesmo `limbo`; o
`epd: r#1` saiu `hi=bc681539 lo=128d4981` (layout novo, ver 83.6) e o
boot nao tem panic.  **Licao**: `cp mesa.b mesa.b.r82bak` antes de
qualquer comando que abra o arquivo para escrita; `git show ... >` e'
escrita mesmo quando o git falha.

### 83.2 P1: o down nao pede refresh

`handleptr()` no down so' marca o alvo (`st.downkind/downi`); **nada e'
commitado**.  No `release()` o tap decide:

- destino muda (pestana, painel, "‹ mesa", icone da bateria, perfil) →
  **um** `compose` (que ja' desenha a pestana de destino invertida -- o
  ack) + **um** `commit`;
- destino nao muda (tocar a pestana que ja' esta' aberta, "‹ mesa" na
  mesa, linha de leitura) → `ackband()`: recompoe so' a lombada e commita
  so' aquela faixa -- e' o unico refresh daquele toque;
- swipe/gesto cancelado → **nenhum** refresh (antes era um commit de
  "cancel" que o up so' apagava);
- a tecla do teclado virtual tambem entrou: o down so' marca,
  `kbdpress()` aplica no up e a runa nova entra na mesma composicao.

O ack deixou de ser uma linha invertida na pestana *antiga* e passou a
ser a propria pestana de destino acesa (L0 sobre papel).  Ganho medido:
**1 `epd: r#N` por toque** (antes 2).  No QEMU (`out/qemu-e3.log`):

```
mesatest9: tap pestana 06 (273,228) -- 1 refresh?
mesa: redraw(tap) #2 t=7400ms compose=240ms commit=40ms total=280ms
epd: r#2 inicio gen=2 dirty=1+0 part=1 nchg=21305 [0 0 400 240] flush=2
```

`part=1` = parcial mono: a troca mesa→ficha de texto nao precisa de grey
(o cinza das bandas da mesa *sai*; o `monoable()` so' olha o destino).

### 83.3 P2: o carimbo saiu, o palco cresceu

`drawstamp()` foi removida; `StampY` deixou de existir e `StageY1` foi de
200 para **216** -- os 16 px sao de conteudo:

| faixa | antes | agora |
|---|---|---|
| regua | 32 | 32 |
| palco | 32..199 (168) | **32..215 (184)** |
| carimbo | 200..215 (16) | -- |
| lombada | 216..239 (24) | 216..239 (24) |

Com isso: `Row1` 92 → **100** (2x2 da mesa e da ficha 09 fecham em 216),
as linhas do log e da saida do terminal vao de 9/12 para **11/12**, e a
grade do teclado usa `KbKeyH` 32 → **36** (144 px, encosta no palco sem
sobra).  A lombada ganhou a **9ª pestana**: `TabW` 38 → 34 e `TabX0` 88 →
86 (9 x 34 = 306; 86+306 = 392; alvo de 34 px).

### 83.4 P2: throttle -- um refresh por janela, conteudo mais novo

Regra (toda no cliente, `mesa.b`):

| fonte | quando | o que pinta |
|---|---|---|
| relogio da regua | quando o minuto vira (<= 60 s) | so' a faixa do relogio (56x31) |
| ficha 01 ambiente | 10 s, **so' com a ficha na tela** | o corpo da ficha |
| ficha 02 log | a cada linha nova | o corpo da ficha, **coalescido** |
| ficha 08 terminal | a cada saida do sh | o corpo da ficha, coalescido |
| ficha 09 energia | 60 s, so' com a ficha na tela | o corpo da ficha |

`WinInk = 500 ms` e' o piso entre dois commits: um parcial mono custa
~0,3-0,9 s de vidro, entao commitar mais rapido so' enfileirava
refreshes.  O que chega na janela fica em `st.pend` (bits) e as linhas em
`st.coal`; o proximo commit pinta o estado mais novo.  **Toque do usuario
tem prioridade**: `release()` chama `redraw()` direto, sem passar pela
janela.

Contador no log do kernel (`epd.c`): `coalesced=M` = flushes a mais
fundidos na mesma imagem (`dirty=D+I` continua sendo os flushes).  E a
Mesa imprime, nos 4 primeiros batches, quantas linhas entraram:

```
mesa: log +28 linha(s) -> 1 refresh (janela 500 ms)
mesa: log +13 linha(s) -> 1 refresh (janela 500 ms)
epd: r#3 inicio gen=6 dirty=4+4 part=1 nchg=10782 [0 32 400 216] flush=6
```

**Anti-laco**: as linhas que o proprio refresh imprime (`epd: ` e
`mesa: `) nao contam como "linha nova" para o auto-tail -- sem esse
filtro, pintar o log geraria 3 linhas que gerariam outro refresh, para
sempre.  E o auto-tail so' existe com a ficha 02 visivel.

### 83.5 P2: o desenho reativo (contrato)

O laco unico (`alt`) ja' era o desenho (um canal por fonte).  Esta rodada
fechou o contrato:

- **fonte → canal**: `/dev/pointer` (`ptrch`), `/dev/buttons` (`btnch`),
  `/dev/log` (`logch`), saida do sh (`termch`), teclado (`kbdch`),
  gesto (`gestch`), ctl/status (`ctlch`/`statch`) e as fontes periodicas
  (relogio, SHT40/RTC, gauge) por **um** canal novo `evch` (`chan of
  Evento`, ADT de 4 ints **por valor**: zero alocacao por evento);
- **dirty(regiao)**: `arm(st, bit)` marca a regiao (relogio / palco /
  lombada) e `flushpending()` escolhe **uma** pendencia por tick (200 ms)
  respeitando `WinInk`;
- **visible(bool)**: `subscribe()` publica no canal `subch` o que esta'
  na tela (`SubAmb`, `SubEnergy`); o kproc de conteudo **so' le** as
  fontes assinadas.  Log/terminal ja' eram assim (`logline`/`termout` so'
  armam com a ficha visivel).  Ficha nao visivel = **zero leitura, zero
  refresh**;
- **um unico kproc** para o periodico (`contentproc`), um ticker
  (`tickerproc`, 200 ms) e o `termticker` que ja' existia.

Tabela por ficha (fonte / visibilidade / regiao):

| ficha | fonte | assina quando | regiao |
|---|---|---|---|
| 01 ambiente | `/dev/rtc` + `/dev/th` (10 s) | visivel | palco |
| 02 log | `/dev/log` (por linha) | visivel | palco |
| 03 anotacoes | teclado (`/dev/keyboard`) | sempre (evento) | palco |
| 04 leitor | YAML (estatico) | -- | -- |
| 05 calculadora | YAML (estatica) | -- | -- |
| 06 sistema | `/dev/buttonsctl` na abertura | -- | palco |
| 07 sobre | estatica | -- | -- |
| 08 terminal | `file2chan /mnt/mesa/term` + teclado | visivel | palco |
| 09 energia | `/dev/battery` (60 s) + `/dev/power` (uptime/perfil) | visivel | palco |
| regua | `/dev/time` (10 s, commit no minuto) | sempre | faixa do relogio |

### 83.6 P3: a ficha 09 "energia"

**Kernel**: `bq27220.c` entrou na arvore (veio do `esp32-sys`), com o
`/dev/battery` no `devsensors.c` no formato completo:

```
voltage=4120mV current=-120mA percent=78% capacity=1234/1500mAh
design=1500mAh temp=25.4C status=discharging flags=0x0001
```

`bq27220init()` roda no `sensorsinit()` (uma linha no boot).  **No
silicio desta unidade o gauge ja' responde no scan** (`i2c: scan 0x55 ok
(BQ27220 gauge: /dev/battery)`, §82 do log antigo), entao a ficha 09
deve mostrar dado de verdade; no QEMU ele nao existe e a ficha mostra
"sem bateria" (ou o `BQTEST=1` mostra valores plausiveis).

**Mesa**: ficha 09 = grade 2x2 da lingua, com os 4 paineis do dado:

- **bateria**: SoC em 26, `restante/cheio mAh`, tensao/corrente/temp,
  design e flags; no canto da banda, o estado com seta desenhada
  (carregando ↑ / descarregando ↓ / cheia / repouso / ausente);
- **tendencia**: sparkline de 24 amostras de corrente (barras em torno do
  eixo 0: para baixo descarga, para cima carga), desenhada num image
  fora da tela (`redrawplot`) e blitada -- o compose nao paga as barras;
- **autonomia**: `restante / corrente media` (so' amostras em descarga),
  a media e o **uptime** (`clockuptimems()` do kernel via `/dev/power`);
- **perfil**: 3 botoes de 44x32 (eco / equil / desem), o ativo invertido.

Alvos: o icone da bateria na regua e' um alvo de **40x32** (`BatTgtX=356`)
em qualquer view -- o icone tem 24x10 e alvo pequeno em tinta eletronica
nao se acerta.  A linha "bateria" saiu da ficha 06 (agora 3 linhas: som,
memoria, sobre).

O **nivel** da bateria no icone e' uma barra interna de 1 draw (antes
eram 3 barras fixas, decorativas -- um icone que nao dizia nada).

### 83.7 P3: perfis de energia (com efeito de verdade)

`profile.c` (novo) + `/dev/power` (devsensors).  Sem light sleep (fora
de escopo por decisao do usuario), o perfil muda **quatro** coisas reais:

| perfil | CPU | beat | wake do touch | silencio do epd |
|---|---|---|---|---|
| econômico | 80 MHz | 10 s | 10 s | 250 ms |
| equilibrado (**default**) | 160 MHz | 5 s | 5 s | 150 ms |
| desempenho | 160 MHz | 2 s | 1 s | 100 ms |

- `cpuset()` virou **bidirecional** (80 <-> 160; o seletor e'
  `CPU_PERIOD_SEL`: 0 = PLL/6, 1 = PLL/3) -- antes so' subia, e a imagem
  saia com `CPUMHZ=1`, que caia no `mhz != 160` e **nao fazia nada**: o
  silicio rodava a 80 com o knob "ligado".  Esse era um ganho de 2x
  parado na mesa.
- `beatset()` (beat.c), `touchwakeset()` (touch.c), `epdsetquiet()`
  (epd.c, alvo BASE do silencio; o aprendizado soma por cima ate'
  `EPDQUIETMAX`).

`/dev/power` le' `profile=... cpu=... beat=... wake=... quiet=...
uptime=...ms` e escreve `eco|equilibrado|desempenho` (ou
`economico`).  A ficha 09 escreve nele pelo botao; `echo desempenho >
/dev/power` no shell faz o mesmo.

### 83.8 Persistencia (lado Mesa)

`stateread()` le' `/data/lib/ndb/local` no boot e aplica `ficha`, `som`,
`perfil`.  `statewrite()` **nao escreve o arquivo**: manda
`config chave=valor` para o `/data/ctl` do kernel (o `#P` nao implementa
OTRUNC e o attrdb e' do kernel -- contrato com a sessao do round 84).
Sem o ctl (imagem sem a particao `data`, que e' a desta entrega) o open
falha, nada e' gravado e a Mesa sobe no default; `saved=0` no
`/mnt/mesa/status` mostra isso.

### 83.9 Medicoes e o que esperar no silicio

QEMU (`out/qemu-e3.log`, `out/qemu-e4.log`, `out/qemu-e5.log`) -- o epd
do QEMU gasta ~2-5 s por refresh (modelo do SPI2), entao os tempos de
*refresh* nao valem; o que vale e' a **contagem** e o **compose**:

| o que | QEMU |
|---|---|
| boot → 1º frame | `mesa: init ... frame 1 ok (40-70 ms)` (a CPU ja' em 160 MHz) |
| toque na pestana | 1 x `epd: r#N`, `part=1` (parcial mono), compose 220-410 ms |
| icone da bateria | 1 x `epd: r#N`, `part=0` (grey: a ficha 09 tem bandas L1) |
| log com 28 linhas | `1` refresh (`coalesced=7` no epd) |
| troca de perfil | `power: profile=...` + 1 refresh |

Conta no silicio (CPU 160 MHz; as parcelas de ~30 ms/RPC do compose a
80 MHz caem pela metade):

| etapa | antes (80 MHz, medido no silicio, r#3/r#4 do `boot-fixscreen.log`) | agora (160 MHz, 1 refresh, estimado) |
|---|---|---|---|
| ack (refresh separado) | 3,31 s | **0** (entra na mesma composicao) |
| compose da ficha (~68 RPCs → ~30) | 2,06 s | **~0,4-0,6 s** |
| commit (1 draw do frame) | 0,73 s | ~0,3-0,35 s |
| silencio + init do epd | ~0,3 s | ~0,2 s |
| planos + hash (medido a 160 no round 63: p0=69 ms, p1=53 ms) | 1,0-1,9 s | **~0,15-0,3 s** |
| waveform mono | 0,52 s | 0,5 s |
| **toque → ficha** | **6,5 s (2 refreshes)** | **~1,6-2,0 s** |

A ficha 09 (bandas L1 no destino) paga o waveform grey (1,22 s) em vez do
mono: **~2,4-2,7 s** -- e' a unica ficha que abre em grey.

O log e o terminal saem a 1 refresh por janela de 500 ms; o relogio
custa um parcial de 1 linha (~0,8 s de vidro) por minuto.

### 83.10 "Fontes SVG" -- por que nao vale para este port

O `draw` deste port e' **bitmap 1-bit (GREY8, 4 tons) com fontes `.font`
proprias**; nao ha' rasterizador de vetor nem cache de glifos escalaveis.
SVG/TTF exigiriam um rasterizador (curvas, hinting, antialiasing) e um
cache de glifos por tamanho -- e o compose passaria a pagar rasterizacao
por glifo novo.  O caminho, se um dia for preciso, e' **TTF rasterizado
no host para o formato `.font`/`.pack`** (ja' desenhado no §78.9), nao um
rasterizador no ESP32.

### 83.11 A imagem

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-energy.bin` (**gravar em 0x0**, 16 MB, dio) | 16.777.216 | `c5a4eaa482bf8f8be3f57140fad998475f754ee3e91dcd02dc9a6f0c91d295f9` |
| `inferno-os/os/esp32s3/kernel.bin` | 757.392 | `811bbef4cadf21cf7f98c1b69b24c8007b3d98ed14d7a833f1d0593e60df834b` |
| `inferno-os/os/esp32s3/rootfs.img` | 592.992 | `c027e58cece69c1566784d6efd7d6c1c3012ffec5624616cd1d354b26da71ab9` |
| `rootimg/dis/mesa.dis` | 68.061 | `202fca7151e5640b2dcb2f5f85d466174b35b7c3e296fecb795b95fbab2ea4a1` |

**entry `0x40378004`**, `checksum 0x7e`, 5 segmentos, `.imgconf` =
`/dis/mesa.dis||||||||||1|||1|1|1||||||1|||||` (EPDPARTIAL=1, CPUMHZ=1,
BEAT=1, LATEINIT=1, WIFI=1; sem MESATEST/BQTEST).  `ckimage.py`: OK
(entry, checksum, sha256 do segmento, `.iram.text` e `.irom` iguais ao
ELF).  FS: **174 qids / 151 arquivos** (imagem 592.992 B; a soma sai no
`make rootfs`).  **Particao**: `partitions-nodata.csv` (4 particoes,
sem `data`) -- a mesma escolha do round 82; a escrita da `data` segue sem
confirmacao no silicio (§81.10) e a persistencia da Mesa so' liga quando
o kernel do round 84 estiver junto.

### 83.12 O que esperar no Sticky

1. **Boot**: `cpu: 80 -> 160 MHz (period=1, LDO=...); cpu: 160 MHz`.
   O `mesa: init ...` sai em **uma** linha com `fonts/image/yaml/setup`,
   `frame 1 ok` e `ficha=0 pend=0` (nada pendente no 1º frame).
2. **Primeiro frame**: `epd: r#1 ... lev=41048/41208/0/301744` (L1 =
   41208, L2 = 0 -- a estrutura em L1 do §82) e `hi=bc681539
   lo=128d4981` (layout novo: sem carimbo, palco 184, 9 pestanas).
   A tela deve mostrar as 4 fichas da mesa mais altas, a lombada com 9
   pestanas e o icone da bateria com o nivel.
3. **Toque numa pestana**: **um** `epd: r#N` com `part=1` (se a ficha for
   de tinta) e o `mesa: redraw(tap) compose=... commit=...` nos 4
   primeiros.  Esperado: **~2 s** ate' a ficha no vidro.
4. **Icone da bateria** (regua, 356..396 x 0..32): abre a ficha 09; o
   primeiro refresh e' grey (`part=0`) por causa das bandas L1.  Com o
   gauge respondendo: `bq27220: voltage=... current=... percent=...
   capacity=... status=...` no boot e os 4 paineis com dado.
5. **Perfis**: tocar eco/equil/desem imprime `power: profile=...</>` e
   `mesa: perfil ...`.  Em `eco` o `cpu:` desce para 80 MHz (e o compose
   dobra de tempo); em `desempenho` sobe para 160 e o beat vai a 2 s.
6. **Log vivo** (ficha 02): `mesa: log +N linha(s) -> 1 refresh (janela
   500 ms)` e `epd: r#N ... coalesced=M`.
7. **Ficha 06**: 3 linhas (som, memoria, sobre) -- a "bateria" nao esta'
   mais la'; o rodape aponta a ficha 09.
8. Se o painel travar num refresh, o watchdog do beat aborta em 6 s
   (inalterado); `epd: WATCHDOG` no log diz a fase.

### 83.13 Como reconstruir

```
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
cd os/esp32s3 && make rootfs
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
cd ../../.. && CSV=$PWD/partitions-nodata.csv ./scripts/mkflash.sh \
   inferno-os/os/esp32s3/kernel.bin out/flash-energy.bin inferno-os/os/esp32s3/rootfs.img
```

Roteiros de QEMU desta rodada (compilados no kernel, nao vao na entrega):
`MESATEST=9 BQTEST=1` (mesa → ficha 06 → energia → perfil → mesa, com 5
dumps) e `MESATEST=10` (log ao vivo + terminal + teclado).  `BQTEST=1`
troca o gauge por valores plausiveis (4120 mV, -120 mA, 78%, 1234/1500
mAh).  `PROFILE=eco` grava uma imagem que sobe a 80 MHz.

### 83.14 O que fica aberto

- **Silicio**: os numeros de 83.9 sao conta a partir do que foi medido
  nas rodadas 63/77/82; o `mesa: redraw(tap)` e o `epd: r#N` da primeira
  captura fecham a conta.
- **160 MHz como default**: o silicio desta unidade ja' rodou 160 MHz no
  round 63, mas se aparecer uma unidade que nao suba a PLL, a imagem de
  fallback e' `make image ... PROFILE=eco`.
- **Ficha 04/05**: continuam estaticas (YAML) -- o contrato de paineis
  reativos esta' pronto para elas quando houver fonte de dado.
- **P4 (pausar o leitor do /dev/log)**: nao foi preciso -- a leitura do
  `/dev/log` **bloqueia** no kernel (rendezvous do klog), entao com a
  ficha escondida o custo ja' e' zero; o que a rodada fez foi parar de
  *pintar*.  Documentado aqui em vez de implementado.
- **`/data`**: a persistencia (83.8) so' liga com o ctl do round 84 e a
  particao `data`; a entrega segue sem a particao.
- **Compose**: ainda sao ~25-40 RPCs ao `/dev/draw` por ficha (as bases
  da regua/lombada tiraram ~40).  A display list em C (§77.10) continua
  sendo o caminho para ~0,1 s.

## 84. Round 84: a particao `data` funcional e as configuracoes em `/data/lib/ndb/local`

O §81 deixou a escrita da flash (page program) provada no QEMU mas **sem
confirmacao no silicio**, e por isso a imagem de uso (`flash-fixscreen`)
saiu com `partitions-nodata.csv` (4 particoes).  Esta rodada fecha o
assunto: a `data` volta para a imagem, o silicio confirma a escrita, e as
configuracoes do Sticky (som, orientacao, escala, carimbo e perfil de
energia) passam a morar em `/data/lib/ndb/local` -- o attrdb que a Mesa
le' no boot (o `/etc/mesa.yaml` do rootfs continua sendo o default de
layout).

**Isto substitui a ressalva de §82.6 e §83.8**: a imagem de uso agora TEM
a particao `data` (5 particoes) e a Mesa do round 83 le'/grava a
configuracao por ela.

### 84.1 O §81 fechou no silicio (a sonda)

Antes de recompilar qualquer coisa, uma sonda isolada foi montada a partir
dos **binarios exatos do fixscreen**: `kernel.bin` (sha `4aeb2c61...`) e
`rootfs.img` (sha `6640100a...`) foram extraidos da propria
`out/flash-fixscreen.bin` (`0x10000` e `0x410000`), e so' a tabela de
particoes foi trocada para a de 5 particoes.  Nada de codigo novo:

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-data-probe.bin` | 16.777.216 | `f8aab2ed48a5d9eb51d8b5066019dc9be37b65edc56389c16bea85f97a86e3c9` |

No Sticky (`out/boot-data-probe-1.log`/`-2.log`):

```
flashwr: JEDEC id ef4019 status 0x00
datafs: defaults...
w<123>Wp<123>P ... (12 pares)
datafs: /data pronto (6 nos, 332 bytes)
fs: /tmp=8 /data=9 int=1 fw=1
epd: r#1 hi=95390b01 lo=5b107669
-- segundo boot --
datafs: replay: 6 registros, 6 nos, 332 bytes de dados; append em 0x1000+0
```

Ou seja: **a escrita segura do round 81 (caches suspensos) funciona no
silicio.**  A causa do travamento de §81.3 estava certa e o caminho
`flashwr_safe` (`.iram.flash`, pilha de DRAM, `Cache_Suspend/Resume`) e' o
que faz a diferenca -- o kernel da arvore ja' o tinha; a sonda so' provou.

### 84.2 A `data` volta para a imagem

A tabela de uso passa a ser a `partitions.csv` de 5 particoes (a
`partitions-nodata.csv` fica para o A/B sem a particao):

| Name | Type | SubType | Offset | Size |
|---|---|---|---|---|
| nvs | data | nvs | 0x9000 | 0x6000 |
| phy_init | data | phy | 0xF000 | 0x1000 |
| factory | app | factory | 0x10000 | 0x400000 |
| rootfs | data | 0x40 | 0x410000 | 0xA00000 (10 MB) |
| **data** | data | **0x41** | **0xE10000** | **0x1F0000** (1984 KB, 496 setores) |

O `mkflash.sh` ja' usa `partitions.csv` por default (`CSV=...` continua
valendo para a tabela sem `data`), preenche a imagem ate' 16 MB com `0xFF`
e portanto a `data` sai **apagada** -- o estado que o `datafs` espera.  O
`rootsel`/`rootsel.c` nao muda: a janela da MMU continua so' com a
`rootfs`; a `data` e' lida/escrita por comando (`flashwrread`/
`flashwrprog`), nunca pela janela.

### 84.3 O attrdb de configuracao

Na primeira vez (log vazio) o `datafs` cria a arvore padrao -- 6 nos:
`/data/ctl`, `/data/notas`, `/data/lib`, `/data/lib/ndb`,
`/data/lib/ndb/local` (e a raiz).  O `local` nasce com:

```
# /data/lib/ndb/local -- configuracoes (attrdb; '#' comenta)
# lidas pela Mesa no boot; /etc/mesa.yaml = default de layout.
# gravar: echo 'config som=ligado' > /data/ctl
sistema=inferno-esp32s3
	versao=round84
	data=/data
	tmp=/tmp
	som=desligado
	orientacao=retrato
	escala=1.0
	carimbo=desligado
	perfil=equilibrado
	wifi-ssid=
	wifi-senha=
	notas=/data/notas
```

| chave | valores canonicos | efeito |
|---|---|---|
| `som` | `ligado` / `desligado` | global de som do kernel (`buttons.c`), ficha 06 |
| `orientacao` | `retrato` / `paisagem` | ficha 06 (ainda nao gira o desenho) |
| `escala` | numero 0.4 .. 3.1 | ficha 06 (ainda nao escala o desenho) |
| `carimbo` | `ligado` / `desligado` | reservada: o round 83 tirou o carimbo do layout |
| `perfil` | `economico` / `equilibrado` / `desempenho` | `profile.c` (`/dev/power`), ficha 09 |
| `ficha` | `01` .. `09` | estado da Mesa (08 = terminal, 09 = energia); o kernel so' guarda |

Gravar sem recompilar:

```
echo 'config som=ligado' > /data/ctl
echo 'config perfil=desempenho' > /data/ctl
echo 'config escala=1.5' > /data/ctl
echo 'config carimbo=ligado' > /data/ctl
echo 'config orientacao=paisagem' > /data/ctl
```

Se o arquivo for apagado (`rm /data/lib/ndb/local`), o proximo `config`
recria a arvore padrao (o mesmo `mkdefaults` do boot) e aplica a chave; se
o log estiver cheio, o `config` responde "somente leitura (log cheio:
echo compact > /data/ctl)".

As **aspas sao obrigatorias** no `sh` do Inferno: `=` sem quote e' erro de
sintaxe (`echo config som=ligado` -> `sh: parse error`).  `on`/`off`/`1`/`0`
sao aceitos e normalizados para `ligado`/`desligado`; `eco`/`bal`/`perf` e
`economico`/`equilibrado`/`desempenho` valem para o perfil.  Chave fora da
lista, valor fora da faixa ou comando sem `=` sao recusados com
`datafs ctl: ...` (a mensagem sai no `write(2)` de quem escreveu).

#### Por que a escrita da configuracao e' um registro unico

O log do `#P` e' append-only e o replay **so' aumenta** `length` de um
arquivo (`Logwrite`: `if(off+len > n->length) n->length = off+len`).  Um
`write` normal por cima com um texto mais curto deixaria o rabo antigo
valido e a Mesa leria *dois* `perfil=`.  Por isso `cfgset()` (ramfs.c)
grava o arquivo inteiro em **um** `Logwrite` no offset 0, completando o
que faltar com uma linha de `#` -- comentario para o attrdb
(`appl/lib/attrdb.b: '#' break Line`) e invisivel para quem le'.  O
registro tem soma propria: uma queda no meio do page program deixa a soma
errada e o replay descarta o registro inteiro, mantendo o valor anterior
(nao ha estado meio-gravado).  Medido no QEMU: um `config` = 8 pares
`w<123>W`/`p<123>P` (registro de ~427 B, 7-8 PPs de 64 B).

#### Escrita de arquivo que ja' existe: so' via `/data/ctl`

O `#P` **nao tem `truncate`** (nem `wstat`): `open(..., OTRUNC)` e'
ignorado e um `write` num arquivo que ja' existe so' sobrescreve os bytes
no offset, mantendo o `length` antigo.  Consequencia pratica: reescrever
`/data/lib/ndb/local` com um texto **mais curto** deixa o rabo do texto
velho valido, e o leitor pega o valor errado.  Foi o que o `mesa.b` do
round 83 fazia (`open(..., OWRITE|OTRUNC)` + 3 linhas de ~40 B por cima de
um attrdb de 363 B): o `som=desligado`/`perfil=equilibrado` do rabo
sobrescrevia o valor novo na leitura seguinte.  O contrato desta rodada
(decidido com o round 83) e':

> **O kernel e' o unico escritor de `/data/lib/ndb/local`.**  A Mesa e
> qualquer outro cliente grava com `echo 'config chave=valor' > /data/ctl`;
> ler e' `open`/`read` normal.

`cfgtext()` ainda descarta **repeticao da mesma chave** ao regravar (fica
so' a primeira ocorrencia, com o valor novo): isso cura sozinho um arquivo
que tenha sido estragado por um write direto antes do merge.  E' barato
(uma comparacao por linha) e evita "valor fantasma".

#### O bug que apareceu no caminho: `strtod` sem FPU

A primeira versao validava `escala` com `strtod()`.  O `charstod` do
libkern usa `double`, e este port **nao liga a FPU do S3**: a instrucao de
float levanta "coprocessor disabled", o handler nao trata e vira **double
exception** -- no QEMU:

```
*** fault: double exception depc=420144fc epc1=420597aa vaddr=31d63018
     ps=00040e1f ...
```

`addr2line` em `kernel.elf`: `epc1=0x420597aa` = `charstod+...`
(`libkern/charstod.c:28`) e `depc=0x420144fc` = `runproc` (`proc.c:207`).
A correcao foi trocar o `strtod` por um parser inteiro de `x.yy`
(`cfgnorm()`): nada de ponto flutuante no kernel.  **Regra para as
proximas rodadas: nenhum `float`/`double`/`strtod` no codigo do kernel.**

### 84.4 Validacao no QEMU

| o que | log | resultado |
|---|---|---|
| boot 1, `data` apagada | `out/qemu-data-final-1.log` | `datafs: /data pronto (6 nos, 363 bytes)`, `fw=1`, 12 pares, Mesa `frame 1 ok`, `epd: r#1 hi=95390b01 lo=5b107669` (= fixscreen) |
| `config som=ligado` + `perfil=economico` | `out/qemu-data-cfg-5.log` | `datafs: config som=ligado` / `perfil=economico`, 8 pares cada, `cat` mostra os valores novos |
| boot 2 do mesmo arquivo | `out/qemu-data-cfg-6.log` | `replay: 8 registros, 6 nos, 363 bytes`; `som=ligado`, `perfil=economico` |
| `echo salvo > /data/notas/n.txt` | `out/qemu-data-shell-1.log` | `cat` = `salvo`, `ls /data/notas` lista `n.txt`, 7 nos/338 bytes |
| boot 2 do arquivo com `n.txt` | `out/qemu-data-shell-2.log` | `replay: 8 registros, 7 nos, 338 bytes`; `cat` = `salvo` |
| valores invalidos | `out/qemu-data-cfg-err2.log` | `config som=xyz` / `escala=9` / `foo=1` / `config som`: `write error: datafs ctl: ...` |
| `config ficha=03` / `ficha=09` / `ficha=10` | `out/qemu-data-cfg-7.log`, `out/qemu-data-ficha9.log` | grava `03` e `09`; `10` recusado (`valor invalido`) -- o round 83 tem 9 fichas (08 terminal, 09 energia) |
| chave duplicada (write direto do round 83 simulado) | `out/qemu-data-cfg-7.log` | depois de um `write` direto que deixa `som=desligado` no rabo, um `config som=ligado` **descarta a repeticao** (o arquivo fica com um `som=` so') |
| `echo compact > /data/ctl` | `out/qemu-data-compact.log` | 496 setores apagados + a arvore reemitida: `compact: ok (0 KB, 0 registros, 6 nos)`, `som=ligado`/`ficha=03` continuam la |
| A/B sem a `data` (`partitions-nodata.csv`) | `out/qemu-data-nodata.log` | `flashwr: particao 'data' nao encontrada`, `fw=0`, **zero** marcadores de escrita, Mesa `frame 1 ok` |
| apagar o arquivo e regravar | `out/qemu-data-cfgrm.log` | `rm` + `config som=ligado`: `mkdefaults` recria a arvore, o arquivo volta com `som=ligado` |
| parser do attrdb (codigo do merge) | `out/qemu-data-cfgparse.log` | `/dis/cfgtest.dis` (fonte `out/cfgtest.b`, so' de teste): `cfgtest: som=[ligado] orientacao=[retrato] escala=[1.5] carimbo=[desligado] perfil=[economico] ficha=[03]` |
| append depois do boot (fix §84.11) | `out/qemu-final2-2.log` | `append em 0x0+748` (antes pulava para `0x1000+0` a cada boot) |
| 10 `config` seguidos (enche o setor) | `out/qemu-fix-fill.log` | 0 erases no caminho quente; a virada de setor faz so' a leitura de conferencia (`rR`); `compact` depois: 494 `e<1234>E` e `compact: ok` |
| `mesa.dis` com a gravacao assincrona | `out/qemu-final2-async.log` | `epd: r#1 ... total=1252367us` -> `mesa: perfil desempenho` -> (3 s) `datafs: config perfil=desempenho`; no boot, **zero** escritas |
| `ckimage.py` | `mkflash` | 5 segmentos, `entry 0x40378004`, checksum `0x84`, FS 174 qids / 151 arquivos / 575.689 B, soma `0x72e980c3` |

O frame do primeiro refresh e' **identico ao do fixscreen** (`lev=41232/
41208/0/301560`, `hi=95390b01 lo=5b107669`): o kernel desta rodada nao
mexeu no desenho.  (A imagem de entrega usa o `mesa.dis` do fixscreen; ver
§84.6.)

### 84.5 A Mesa lendo e gravando o attrdb

> **Estado: no ar (com o fix do silicio do §84.11).**  O patch
> `out/apply-mesa84.py` foi aplicado no `mesa.b` **final** do round 83
> (`e3d4789a`, 138.034 B, 18:55); o `mesa.dis` recompilado
> (`f9ca7081`, 69.396 B) esta' na `out/flash-final2.bin`.  O dry-run
> anterior (snapshot de 18:53) serviu de ensaio; os numeros abaixo sao do
> build final.

O que o patch faz (`out/apply-mesa84.py`, trechos em
`out/mesa-84-snippets.b`):

1. `stateread()` le' o attrdb **inteiro** (o `readfile()` do resto da Mesa
   para no primeiro `\n`, e a primeira linha do arquivo e' comentario) e
   aplica no boot: `som` -> `kernelsetsound()` (so' se diferente do global
   atual), `perfil` -> `/dev/power` (via um `cfgapplyprofile()` quieto --
   o `setprofile()` imprime e chama `statewrite`), `ficha` -> `st.ws`
   antes do primeiro frame, `orientacao`/`escala`/`carimbo` -> `State`;
2. `statewrite()` **so' marca** (`cfgch`) e um kproc (`cfgproc`) grava
   **3 s depois**, com a tela ja' atualizada: `stateflush()` compara e
   manda so' a chave que mudou para o `/data/ctl` (`config chave=valor`),
   nunca por `write` direto (o `#P` nao tem truncate -- §84.3).  **Nada
   de flash no caminho da pintura** (§84.11).  `ficha` **nao** e' mais
   gravada: trocar de ficha e' navegacao, nao configuracao (a leitura
   continua); o comando `sound` do `/mnt/mesa/ctl` tambem marca;
3. a linha `mesa: init ...` ganhou `cfg=orientacao/escala/carimbo/perfil`
   (sem print extra: cada `sys->print` custa ~160-325 ms no silicio);
4. a ficha 06 mostra `orientação ... · escala ...` no rodape (no lugar do
   texto fixo "energia: pestana 09..." -- as duas coisas cabem na linha).

Nota sobre `ficha`: o valor salvo vai para `st.ws` (a ficha *selecionada*),
como no round 83; a Mesa continua abrindo na mesa (`view=ViewMesa`), entao
o efeito no boot e' o campo `ficha=N` da linha de init e o
`/mnt/mesa/status`.  Abrir direto na ficha salva mudaria o primeiro frame
(e o `epd: r#1`) e fica como decisao de UX para outra rodada.

O dry-run usou o fonte do round 83 (que tinha seus proprios
`stateread`/`statewrite`) e achou **tres furos** que o merge corrige:

| furo no round 83 | consequencia | correcao |
|---|---|---|
| `stateread` usava `readfile()`, que devolve so' a 1a linha | a 1a linha e' o comentario -> nenhuma chave lida | `cfgreadall()` le' o arquivo inteiro |
| `stateread` so' preenchia o *display* (`st.sound`, `st.prof`) | `perfil` nao ia para `/dev/power` e `openws(5)` relia o som do kernel (0), apagando o valor | aplicar de verdade (som/perfil/ficha) |
| `statewrite` com `OWRITE\|OTRUNC` + 3 linhas por cima | `OTRUNC` nao trunca no `#P`; o rabo velho vencia na releitura | `config` por chave via ctl |

Validacao do dry-run (QEMU, `out/qemu-mesa84-*.log`; imagem de teste =
kernel round 84 + `mesa.dis` patchado + particao `data` pre-povoada):

| o que | resultado |
|---|---|
| compila | `hostbuild/limbo`: 69.328 B, sem erro |
| 1o frame x `mesa.b` do round 83 sem o patch | **identico**: `hi=bc681539 lo=128d4981`, `lev=41048/41208/0/301744` |
| boot com `/data` default | `mesa: init ... cfg=retrato/1.0/desligado/equilibrado` |
| boot com `som=ligado perfil=economico ficha=03 orientacao=paisagem escala=1.5 carimbo=ligado` | `replay: 14 registros, 7 nos, 380 bytes`; `mesa: init ... som=ligado ... subs=2 ... cfg=paisagem/1.5/ligado/economico`; log `mesa: som ligado (global do kernel)`; **beat a cada 10 s** (4 em ~50 s; sem o perfil eram 8 em ~45 s) = perfil aplicado no kernel |
| `statewrite` de verdade (hook so' na build de teste: `docmd("profile desempenho")`) | `mesa: perfil desempenho ...` + `datafs: config perfil=desempenho` (8 pares); 2o boot: `replay: 15 registros`, `cfg=.../desempenho`, 18 beats em 40 s (2 s) |
| snapshot de 18:55 (ja' com o formato `ficha=%d pend=%d`), `out/qemu-mesa-final-cfg.log` | `replay: 14 registros`, `som=ligado ... ficha=2 pend=0 cfg=paisagem/1.5/ligado/economico`, `mesa: som ligado`, 4 beats em 50 s (10 s); frame `hi=bc681539 lo=128d4981` (identico ao round 83 sem o patch) |
| **build final** (`mesa.b` final + kernel round 84 + 5 particoes), `out/qemu-final-1/2.log` e `out/qemu-final-cfg*.log` | default: `replay: 6`, `cfg=retrato/1.0/desligado/equilibrado`; pre-povoado: `replay: 14`, `som=ligado ... ficha=2 ... cfg=paisagem/1.5/ligado/economico`, `mesa: som ligado`, 4 beats/50 s; frame `hi=bc681539 lo=128d4981` nos 4 boots |

Chave ausente ou `/data` fora = vale o default do YAML/kernel: a Mesa
nunca depende do arquivo para subir (o `cfgok` fica 0 e o `cfgline` sai
`-`).

### 84.6 As imagens desta rodada

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-final4.bin` (**gravável**, RDSR por registrador, §84.11.1) | 16.777.216 | `bfb0821805321cb290cd362a87cdf6729f08b85165132f66e04b9efcafb855a1` |
| `out/flash-final3.bin` (**fallback usavel**, `data` somente-leitura, §84.12) | 16.777.216 | `e03768bc40ed9ae2a8ffc4c4ab33876ad192f76d8e8141199a7031252f74a9ae` |
| `out/flash-diag-wip.bin` (**diagnostico** do poll, §84.11) | 16.777.216 | `a17eb1dfd00efc30fd91feea036f23f5c14c90e488c0e4119f5c49622c25ad0c` |
| `out/flash-final2.bin` (gravavel; **trava no poll** -- nao usar) | 16.777.216 | `b94c52aa2a956d515476c9a27aaa751593cefa8bf3f1f4070c7f0c56abb34d61` |
| `inferno-os/os/esp32s3/kernel.bin` (final4, 760.112 B) | 760.112 | `20575f0d84b68b56e3ca0cac1c5ca896bf4d388442ca362f9890c8c51568c268` |
| `inferno-os/os/esp32s3/rootfs.img` | 594.336 | `fef8df71762d5537e691d71cc9763327f2aa7fa6a894175ff38a565a1f07bc31` |
| `rootimg/dis/mesa.dis` | 69.396 | `f9ca708130b34ae0f12ee99e52ec1fbe3b5274de8d94d5179716d193e2305791` |
| `out/mesa.b.r84base` (fonte do round 83) | 138.034 | `e3d4789ad9342579c3f9635561626d7c144a2c35c616b7bf8437869d6f777f9a` |
| `out/mesa.b.r84` (fonte com o patch) | 142.740 | `57de25f359df47f00744635b389f89a04abc7734fe2128b6dc1b886234e0d9b6` |

O arquivo tem o mesmo nome nos dois workspaces (`out/flash-final2.bin`);
o `out/flash-final.bin` do repo principal e' a imagem do §81 (sha
`1dcd6662`) e nao foi tocada.

**entry `0x40378004`**, `checksum 0xd0`, 5 segmentos, 5 particoes (com
`data` em `0xE10000`).  O `.imgconf` e' `/dis/mesa.dis||||||||||1|||1|1|1||||||1|||||`
(EPDPARTIAL=1, CPUMHZ=1, BEAT=1, LATEINIT=1, WIFI=1).  O `rootfs.img`
agora tem 174 qids / 151 arquivos / 593.179 B de dados (soma `0x72e71cb2`)
-- cresceu em relacao ao fixscreen (`6640100a`) porque o `mesa.dis` do
round 83 + a leitura do attrdb sao maiores; a `data` continua fora da
janela da MMU.

### 84.7 O que esperar no Sticky

**Gravar `out/flash-final4.bin` em 0x0 (16 MB, dio) e capturar ~120 s
(primeiro boot):**

```
flashwr: particao 'data' em 0xe10000 (1984 KB, 496 setores de 4 KB)
flashwr: JEDEC id ef4019 status 0x00
boot: apos flashwr (int=0 ok=1)
datafs: replay: 0 registros, 1 nos, 0 bytes de dados; append em 0x0+0
datafs: defaults...
w<1234>Wp<1234>P ... (12 pares; `4` = WIP baixou)
datafs: /data pronto (6 nos, 363 bytes)
boot: apos datafs
fs: /tmp=8 /data=9 int=1 fw=1
...
mesa: init ... | ficha=0 pend=0 cfg=retrato/1.0/desligado/equilibrado
epd: r#1 hi=bc681539 lo=128d4981        <- identico ao round 83 sem o patch
```

**Segundo boot (desligar/ligar, ~60 s):**

```
datafs: replay: 6 registros, 6 nos, 363 bytes de dados; append em 0x0+748
datafs: /data pronto (6 nos, 363 bytes)
mesa: init ... cfg=retrato/1.0/desligado/equilibrado
```

O `append em 0x0+748` (e nao `0x1000+0`) e' o fix do §84.11: o log continua
no mesmo setor.

**Teste do toque (o que travava):** tocar na pestana 08 (ficha 08) e
observar a ordem:

```
mesa: ficha 08 terminal
<epd: r#2 ... total=...>          <- o refresh SAI PRIMEIRO (tela pinta)
(3 s depois) w<1234>Wp<1234>P...  <- statewrite assincrono
datafs: config som=.../perfil=... <- so' se mudou; ficha nao e' gravada
```

Se a tela pintar e o log parar na escrita, **a tela ja' mostrou a ficha
nova** (era o objetivo); o marcador `5` em vez de `4` diz que o WIP nao
baixou no teto (~1-2 s) e o `w`/`p`/`e` sem `<` localiza o proximo ponto.
Desligar/ligar: `replay: N` e a linha `cfg=` com o estado.

**Teste de persistencia (ficha 08, terminal):**

```
; echo salvo > /data/notas/n.txt
; cat /data/notas/n.txt
salvo
```
desligar/ligar e repetir o `cat`: continua `salvo` (o boot mostra
`replay: 8 registros, 7 nos, 369 bytes`).

**Teste de configuracao (ficha 08, terminal):**

```
; echo 'config som=ligado' > /data/ctl
; echo 'config perfil=desempenho' > /data/ctl
; cat /data/lib/ndb/local
```
o log mostra `datafs: config som=ligado` e `... perfil=desempenho`
(8 pares `w<1234>W`/`p<1234>P` cada).  Desligar/ligar: `replay: 8
registros` e a linha de init tem que mostrar `som=ligado ... cfg=.../
desempenho` -- e o beat passa a 2 s (desempenho), prova de que o perfil
foi aplicado no kernel.

**Valores invalidos** (tem que responder erro, sem gravar):
`echo 'config som=xyz' > /data/ctl`, `echo 'config escala=9' > /data/ctl`,
`echo 'config ficha=10' > /data/ctl`.

**Log cheio:** `echo compact > /data/ctl` (~25 s no silicio; 496 setores,
agora com o poll de WIP em cada erase -- o log mostra `e<1234>E`).

### 84.8 Cuidados

- **So' a `data`**: todo comando de escrita/erase e' conferido contra
  `flashwrbase`/`flashwrlen`; `rootfs` e `factory` nao tem caminho de
  escrita (o `flashwr.c` recusa `off+n` fora da particao).  Nunca apontar
  a tabela de particoes para offsets diferentes sem revisar isso.
- **Wear e erase**: a `data` tem 496 setores de 4 KB; cada `config`
  escreve um registro de ~430 B e cada arquivo gravado idem.  ~9
  registros por setor; com 496 setores da' ~4.000 gravacoes antes de
  encher.  **Nao ha erase no caminho quente** (§84.11): setor novo so'
  entra se estiver apagado, senao o FS fica somente-leitura e pede
  `compact`.  `echo compact > /data/ctl` apaga os 496 setores e reemite a
  arvore viva (~25 s no silicio).
- **`orientacao`, `escala` e `carimbo` ainda nao mudam o desenho**: nao
  ha motor de rotacao/escala na Mesa e o round 83 tirou o carimbo do
  layout.  As chaves existem, persistem e aparecem na ficha 06; ligar o
  comportamento e' trabalho da Mesa (proxima rodada).
- **Sem truncate**: o `#P` nao tem `wstat`/truncate; quem reescreve um
  arquivo menor tem que completar com `#` (foi o que `cfgset` fez).  Um
  `write` comum no meio de um arquivo continua valendo (o replay aplica
  por offset).
- **A `data` nao esta' na janela da MMU**: leitura por comando (0x03),
  escrita por PP/SE.  O cache nao ve' a `data`; depois de um PP o valor
  novo so' aparece na proxima leitura por comando (nao ha linha velha de
  cache para invalidar).
- **`FLASHSAFE=0`** volta ao caminho antigo so' para comparar;
  `FLASHWRTEST=1` roda o autoteste (erase + PP + leitura) no boot -- nao
  vai na entrega.
- **Gravacao nunca na pintura**: `statewrite` so' marca; o kproc grava
  3 s depois (depois do refresh).  Se a escrita falhar (log cheio, sem
  `/data`), a UI segue: o erro sai no console e a tela nao espera.
- **`ficha` nao e' persistida**: so' `som` e `perfil` mudam por acao do
  usuario; `orientacao`/`escala`/`carimbo` so' se um dia houver UI.

### 84.9 Como reconstruir

```
# (1) fonte final do round 83 -> patch do round 84 -> mesa.dis
cp /Users/anderson/repos/esp32/inferno-os/appl/mesa/mesa.b out/mesa.b.r84base
python3 out/apply-mesa84.py out/mesa.b.r84base out/mesa.b.r84
cd inferno-os && ../hostbuild/limbo -I module \
    -o ../rootimg/dis/mesa.dis ../out/mesa.b.r84
# (2) tabelas + imagem do FS:
cd os/esp32s3 && make rootfs
# (3) kernel (as mesmas flags da imagem de uso):
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
# (4) imagem de flash (5 particoes, com a `data`):
cd ../../.. && ./scripts/mkflash.sh \
   inferno-os/os/esp32s3/kernel.bin out/flash-final.bin \
   inferno-os/os/esp32s3/rootfs.img
```

Para o A/B sem a `data` (a imagem do §81/§82):
`CSV=$PWD/partitions-nodata.csv ./scripts/mkflash.sh ... out/flash-final-nodata.bin ...`.

Conferencia no QEMU (o `runqemu` grava no arquivo: rodar duas vezes no
mesmo arquivo para ver o replay):

```
cp out/flash-final.bin /tmp/final.bin
./scripts/runqemu.sh /tmp/final.bin 50 | tee out/qemu-final-1.log
./scripts/runqemu.sh /tmp/final.bin 40 | tee out/qemu-final-2.log
grep -a 'flashwr\|datafs\|fw=\|cfg=' out/qemu-final-*.log
```

Teste com o `/data` pre-povoado (sem a Mesa): gerar uma imagem com
`INITMOD=/dis/sh.dis`, rodar o shell, escrever
`config som=ligado`/`perfil=economico`/`ficha=03`/`orientacao=paisagem`/
`escala=1.5`/`carimbo=ligado` e `echo salvo > /data/notas/n.txt`; depois
copiar a regiao `0xE10000..0x1000000` dessa imagem por cima da
`flash-final.bin` e bootar: `replay: 14 registros` e a linha de init
`cfg=paisagem/1.5/ligado/economico` com `som=ligado` e `ficha=2`.

O parser do attrdb (mesmo codigo do patch) tem um teste proprio:
compilar `out/cfgtest.b` com `hostbuild/limbo`, colocar o `.dis` no
rootimg (so' para o teste) e rodar `/dis/cfgtest.dis` no shell; ele
imprime as 6 chaves lidas do arquivo real.

### 84.10 O que fica aberto

- **Confirmar o WIP no silicio**: o poll do §84.11 e' a hipotese (a ROM
  voltava antes do fim do PP/SE); o teste e' o toque + o `compact`.  Se
  ainda travar, o marcador (`5` ou nenhum `4`) diz onde.
- **`orientacao`/`escala`/`carimbo` sem efeito de desenho**: nao ha motor
  de rotacao/escala e o round 83 tirou o carimbo do layout; as chaves
  persistem, aparecem na ficha 06 (rodape) e na linha de init.
- **Abrir na ficha salva**: `ficha=N` so' seleciona a ficha (a Mesa abre
  na mesa); abrir direto mudaria o primeiro frame -- decisao de UX.
- **Wear**: ~4.000 gravacoes por `data` antes de precisar de `compact`;
  cada `config` = 8 pares WREN/PP, cada compact = 496 `e<1234>E`.
- **`/data` fora**: a Mesa sobe com `cfg=-`, sem escrita e sem erro no
  caminho da pintura (testado no A/B `partitions-nodata.csv`).

### 84.11 O travamento do primeiro `statewrite` no silicio (WIP e ordem)

O primeiro toque na ficha 08 travou o aparelho **dois boots seguidos**:

```
boot 2:  mesa: ficha 02 log
         rRw<123>Wp<123>P ... 7 pares ...  P   <- ultimo PP imprimiu
         <nada mais>                            (nem `datafs: config`)
boot 3:  datafs: replay: 6 registros ... append em 0x1000+0
         rRw<123>We<123>E                        <- WREN + SE, e travou
```

Tres coisas erradas, cada uma com o seu fix:

**(a) A ROM volta antes de o chip terminar (WIP).**  `P`/`E` sao
impressos *depois* de `flashwr_safe` e do `splx`; o comando foi aceito,
mas o page program/erase ainda nao tinha acabado (`is_write_erase=1` da
ROM nao esperou o suficiente).  Ao resumir os caches e voltar para o
IROM, a primeira busca de instrucao na flash com o chip ocupado **nao
completa** -- e' o travamento silencioso (sem panic, sem trap).
Correcao: `flashwr_safe` (l.s) agora faz **poll de RDSR** em `.iram.flash`
depois de PP/SE/WREN, ainda com os caches suspensos e usando a `safestack`
de DRAM:

- args do RDSR (cmd 0x05) e o status moram em `.iram.flash`; o status e'
  uma **palavra** (`0xffffffff` + 12 B de folga), nao um byte colado na
  prologue: se a ROM escrever 4 B no miso, nao corrompe codigo;
- teto de 400.000 voltas (~1-2 s), que cobre o SE (50-400 ms); o
  `movi a13, 400000` **nao** era o bug (o objdump mostra o valor do
  literal entre parenteses -- `(61a80)` = 400000, nao um endereco);
- marcadores novos: **`6` = indo para o RDSR do poll**, **`4` = WIP
  baixou**, **`5` = estourou o teto**; a sequencia virou `<12364>` e `>`
  (caches resumidos).

O `flash-diag-wip.bin` respondeu: no silicio, **`rRw<1236` e para** --
o marcador `6` saiu e a chamada de RDSR da ROM nunca voltou.  Ou seja, a
**segunda** chamada a ROM com o cache suspenso trava (a primeira, o
comando em si, passa; a leitura de status seguinte nao).  A solucao e'
nao chamar a ROM no poll: **RDSR pelo motor de comando do SPI_MEM**,
tudo em IRAM.

### 84.11.1 O poll definitivo: RDSR por registrador (sem ROM)

`flashwr_safe` agora, depois do comando (WREN/PP/SE), ainda com os
caches suspensos:

1. salva `SPI_MEM_CTRL` e zera (fase de CMD/ADDR/DIN em 1 linha);
2. monta o comando de usuario: `USER` = `USR_COMMAND|USR_MISO`,
   `USER2` = `0x05 | (7<<28)` (RDSR de 8 bits), `MISO_DLEN` = 7,
   `MISC.CS0_DIS = 0`, `W0 = 0`;
3. `CMD |= USR` (bit 18) e espera o bit baixar (timeout curto);
4. le' `W0`: o bit 0 de **qualquer** um dos 4 bytes diz "ocupado"
   (W0 foi zerado antes; ler so' o byte baixo poderia dar 0 e resumir o
   cache com o chip ainda programando);
5. WIP=1: respira ~100 ciclos e repete, ate' ~393.000 RDSR (cobre
   SE 50-400 ms); WIP=0: `4`; teto: `5`;
6. restaura `SPI_MEM_CTRL`.

Nada de ROM no laco.  Marcadores: `<123` + `6` (indo para o RDSR) +
`4`/`5` + `>`.

Validacao QEMU (`out/qemu-final4-*.log`, `out/qemu-final4-sh.log`):
defaults 12 pares `w<12364>W`/`p<12364>P`, `/data pronto`; segundo boot
`replay: 6 ... append em 0x0+748`; `config som=ligado` + nota `salvo`;
**`compact` com 496 `e<12364>E`** e `compact: ok (0 KB, 0 registros,
7 nos)`, `som=ligado`/`salvo` preservados; pre-povoado: `replay: 14`,
`cfg=paisagem/1.5/ligado/economico`, `mesa: som ligado`, 4 beats/50 s,
frame `bc681539/128d4981`, 0 escritas no boot.

Ainda **nao confirmado no silicio** (e' o teste da `flash-final4.bin`);
se o status nao vier no byte esperado, o `5` aparece no primeiro boot.

**(b) O append pulava de setor a cada boot.**  O `logreplay` avancava
`sect` para o primeiro setor vazio e usava *esse* `sect`/`used` para
decidir o append.  Resultado: depois dos 6 registros do `defaults`
(748 bytes no setor 0), o append ia para `0x1000+0`, e todo boot testava
um "setor novo" -- foi por isso que o 3o boot chegou no caminho do erase.
Correcao: guardar o **ultimo setor com registros** (`endsect`/`endused`)
e continuar nele se o rabo estiver apagado.  Agora o segundo boot imprime
`append em 0x0+748`.

**(c) O erase no caminho quente.**  O `logappend` apagava o setor novo se
a leitura de 4 bytes nao fosse `0xFF` -- e o erase e' justamente a
operacao mais longa/arriscada.  Com a `data` de 496 setores nao ha razao
para apagar durante o uso: o setor novo so' e' usado se ja' estiver
apagado; senao o FS fica somente-leitura e pede `compact` (explicito).
`flashwrerase` ficou so' no `compact` e no autoteste.

**(d) A escrita estava no caminho da pintura.**  O `statewrite` rodava
dentro do `handleptr`/`openws`, *antes* do commit/refresh: com o erase de
50-400 ms, o toque nunca chegava a pintar.  Agora:

- `statewrite()` so' sinaliza um canal (1 pedido pendente);
- `cfgproc` (kproc novo) espera **3 s** e chama `stateflush()`, que
  compara e manda so' a chave que mudou para `/data/ctl`;
- `ficha` **nao** e' mais persistida (navegacao != configuracao); so'
  `som`/`perfil` mudam por acao deliberada;
- se a escrita falhar, a UI ja' pintou e segue.

Validacao no QEMU (o silicio e' o juiz do WIP):

| o que | resultado (`out/qemu-final2-*.log`, `out/qemu-fix-*.log`) |
|---|---|
| 1o boot | `w<1234>Wp<1234>P` (12 pares), `/data pronto (6 nos, 363 bytes)`, frame `bc681539/128d4981` |
| 2o boot | `replay: 6 registros ... append em 0x0+748` |
| 10 `config` seguidos | 0 erases; na virada de setor so' o `rR` de conferencia; `compact` = 494 `e<1234>E` + `compact: ok` |
| ordem no toque (build de teste com hook) | `epd: r#1 ... total=1252367us` -> `mesa: perfil desempenho` -> (3 s) `datafs: config perfil=desempenho`; **zero** escritas no boot |
| A/B sem `data` | `cfg=-`, zero escritas, frame identico |

Se o silicio ainda travar, o ponto e' o poll: `5` significa que o RDSR
nunca viu o WIP baixar; `<123` sem `4`/`5` significa que o travamento e'
no proprio `Cache_Resume` (outra causa, nao a WIP).

### 84.12 A imagem usavel: `data` somente-leitura (`DATARO=1`)

Enquanto a escrita segura do PP/SE nao esta' confirmada, a imagem de uso
**nao escreve na flash**:

- o conteudo padrao da `data` (6 nos, 363 B) vai **pre-gravado** na
  propria imagem (o `mkflash.sh` escreve a regiao toda; o `data-default`
  foi gerado rodando uma imagem gravavel uma vez no QEMU e copiando
  `0xE10000..0x1000000`);
- `make image ... DATARO=1` faz o `datafs` entrar em `readonly` depois do
  replay, com `datafs: /data SOMENTE LEITURA (imagem sem escrita)`;
- nenhum comando de escrita/erase da SPI1 e' emitido: nem no boot
  (`mkdefaults` acha tudo), nem no toque (a Mesa nao persiste `ficha`),
  nem em `config`/`compact` -- estes respondem
  `somente leitura (imagem sem escrita)` / `a particao esta'
  somente-leitura nesta imagem`, e a UI continua;
- `DATARO` entra no `IMGCONF` e o `ramfs.o` depende dele (sem isso um
  `DATARO=0` depois de `DATARO=1` reusaria o objeto errado).

QEMU (`out/qemu-final3-ro.log`, `-rosh.log`):
`replay: 6 ... append em 0x0+748`, `cat /data/lib/ndb/local` com o
attrdb padrao, Mesa `cfg=retrato/1.0/desligado/equilibrado`, frame
`bc681539/128d4981`, **zero** marcadores de escrita; `echo x >
/data/notas/x` -> `cannot open ... somente leitura`; `compact` recusado.

O que se perde: salvar notas/config entre boots.  O que se ganha: uma
imagem que **nao trava** e mostra o sistema (Mesa, terminal, /tmp,
sensores, e-ink) com `/data` legivel.  A `flash-final2`/`final4`
gravavel continua sendo o alvo; esta e' a rede de seguranca.
## 85. Round 85 (UX/dados): o relogio de parede, a energia no icone, o dado real e o fantasma do texto

Feedback do usuario no silicio, na ordem de prioridade dele:

1. **"nao esta tao rapido ainda quanto eu gostaria"** -- medir o toque;
2. **ghosting ao digitar** -- "digitando um comando no teclado virtual a
   tela comecou a se esvaecer... depois deu um refresh diferente e o
   contraste melhorou";
3. **"falta do relogio"** -- a regua mostrando `00:00`;
4. **"acho que ainda temos dados mockados"** -- ficha 01/03/06/09;
5. **"falta do gauge de bateria"** -- o nivel do icone;
6. **"a pagina de bateria nao precisa ter um numero reservado so' pra
   ele... ao inves do 09, um simbolo de bateria"**;
7. e um **BUG**: "tocar no simbolo de arvore (a palmeira) na regua
   TRAVA o aparelho" -- na verdade **nao travava**: "demorou tipo uns 4
   minutos para ir para a aba 06".

O que este round NAO fez: mexer em terminal, `/tmp`, `/data`
(persistencia), config, latch, touch, e-ink ou no shim de WiFi.

### 85.1 O toque da arvore: o destino era "nada"

`hittarget()` tratava o quadrado preto da regua (32x32, a arvore) como
`TgtNone`: o down marcava, o up nao tinha acao, **nenhum refresh** e
nenhum print.  Para quem toca, "nada acontece" e' indistinguivel de
"travou" -- e o relato de 4 minutos veio junto de um toque que nao deu
resposta nenhuma.

Agora a arvore e' um alvo de verdade (`TgtTree`):

| view | acao |
|---|---|
| ficha aberta | `closeficha()` -- volta para a mesa (a arvore e' o "inicio") |
| mesa | nada a pintar (sem compose, sem refresh) |
| qualquer ficha de texto | 1 compose + 1 parcial, como o `‹ mesa` |

A regra que fica: **todo toque tem destino definido e nunca bloqueia o
laco de eventos** (o handler so' muda estado; quem pinta e' o `redraw`).

O "4 minutos" nao se reproduziu no QEMU e o codigo do caminho nao tem
espera: o que dava para fazer sem o silicio foi (a) dar destino ao
toque, (b) **tirar as leituras de /dev do laco de UI** (§85.3) e
(c) instrumentar o toque inteiro numa linha (§85.4) para o proximo
relato dizer qual etapa come o tempo.

### 85.2 O relogio: hora de parede do PCF8563

O `00:00` da regua nao era bug de desenho: o `/dev/time` do kernel
comecava em zero (uptime).  Duas metades:

**Kernel** (`rtc.c`/`devcons.c`): `rtcsetclock()` le' o PCF8563 no
`sensorsinit()` e chama `settod(epoch)` -- um `settod()` novo em
`devcons.c` poe a base do `/dev/time`.  Hora invalida (`VL`) ou chip
ausente **nao** ajustam nada (o `/dev/time` fica no uptime e o log diz
`rtc: hora invalida (VL=1)`).  Ordem no boot:

```
rtc: PCF8563 0x51, 2026-11-29 21:07:03
rtc: relogio do kernel = 2026-11-29 21:07:03 (1796089623 s)
```

**Mesa** (`nowepoch`/`clocktick`/`datesecstr`): le' o `/dev/time` e
mostra `HH:MM`; **abaixo de 2020** devolve `--:--` (nao inventa hora a
partir do uptime).  O minuto vira em `EvClock` -> `redrawclock()`: um
parcial da faixa `x 296..396`, que agora inclui o **nivel da bateria**
(o separador e o contorno do icone sao redesenhados nessa faixa).  Com a
ficha 01 aberta o mesmo commit pinta o corpo dela (a hora grande) -- um
refresh por minuto, nao dois.

A **data** dos paineis sai do mesmo epoch (`dateof`/`datesecstr`,
civil-from-days), nao de um segundo barramento; a ficha 01 usa a data do
epoch quando ha' hora valida e cai no `/dev/rtc` quando nao ha'.

### 85.3 O dado real sai do mockup (e das maos do laco de UI)

**Quem le' e' o `contentproc`.**  Antes o laco de eventos -- o mesmo que
compoe e commita -- abria `/dev/th`, `/dev/rtc`, `/dev/battery`,
`/dev/power` e `/data/notas`.  Cada open/read e' um syscall que bloqueia
no Dis; um I2C pode esperar ate' 60 ms por transacao.  Agora o
`contentproc` le' e manda **um `ref Dados`** por lote (10 s com a mesa ou
a ficha 01/09 na tela; 30 s sempre), e o laco so' copia para o `State` e
arma a repintura.  `openws(09)` pede o lote por canal (`wakech`) e **nao
faz I2C no toque**.

**Nada de numero fixo.**  O YAML continua dono da *forma*; o valor e' do
runtime (`livesrc`):

| painel | antes (YAML) | agora (runtime) |
|---|---|---|
| 01 ambiente | `14:32 / qua, 28 nov` · `23,4 °C / 48 %UR · ha 2 h` | SHT40 (`/dev/th`) + data do epoch + uptime |
| 02 log | `epd: wave 1219 ms;...` | as 3 ultimas linhas do anel do `/dev/log` |
| 03 anotacoes | `✓ comprar cafe / 3 notas` | a ultima nota de `/data/notas` + a contagem |
| 06 sistema | `⚙ 78 % / dram 41 KB;psram 2,1 MB` | pool (`/dev/memory`) + uptime (`/dev/power`) |

As fichas acompanham: 01 mostra temperatura/umidade/uptime e a data
real; 03 lista as notas de `/data/notas` e **o retorno do teclado grava
uma nota nova** (`/data/notas/N`, create -- o `#P` nao tem truncate, ver
§84.3); 06 mostra o pool e o uptime; 09 ja' era real (BQ27220).

O painel 01 **nao** repete `HH:MM`: o relogio vivo e' o da regua, e o
painel muda quando o *dado* muda (dia, hora do uptime, temperatura).  A
assinatura do retrato (`mdsig`) inclui so' o que a tela mostra -- sem
isso, cada lote de 10 s viraria um refresh.

### 85.4 O toque medido (o silicio diz onde o tempo vai)

Uma linha por toque, nos **8 primeiros** e em **qualquer toque acima de
2 s** (cada `print` custa ~0,16-0,33 s no silicio; por isso nao entra em
todo toque):

```
mesa: toque tap #3 tgt=2 dedo=110 hit=0 handler=330 compose=260 commit=10 total=710ms
```

- `dedo`: down -> up (o tempo do dedo);
- `hit`: down -> `hittarget()`;
- `handler`: release -> comeco do compose (o `case` do alvo);
- `compose` / `commit`: as duas metades da pintura;
- `total`: down -> fim do commit (o que o usuario sente ate' o vidro
  comecar a mudar; o waveform e' o `epd: r#N ... total=` do kernel).

O `epd` continua imprimindo `epd: r#N ... part= total=` por refresh.  A
conta do toque = `total` (mesa) + `total` (epd) -- as duas metades no
mesmo log.

### 85.5 O fantasma do texto: duas corridas de parcial

O parcial mono (LUT `0xFC`) deixa residuo.  Numa **troca de ficha** o
residuo se espalha e some no desenho novo; em **texto** (digitar, rolar)
ele se acumula na mesma faixa ate' o grey full de limpeza -- o
"esvaecer" do relato.  O `epd.c` passou a ter **duas corridas**:

| mudanca | corrida | teto |
|---|---|---|
| ate' 6.000 px (texto) | `nparttext` | **5** parciais (`EPDPARTTEXT`) |
| acima disso (ficha) | `npartrun` | 10 (`EPDPARTMAX`) |

O estouro forca o grey full (1,25 s, devolve o contraste) e sai no log:

```
epd: limpando o vidro (5 parciais de texto, nchg=412)
```

Um grey full por qualquer outro motivo tambem zera as duas corridas.
As duas constantes sao knobs do `Makefile` (`EPDPARTTEXT`,
`EPDPARTEXTPX`).

### 85.6 A ficha 09 sai da lombada (e o numero vira simbolo)

- `Ntab` 9 -> **8**: a lombada tem 8 pestanas de **38 px** (86 + 8*38 =
  390) e a 09 nao gasta numero.  `Nslot` = 9 e' o espaco de indices (a
  energia e' o 8, fora da lombada); os arrays por ficha usam `Nslot`.
- **Abrir**: o icone da bateria na regua (alvo de 40x32, em qualquer
  view) e' o unico caminho -- `hittarget` devolve `TgtBattery` e
  `openws(EnergyWs)`.
- **Aberta**: o quadrado da regua mostra o **simbolo de bateria**
  (contorno + nivel real, `batglyph`) no lugar do `09`; a lombada fica
  sem pestana acesa (a ficha nao e' do maco).
- O rodape da ficha 06 diz `energia: icone da regua` (nunca mais
  "pestana 09").

### 85.7 O `l.s` e o `ramfs.c` voltam ao estado do round 84 no silicio

A arvore de fontes desta rodada estava **atras** da `flash-final4.bin`
em dois pontos (o incidente de escrita do §84.11): o `l.s` nao tinha o
poll de RDSR e o `ramfs.c` ainda apagava setor no caminho quente.  Os
dois foram restaurados conforme o §84.11.1 e o §84.11(b)(c):

- **`flashwr_safe`**: depois do comando (PP/SE/WREN) e' o **motor de
  comando do SPI_MEM** que le' o RDSR, sem ROM: `CTRL=0`, `USER =
  USR_COMMAND|USR_MISO`, `USER2 = 0x05|(7<<28)`, `MISO_DLEN=7`,
  `MISC` com `CS0_DIS=0`; zera `W0`, liga `CMD.USR`, espera baixar, le'
  `W0` e testa o bit 0 dos 4 bytes; WIP=1 respira e repete (teto de
  400.000 RDSR).  Marcadores: `6` (indo), `4` (baixou), `5` (teto).
- **`logreplay`**: decide o append no **ultimo setor com registros**
  (`endsect`/`endused`), nao no primeiro setor vazio (era o `append em
  0x1000+0` de todo boot).
- **`logappend`**: **nao apaga** setor no caminho quente; setor novo tem
  que ja' estar apagado, senao o FS fica somente-leitura e pede
  `compact`.

QEMU: o primeiro boot escreve os defaults com `w<12364>Wp<12364>P` (o
`4` e' o poll novo) e o segundo continua no **mesmo setor**
(`append em 0x0+...`).

### 85.8 O que foi medido (QEMU) e o que o silicio vai dizer

O roteiro sintetico `MESATEST=11` (novo) exercita: mesa -> arvore
(no-op) -> energia pelo icone -> anotacoes (digita "oi" + retorno) ->
volta pela arvore.  `out/qemu-ux-t11*.log` / `out/qemu-ux-finaltest.log`:

| o que | linha do log | leitura |
|---|---|---|
| arvore na mesa | (nenhum `epd: r#` entre o tap e o proximo gesto) | **0 refresh** |
| energia pelo icone | `mesa: toque tap #1 tgt=11 ... total=280ms` + **1** `epd: r#` | 1 toque = 1 refresh |
| nota gravada | `mesa: nota gravada em /data/notas/1 (2 bytes)` + `kbd: nota gravada -> teclado off` | /data real |
| tecla no terminal | `epd: r#8 ... [8 36 312 68] ... part=1 nchg=345` | commit do CAMPO (304x32), 345 px |
| volta pela arvore | `mesa: toque tap #4 tgt=13 ... compose=10` | 1 parcial |
| mesa ociosa | `beat: ... ref=2(+0) ... draw=123 flush=2` por 80 s | **2 refreshes no boot e mais nenhum** |
| fantasma | `epd: limpando o vidro (5 parciais de texto, nchg=1289)` | limpeza a cada 5 de texto |

O `tapreport` (uma linha por toque, 8 primeiros + qualquer > 2 s) e' o
instrumento para o silicio.  Cada etapa tem um teto implicito de ~2 s:
`handler` e' o `case` do alvo (sem I/O desde o §85.3), `compose` e' o
Limbo do desenho e `commit` e' o `img.draw` (o RPC ao `/dev/draw`).  O
`epd: r#N ... total=` fecha a conta do vidro.  **O toque que o usuario
sente = `total` (mesa) + `total` (epd)**.

Parcelas conhecidas do silicio (round 82/83): compose ~1,5 s, commit
~0,34 s, silencio 0,15 s e o refresh (parcial ~0,3-0,9 s; grey full
~1,25 s).  O que este round corta dessa conta:

- **digitar** deixou de compor a ficha inteira: o campo do terminal
  (~5 draws + commit 304x32) e o campo da nota (~4 draws + 384x32)
  substituem o compose do palco (~30 draws + 400x184);
- **o toque na arvore** deixou de ser um "nada" sem resposta (0 refresh
  na mesa; 1 parcial na ficha);
- **abrir a energia** nao faz mais I2C no toque e nao pede um segundo
  refresh (o lote de 10 s ja' e' o dado de agora);
- **a mesa ociosa** parou de repintar a cada lote: com dado real, a
  assinatura (`mdsig`) so' muda quando o DADO muda (dia, hora do uptime,
  temperatura, notas, gauge) -- o pool em MB e o relogio ficaram fora
  dela.  Medido: `ref=2` em 80 s.

### 85.9 O que esperar no Sticky

1. **Relogio**: na regua, `HH:MM` de verdade (o kernel acerta pelo
   PCF8563 no boot).  Se o RTC estiver com hora invalida (`VL=1`) ou
   ausente, a regua mostra `--:--` e o log diz
   `rtc: hora invalida (VL=1); kernel fica sem relogio de parede` --
   ajuste com `echo 2026-11-29 21:00:00 > /dev/rtc` (shell) e o proximo
   minuto ja' acerta a regua.
2. **Bateria**: o icone da regua mostra o nivel real e o mesmo nivel
   entra no simbolo quando a ficha energia esta' aberta.  Sem gauge
   (`bq=0` no log do `sensors:`), o icone fica vazio e a ficha diz "sem
   bateria" -- nao ha' numero inventado.
3. **Ficha energia**: so' pelo icone; sem pestana 09.  O quadrado da
   regua mostra o simbolo (nao o numero) e a lombada nao acende nenhuma
   pestana.
4. **Mesa**: paineis 01/02/03/06 com dado real; o 02 e' o retrato do
   ultimo repaint (o log ao vivo e' a ficha 02).  A mesa ociosa **nao**
   repinta sozinha.
5. **Anotacoes**: digitar + retorno grava em `/data/notas/N` e o teclado
   fecha mostrando a nota; a lista mostra a ultima nota e a contagem.
6. **Toque**: os 8 primeiros toques e qualquer toque > 2 s saem no
   console como
   `mesa: toque tap #N tgt=K dedo=X hit=Y handler=Z compose=W commit=V total=Ums`.
   E' a linha que fecha o diagnostico do "toque lento".
7. **Fantasma**: ao digitar, a cada 5 parciais de texto sai
   `epd: limpando o vidro (5 parciais de texto, nchg=N)` e o grey full
   devolve o contraste.  O numero e' knob (`EPDPARTTEXT`).
8. **/data**: `rtc:`/`sensors:` depois do `epd: r#1` (lateinit, como no
   round 84); o replay continua no MESMO setor (`append em 0x0+...`) e
   nao ha' erase no caminho quente.

### 85.10 As imagens desta rodada

| artefato | bytes | sha256 |
|---|---|---|
| `out/flash-ux.bin` (**gravar em 0x0**, 16 MB, dio) | 16.777.216 | `0296466976a12d2b5e5d42a49f2305cd483b74bc233c3cf5a73193de96ff73b6` |
| `inferno-os/os/esp32s3/kernel.bin` | 758.544 | `85ff235e0b18bbd667138df39056e80decc82232c58617e6ae4a3d964f5c87ce` |
| `inferno-os/os/esp32s3/rootfs.img` | 600.752 | `a79a325d98ecde3a2bb0bec93c434085db04e3f7bd181638fc91740e3c1c2422` |
| `rootimg/dis/mesa.dis` | 75.965 | `54a584c59b68bbf7e29d3cb823290d11d7f68222ceabebc6155e4df0a806fc2f` |
| `inferno-os/appl/mesa/mesa.b` (fonte r85) | 162.768 | `8259c24b4528ed574dda0d58d4233360a0b9c4f3d3f0be062719ba2fb8e6ec93` |

**entry `0x40378004`**, `checksum 0xb9`, 5 segmentos, `.imgconf` =
`/dis/mesa.dis||||||||||1|||1|1|1||||||1|||||` (EPDPARTIAL=1, CPUMHZ=1,
BEAT=1, LATEINIT=1, WIFI=1; **sem** MESATEST/BQTEST).  `ckimage.py`: OK
(entry, checksum, sha256 do segmento, `.iram.text` e `.irom` iguais ao
ELF).  FS: **174 qids / 151 arquivos / 599.664 B** de dados (imagem
600.752 B, soma `0x30e23d88`).  IRAM: 0x40378000..0x403784dc = **1.244 B
de 4 KB** (`.iram.text` ate' 0x4037828c = 652 B + `.iram.flash` ate'
0x403784dc = 592 B; o poll do WIP acrescentou ~160 B e o entry continua
em 0x40378004).

Validacao QEMU desta imagem (`out/qemu-ux-final.log`):

```
rRdatafs: replay: 0 registros, 1 nos, 0 bytes de dados; append em 0x0+0
datafs: defaults...  rRw<12364>Wp<12364>P ... datafs: /data pronto (6 nos, 332 bytes)
mesa: init t=350ms ... frame 1 ok (40 ms) | 128 runes, 0 ausentes
epd: r#1 hi=db0ca911 lo=c842e1d9
rtc: PCF8563 0x51 sem ACK (segue sem rtc)     <- QEMU nao tem o chip
sensors: rtc=0 th=0 imu=0 bq=0 buzzer=1
segundo boot: replay: 6 registros, 6 nos, 332 bytes; append em 0x0+716
beat: ... ref=2(+0) ... flush=2 ...            <- mesa ociosa nao repinta
```

Um **A/B de determinismo**: o mesmo `mesa.b` compilado a partir de
`appl/mesa/mesa.b` (em vez de `/tmp`) da' o **mesmo** `r#1
hi=db0ca911` -- o `.dis` muda so' no nome do fonte embutido no
rodape.  O roteiro de toques (`out/qemu-ux-tap.log`) e o do terminal
(`out/qemu-ux-term.log`) sao de imagens de sonda (MESATEST=11/10,
BQTEST=1); o codigo do Mesa e' o mesmo.

O **relogio de parede** foi validado no QEMU sem o PCF8563 com um knob
de sonda (nao vai na imagem de uso):

```
make image INITMOD=/dis/mesa.dis TODTEST=1796089675
```

`TODTEST` chama `settod()` no `sensorsinit()` (o mesmo caminho do RTC).
Resultado (`out/qemu-ux-clock2.log`): a regua mostra `01:48` e o painel
01 `ter, 1 dez` (o valor do teste caia em 2026-12-01 01:47:55 UTC -- a
conta e' do mesmo epoch), e o minuto vira com **um parcial so' da faixa**:

```
epd: r#2 ... part=1 nchg=130 [296 0 396 31]   <- primeira pintura do relogio
epd: r#4 ... part=1 nchg=26  [296 0 396 31]   <- a virada do minuto
```

Screenshot: `out/ux85-05-relogio.png` (Ctrl-P no QEMU).  Os paineis
vivos: `out/ux85-01-home.png` (mesa ociosa, `ref=2`), `out/ux85-02-energia.png`
(energia pelo icone, simbolo no lugar do numero), `out/ux85-03-anotacoes-nota.png`
(nota gravada em /data/notas), `out/ux85-04-mesa-volta.png` (volta pela
arvore).

### 85.11 Como reconstruir

O `inferno-os/appl/mesa/mesa.b` desta arvore **ja' e' o r85**.  O r84
de referencia esta' em `inferno-os/appl/mesa/mesa.b.r84` e o patch em
`out/apply-mesa85.py` (recusa rodar sobre um fonte que ja' tem o r85):

```
cd /Users/anderson/repos/esp32
# (0) r85 (o fonte da arvore ja' e'; para regerar do r84:)
python3 out/apply-mesa85.py inferno-os/appl/mesa/mesa.b.r84 /tmp/mesa.r85
# (1) mesa.dis a partir do fonte canonico:
cd inferno-os && ../hostbuild/limbo -I module -o ../rootimg/dis/mesa.dis appl/mesa/mesa.b
# (2) tabelas + imagem do FS -- SEMPRE antes do make image (o kernel
#     carrega as tabelas; inverter a ordem gera "does not exist"):
cd os/esp32s3 && make rootfs
# (3) kernel (as flags da imagem de uso):
make image INITMOD=/dis/mesa.dis EPDPARTIAL=1 WIFI=1 BEAT=1 LATEINIT=1 CPUMHZ=1
# (4) imagem de flash (16 MB):
cd ../../.. && ./scripts/mkflash.sh \
   inferno-os/os/esp32s3/kernel.bin out/flash-ux.bin inferno-os/os/esp32s3/rootfs.img
```

Para atualizar o aparelho **sem apagar o /data** (recomendado nesta
rodada -- so' o app e o FS mudam):

```
esptool --chip esp32s3 --port <porta> --baud 921600 write_flash \
    0x10000  inferno-os/os/esp32s3/kernel.bin \
    0x410000 inferno-os/os/esp32s3/rootfs.img
```

A imagem cheia (`out/flash-ux.bin`) grava em 0x0 e **zera a `data`**
(o `mkflash` preenche a particao com 0xFF: os defaults voltam no primeiro
boot).  Use-a para um estado limpo ou para o primeiro flash.

### 85.12 O que fica aberto

- **O "4 minutos" do toque da arvore**: nao se reproduziu no QEMU e o
  caminho nao tem espera.  O que este round faz: da' destino ao toque,
  tira I2C/FS do laco de UI e instrumenta.  **Pedir ao pai o log do
  silicio** depois de um toque lento: a linha `mesa: toque ...` +
  `epd: r#N ... total=` dizem qual etapa estoura.
- **Compose do palco (~1,5 s no silicio)**: a proxima reducao estrutural
  e' cachear o *chrome* de cada ficha (bandas/fios/bordas) como image,
  como foi feito com a regua/lombada no round 83 -- so' o texto muda.
  Nao entrou nesta rodada para nao arriscar o desenho sem medicao.
- **Waveform de parcial melhor**: o `0x22=0xFC` e' o LUT rapido do OTP.
  Um LUT proprio (0x32) com mais pulsos de limpeza reduziria o fantasma
  sem o grey full de 1,25 s, mas precisa dos valores do fornecedor --
  fora de escopo sem bancada.
- **`versao=round78` no attrdb default**: cosmetico (a Mesa nao le').

## 86. Round 74: Fase B do WiFi — o init passa, o start chega na PHY

A Fase A (§70) deixou o blob ligado, a vtable registrada e o
`esp_wifi_init_internal()` parando em `0x102`.  Esta rodada atravessa esse
ponto: **`esp_wifi_init_internal() -> 0` no QEMU**, com a ppTask criada, o
`esp_wifi_set_mode(STA) -> 0` e o `esp_wifi_start()` chegando ate' a
inicializacao da PHY.  Tambem entram a sequencia de energia/clock do
modem, a tabela `esp_phy_init_data_t` do IDF e o `register_chipv7_phy()`
— o primeiro pedaco que **so' o silicio pode validar** (o QEMU nao emula
os registradores analogicos e a calibracao espera para sempre).

O log de boot no QEMU (`WIFI=3 WIFIPHY=0`, a imagem validada):

```
wifi: shim do WiFi -- Fase A (vtable+link) + Fase B (init/start/scan)
[wifi] vtable: 120 slots, 480 B, versao 8, magic deadbeaf @+0x1dc ...
wifi: teste versao errada -> 0x102 (ok)
wifi: teste magic errado -> 0x102 (ok)
wifi: wifi_osi_funcs_register -> 0 (ok)
wifi: wifi_get_init_state() -> 1 (ok (estado inicial do blob))
[wifi] chamando esp_wifi_init_internal (config 38 palavras)
[wifi] pp: pp rom version: e7ae62f
[wifi] net80211: net80211 rom version: e7ae62f
[wifi] task wifi: 6144 B, prio 23, core 0 (so' a criacao; o kproc nao roda)
[wifi] read_mac: efuse vazia, uso MAC local
[wifi] esp_wifi_init_internal -> 0x0
wifi: --- Fase B: set_mode/start/scan ---
wifi: esp_wifi_set_mode(STA) -> 0x0 (ok)
wifi: WIFIPHY=0 (sem PHY): start/scan pulados (esperado no QEMU)
wifi: slots chamados = 25: 8(1) 13(1) 14(1) 15(1) 18(1) 19(2) 21(12) 22(12)
      36(1) 39(1) 41(5) 42(2) 44(2) 55(2) 57(1) 59(12) 62(1) 63(1) 86(10)
      88(3) 89(1) 93(4) 94(1) 114(1) 115(1)
wifi: ultimo slot = 41 (_task_get_current_task)
```

E no silicio, com `WIFIPHY=1`, **o esperado** (nada disto foi observado
ainda; e' onde o QEMU para) e' que o mesmo boot siga para o
`esp_wifi_start`:

```
[wifi] phy: register_chipv7_phy(init_data, cal, FULL) ...      <- calibracao (~1 s)
[wifi] phy: register_chipv7_phy -> 0 (g_phyFuns ok)
wifi: esp_wifi_start -> 0x0 (ok)
[wifi] ... (_set_intr/_ints_on do MAC, ets_timer do scan) ...
wifi: esp_wifi_scan_start(nil, 0) -> 0x0 (ok)
wifi: scan_get_ap_num -> 0x0, N APs ...
```

### 86.1 Os cinco defeitos que seguravam o init em `0x102`

O `0x102` do §70.8 nao era um: eram cinco, e cada um so' aparecia depois
de consertar o anterior.  Todos foram achados no QEMU, com o log do
proprio blob como bussola.

**1. O magic do `wifi_init_config_t` estava errado no §70.8.**  O valor do
`esp_wifi.h` do IDF 5.5.6 e' **`0x1F2F3F4F`** (o §70.8 anotou
`0x2F3F4F5F`, e essa linha e' o *primeiro* `if` do
`wifi_menuconfig_init`).  A instrucao que denuncia:

```
wifi_menuconfig_init:  l32r a8, .Lmagic ; beq a14(=cfg[37]), a8 -> ok
```

com o literal `4f 3f 2f 1f` no `.text` do `ieee80211_ioctl.o`.  Ou seja:
o `0x102` da Fase A nunca foi o `size`/`version` de crypto — era o magic,
e o comentario do §70.8 mandou procurar no lugar errado (a mensagem "campos
em +4 = 44, +8 = 1" veio da *segunda* validacao, que nunca era alcancada).

**2. O `wpa_crypto_funcs_t` tem que ser preenchido.**  O IDF valida
`cfg[1] == 44` (`sizeof(wpa_crypto_funcs_t)`, que e' o campo `size`) e
`cfg[2] == 1` (o campo `version`).  Sem isso, mesmo com o magic certo o
init para em `0x102`.  Os ponteiros de crypto ficam nulos por enquanto
(scan nao usa WPA; o connect e' Fase C).

**3. `_wifi_create_queue` devolve um *wrapper*, nao a fila.**  O
`esp_adapter.c` do S3 devolve um `wifi_static_queue_t*` cujo primeiro
campo e' o handle:

```c
typedef struct { QueueHandle_t handle; ... } wifi_static_queue_t;
```

e o blob faz `*(void**)q` para achar a fila (`pp_create_task` em
`libpp/pp.o`: `l32i a4, a10, 0` logo depois do `_wifi_create_queue`).  Se
devolvermos a fila direto, o blob passa o **magic `'QMSG'` (0x514d5347)**
como ponteiro e o primeiro `_queue_send` vira `fault: cause=15 epc=...`.
A correcao: `Wqueue { void *handle; }` em `osi.c`, e o `_queue_create`
(slot 23, usado pelo net80211) continua devolvendo a fila crua, como no
IDF.

**4. `q_new()` zerava o `q->buf` (bug dormente da Fase A).**  A ordem era
`malloc(q); q->buf = malloc(...); memset(q, 0, sizeof *q);` — o `memset`
depois apagava o buffer.  Na Fase A nenhuma fila era usada, entao ninguem
viu; na primeira `_queue_send` o `memmove` escreve no endereco 0
(`fault: cause=29 (store prohibited) vaddr=0`).  Agora o `memset` vem
antes do `malloc` do buffer.

**5. `_task_create_pinned_to_core` tem que devolver `pdPASS` (1).**  O
`pp_create_task()` cria a fila, o event group e o semaforo, cria a task e,
se ela "subiu", faz `_semphr_take(sem, portMAX_DELAY)` **ignorando o
retorno** (por isso o init passa mesmo sem a task rodar) e devolve 0.  Com
a criacao devolvendo 0, o init devolvia `0x101` e nunca chegava ao
`ieee80211_ioctl_init()`.

Com os cinco, o `esp_wifi_init_internal()` devolve 0 e o conjunto de slots
exercitados sobe de 8 para **25** (heap, NVS, semaforos, mutexes, filas,
event group, task, MAC, clock, PHY).

### 86.2 O que o `wifi_menuconfig_init` faz (struct decodificado)

Vale registrar porque e' o contrato entre o nosso `wifi_init_config_t` e o
`g_wifi_menuconfig` (104 B) que o resto do blob le.  O
`wifi_init_in_caller_task()` faz `wifi_menuconfig_init(cfg)` e este:

1. `memset(&g_wifi_menuconfig, 0, 104)`;
2. valida (nesta ordem): `cfg[37] == 0x1F2F3F4F`, `cfg[1] == 44`,
   `cfg[2] == 1`, `cfg[12]` em 2..32, `cfg[13] <= 0x400`, `cfg[14]` 0/1
   (com `cfg[15]` em 1..64 ou `cfg[16]` em 1..128), `cfg[29]` em 6..32,
   `cfg[21] ? cfg[26] em 2..32 : ok`, `cfg[27] < 2`;
3. copia 26 campos para `g_wifi_menuconfig`.

| menu off | cfg off | campo do IDF |
|---:|---:|---|
| +0 | 48 | `static_rx_buf_num` |
| +4 | 52 | `dynamic_rx_buf_num` |
| +8 | 56 | `tx_buf_type` |
| +12 | 60 | `static_tx_buf_num` |
| +16 | 64 | `dynamic_tx_buf_num` |
| +20 | 76 | `cache_tx_buf_num` |
| +24 | 80 | `csi_enable` |
| +28 | 84 | `ampdu_rx_enable` |
| +32 | 88 | `ampdu_tx_enable` |
| +36 | 96 | `nvs_enable` (normalizado 0/1) |
| +40 | 100 | `nano_enable` (normalizado 0/1) |
| +48 | 104 | `rx_ba_win` |
| +52 | 108 | `wifi_task_core_id` |
| +56 | 112 | `beacon_max_len` |
| +60 | 116 | `mgmt_sbuf_num` |
| +64/+68 | 120/124 | `feature_caps` (u64) |
| +72 (u8) | 128 | `sta_disconnected_pm` |
| +76 | 92 | `amsdu_tx_enable` |
| +80 | 132 | `espnow_max_encrypt_num` |
| +84 | 68 | `rx_mgmt_buf_type` |
| +88 | 72 | `rx_mgmt_buf_num` |
| +92 | 136 | `tx_hetb_queue_num` |
| +96 (u8) | 140 | `dump_hesigb_enable` |
| +100 | 144 | `wifi_task_stack_size` |

(O `cfg[30..31]` = `feature_caps` e' repassado como u64; o `+44` do menu
nao e' escrito por esta funcao.)

### 86.3 A ppTask e o `current_task_is_wifi_task` (o "modo single-threaded")

O blob tem **uma** task de verdade: a `ppTask` (criada pelo
`pp_create_task`, 6 KB de pilha, prioridade 23).  Ela e' um laco
`queue_recv(fila, &msg, portMAX_DELAY)` + `switch(msg->id)` que processa
os ioctls e os eventos do MAC.

O `ieee80211_ioctl()` decide onde processar o pedido por
`current_task_is_wifi_task()` (`ieee80211_ioctl.o`: compara
`_task_get_current_task()` com `s_wifi_task_hdl`):

* **chamador e' a task do WiFi** -> processa o ioctl **ali** (sincrono, sem
  fila);
* **qualquer outro** -> poe a mensagem na fila da ppTask, espera num
  semaforo e a ppTask responde.

Como a ppTask ainda nao roda (o bloqueio de verdade e' o item aberto
73.9), o `osi.c` ganhou `wifi_impersonate`: enquanto a ppTask nao existe
como kproc, `_task_get_current_task()` devolve o handle da unica task
criada, e **todo processo se apresenta como a task do WiFi**.  Isso faz o
`esp_wifi_set_mode`/`esp_wifi_start`/`esp_wifi_scan_start` rodarem o
trabalho deles no proprio chamador — sem fila, sem semaforo, sem troca de
contexto.  E' o "modo single-threaded de bring-up": o que falta nele e'
so' o que a ppTask faria em *segundo plano* (eventos de RX/TX, timeouts).

O `pp_create_task()` tambem cria um `_wifi_create_queue(200, 8)` (a fila
de mensagens) — e' o primeiro usuario real das filas do shim, e foi o que
revelou o bug 4 acima.

### 86.4 O caminho do `esp_wifi_start` (o que ele chama)

Com o modo single-threaded, o `esp_wifi_start()` (blob) monta a mensagem
de ioctl, o `ieee80211_ioctl()` a processa no chamador e o handler do
start faz:

1. `_phy_enable` (slot 53) — **implementado nesta rodada** (73.5);
2. `_coex_enable` (slot 98) — stub que devolve 0 (sem coex no build);
3. `_wifi_reset_mac` (slot 61) — pulso de reset em `SYSCON_WIFI_RST_EN`;
4. `_event_post` (slot 45) — devolve OK (nao ha event loop ainda);
5. `set_chanfreq()` (libphy) — **primeiro usuario de `g_phyFuns`**: se a
   PHY nao foi inicializada, o ponteiro e' nulo e o codigo faulta em
   `l32i a8, a8, 92` (vaddr 0x5c).  Foi o que aconteceu no QEMU com
   `WIFIPHY=0`.

Ou seja: o `start` e' o primeiro ponto do port que **depende do radio
ligado**, e a fronteira e' exatamente o `register_chipv7_phy()`.

### 86.5 PHY, dominio de energia e clock (o que o silicio decide)

O `_phy_enable` do IDF (`esp_phy_enable(PHY_MODEM_WIFI)`) e' codigo-fonte,
nao esta' no blob; o que o blob tem e' o `register_chipv7_phy()` (libphy).
A sequencia implementada em `osi_phy_enable()`:

```c
/* esp_wifi_bt_power_domain_on() -- SOC_PM_MODEM_PD_BY_SW=1 no S3 */
RTCCNTL(DIG_PWC) &= ~WIFI_FORCE_PD;        /* 0x60008090, bit 17 */
microdelay(10);
SYSCON(WIFI_CLK_EN) |= 0x78078F;           /* wifi_bt_common_module_enable */
SYSCON(WIFI_RST_EN) |= MODEM_RESET;        /* 0x60026018, 0x2b0f (BB/FE/MAC/BT) */
SYSCON(WIFI_RST_EN) &= ~MODEM_RESET;
RTCCNTL(DIG_ISO) &= ~WIFI_FORCE_ISO;       /* 0x60008094, bit 28 */
/* phy_module_enable(): clock da calibracao */
SYSCON(WIFI_CLK_EN) |= 0x400000;
/* a PHY do blob */
register_chipv7_phy(phy_init_data, cal_data, PHY_RF_CAL_FULL);
```

`phy_init_data` (128 B) vem de `components/esp_phy/esp32s3/phy_init_data.c`
com o `LIMIT(CONFIG_ESP_PHY_MAX_TX_POWER*4, 0, 0xNN)` resolvido para 20 dBm;
o gerador `wifi/gen_phyinit.py` produz `wifi/phyinit.c` (112 bytes
explicitos + 16 zeros implicitos).  `cal_data` = 1904 B
(`esp_phy_calibration_data_t`) com a MAC da STA nos bytes 4..9 (o
`register_chipv7_phy` usa a MAC no checksum dos dados de calibracao).

O `_wifi_reset_mac` virou um pulso real em `SYSCON_WIFI_RST_EN`
(`WIFIMAC|WIFIBB|FE`), e o `_wifi_clock_enable/disable` seguem o IDF no S3
(o bit `WIFI_EN` e' 0; quem liga o clock e' o common, no `_phy_enable`).

**Isto nao da' para validar no QEMU**: a calibracao (`register_chipv7_phy`)
espera bits dos registradores analogicos que o QEMU nao emula.  A imagem
com `WIFIPHY=1` *para* em `phy: register_chipv7_phy(...) ...` no QEMU (foi
o observado).  E' o item que o silicio decide; ver o roteiro em 73.10.

### 86.6 `WIFIPHY`: tres modos (0/1/2)

| WIFIPHY | o que faz | serve para |
|---:|---|---|
| 0 | nao liga a PHY; o teste de start/scan e' pulado | QEMU (a imagem validada) |
| 1 | sequencia de energia/clock + `register_chipv7_phy` | **silencio: a imagem de silicio** |
| 2 | instala uma `g_phyFuns` falsa (256 entradas -> `wifi_wstub0`) | so' QEMU: exercita o resto do caminho sem radio |

O modo 2 existe porque sem ele o QEMU nem chega no `set_chanfreq`: ele
mostrou que depois do `_phy_enable` o start chama `_coex_enable`, o
`_event_post` e so' entao cai no PHY de verdade ("pll_cal exceeds 2ms" e
trava).  Ou seja: o que o QEMU consegue provar do start e' o caminho ate'
o primeiro uso do radio.

### 86.7 O que mudou, arquivo por arquivo

| arquivo | mudanca |
|---|---|
| `wifi/wifi.c` | magic `0x1F2F3F4F`; `wpa_crypto_funcs` (44/1); teste `WIFI=3` (set_mode/start/scan + leitura de APs com `wifi_ap_record_t`); banner/comentarios |
| `wifi/osi.c` | `_wifi_create_queue` com wrapper; `q_new` (memset antes do buffer); task table + `_task_create*` devolvendo pdPASS + `_task_get_current` com `wifi_impersonate`; `_phy_enable/_disable`, `_wifi_reset_mac`, `_wifi_clock_*` reais; `wifi_fake_phy()`/`wifi_phy_ready()` |
| `wifi/phyinit.c` *(gerado)* | `phy_init_params[128]` (a tabela do IDF) |
| `wifi/gen_phyinit.py` | gera o acima de `esp_phy/esp32s3/phy_init_data.c` |
| `wifi/fakephy.S` | `wifi_wstub0` (trampolim windowed que devolve 0) para o `WIFIPHY=2` |
| `Makefile` | `WIFIPHY` no CFLAGS/IMGCONF; `wifi/phyinit.o` e `wifi/fakephy.o` no `WIFI_OBJ`; `wifi/wifi.o wifi/osi.o: $(IMGSTAMP)` (sem isso o `WIFIPHY` nao forcava rebuild do `osi.o` — aconteceu: a imagem `WIFIPHY=0` chamou a PHY de verdade); `buttons.o` no `AOBJ` (ver 73.11) |
| `docs/port-plan.md` | esta secao |

Nada disso toca nos `.a` do IDF (`extract.py --check` continua com os cinco
hashes do §70.10) nem no `ckimage.py`/`entry`.

### 86.8 Memoria (medido, variante de wm)

| | sem WiFi | `WIFI=3` | delta |
|---|---:|---:|---:|
| `.irom` | 365.178 | 608.918 | **+243.740** |
| `.rodata` (DROM) | 256 | 36.868 | +36.612 |
| `.dramro` | 62.752 | 69.008 | +6.256 |
| `.data` | 41.361 | 47.176 | +5.815 |
| `.bss` | 85.524 | 102.972 | +17.448 |
| `kernel.bin` | 470.304 | 762.736 | **+292.432** |
| `_bss_end` | 0x3fcb74d4 | 0x3fcbe83c | |
| DRAM livre (com a pilha) | 208 KB | **180 KB** | **-28 KB** |

O salto de ~292 KB (no app) vem em boa parte do **libphy** que o
`register_chipv7_phy` puxa (o pull da Fase A nao precisava de nada da PHY:
as funcoes de calibracao que o `_phy_enable` referencia arrastam o
`phy_basic/phy_analog_cal/phy_rfpll/...` inteiros).  O app tem
762.704 B de 4 MB (3,27 MB livres) e a DROM 36.868 B de 64 KB.

Os numeros do "sem WiFi" nao batem com os do §70.6 (360.902 de `.irom`,
215 KB de DRAM) porque a arvore andou (rounds 72/73: buttons, mesa, power,
wm).  O que importa para o orcamento e' o delta *dentro desta arvore*:
+243 KB de `.irom`, +36 KB de DROM, -28 KB de DRAM.

### 86.9 O que falta para listar redes (o caminho da Fase C)

1. **A ppTask de verdade** (`_task_create_pinned_to_core` criar kproc):
   e' o que falta para o caminho assincrono (eventos de RX/TX, timeouts do
   MAC).  O bloqueio (`_semphr_take`/`_queue_recv` com `portMAX_DELAY`)
   e' o mesmo problema: hoje devolve 0 na hora.  A ppTask bloqueia em
   `queue_recv(q, &msg, -1)` **em um unico ponto da cadeia** (ppTask na
   base 0 -> trampolim/impl na base 8), o que e' o caso mais simples para
   o spill/restore de janela do §70.8: os registradores vivos sao 24
   (AR0..AR23) e o `a0`..`a7` do chamador podem ser salvos pelo trampolim
   *antes* do `entry` (a unica janela onde eles ainda sao enderecaveis como
   a0..a7).  A volta precisa escrever AR0..7 com `wsr windowbase` (nao
   testado no silicio) ou um `entry`-trampolim de volta.  **Nao foi feito
   nesta rodada**: e' a proxima.
2. **ISR do MAC/BB**: o dispatcher de nivel 1 ja' chama o handler do blob
   (`wifi_osi_isr_dispatch`), e o `_set_intr`/`_ints_on` estao ligados ao
   `intr.c`; falta o silicio confirmar que o MAC (fonte 0) e o BB (fonte 4)
   caem nas linhas certas.
3. **Timers do blob**: o `wifi_timer_poll()` e' o papel da "esp_timer
   task" do IDF; hoje ele e' chamado no laco do teste (6 s), nao ha kproc
   dele.  Sem isso o scan nao avanca de canal sozinho.
4. **PHY no silicio** (73.5) — a unica parte que o QEMU nao decide.
5. **NVS na particao** (hoje RAM) e **event loop** (`_event_post` e' OK
   sem fio) — Fase C.

### 86.10 Artefatos e roteiro de silicio

| artefato | bytes | sha256 |
|---|---:|---|
| `out/flash-wifib.bin` (16 MB, shell + `WIFI=3 WIFIPHY=1`, **silicio**) | 16.777.216 | `da3fa99e7c2f755b133c6a72b788f38b65826e10a4260305920bf2ec2f753c65` |
| `out/flash-wifib-qemu.bin` (16 MB, shell + `WIFI=3 WIFIPHY=0`, validada no QEMU) | 16.777.216 | `1960432b81742056993f1587b0c871db3f7524a4a6be989d9156bb2fab2ff2b9` |
| app (`kernel.bin`) do `flash-wifib.bin` | 762.720 | `ab6f9419356126b529ad62b68bb270841cd2a9328abd878bd6d900ba6cf050d4` |
| app do `flash-wifib-qemu.bin` | 762.720 | `9f5ce97f0c3867c6b3b490ecc2969fd368cb51e92d23df3f7a34705bff3a942b` |

Os dois passam no `ckimage.py` (entry `0x40378004`, DROM 1 pagina,
congruencia de 64 KB, checksum, sha256, ELF x segmentos).

Gravar e observar (o normal e' o de silicio):

```
./scripts/flash.sh out/flash-wifib.bin /dev/cu.usbmodem5CBC4437941
```

O que deve aparecer no console, em ordem:

1. o bloco do shim (8 linhas) e `wifi_osi_funcs_register -> 0`;
2. `wifi_get_init_state() -> 1`;
3. `esp_wifi_init_internal -> 0x0` **e nenhum `*** fault:`**;
4. `wifi: --- Fase B: set_mode/start/scan ---` e
   `esp_wifi_set_mode(STA) -> 0x0`;
5. `[wifi] phy: register_chipv7_phy(init_data, cal, FULL) ...` — a
   calibracao leva ~1 s (as vezes mais na primeira vez, com a
   `PHY_RF_CAL_FULL`);
6. `[wifi] phy: register_chipv7_phy -> 0 (g_phyFuns ok)`;
7. `wifi: esp_wifi_start -> 0x0 (ok)`;
8. `wifi: esp_wifi_scan_start(nil, 0) -> ...`;
9. `wifi: scan_get_ap_num -> ..., N APs` a cada ~1 s por 6 s; com N != 0
   vem a lista `ssid "..." rssi .. canal ..` e o marco da Fase B esta'
   cumprido.

Se parar em um destes pontos, o que cada um significa:

| onde para | hipotese | o que fazer |
|---|---|---|
| `phy: register_chipv7_phy ...` e nada | a PHY nao terminou a calibracao (clock/dominio errado) | conferir 73.5: `RTC_CNTL_DIG_PWC`/`DIG_ISO`, `SYSCON_WIFI_CLK_EN`; se o log nao tem a linha `g_phyFuns ok`, nada depois dela rodou |
| `*** fault` logo depois de `phy: ...` | calibracao usou um registrador que nao respondeu | mandar o dump de registradores do fault (o trap imprime a0..a15/ps) |
| `esp_wifi_start -> 0x101/0x103` | o ioctl nao foi aceito (estado/argumento) | ver os slots chamados no fim do bloco |
| `esp_wifi_scan_start -> 0x3002` | o estado ainda nao e' "started" (o start nao completou) | idem |
| `0 APs` ate' o fim | o radio esta' de pe' mas ninguem avancou os canais / recebeu beacons | e' a ppTask/timers (73.9 itens 1 e 3) |

### 86.11 Regressao (o que nao podia quebrar)

* **sem `WIFI`, nada muda**: `make image` (wm ou shell) linka 470.304 B,
  `_bss_end` 0x3fcb... e o boot do wm/shell no QEMU nao tem nenhuma linha
  `wifi:`.
* **wm com `WIFI=3`**: sobe inteiro no QEMU (`wm: ctxt/window/startinput/
  makescreen/wmsrv/file2chan ok`, clientes, `raise`), zero faults.
* **timer/IRQ/janelas, touch, sensores, e-ink, FS na particao**: intocados
  (nenhum arquivo do kernel fora de `wifi/` foi alterado, exceto o
  `Makefile`).
* `ckimage.py` ok nas tres imagens (shell/wm, com e sem WiFi); entry
  0x40378004; FS na particao com a mesma soma (`d42a94e0`).
* `wifi/extract.py --check` = os cinco hashes do §70.10.
* O `buttons.o` entrou no `AOBJ` porque a copia isolada do repo veio com o
  `conf.c`/`buttons.c` do round 73 mas com o `Makefile` anterior (sem
  `buttons.o`): sem essa linha o `conf.o` nao linka
  (`undefined reference to buttonsdevtab`).  Nao e' mudanca de WiFi; e'
  sincronizar a copia com o repo principal.

### 86.12 O que fica aberto nesta rodada

* A ppTask/bloqueio (73.9 item 1) — o unico item de *software* que falta
  para o scan andar sozinho; o desenho do spill/restore esta' em 73.9.
* A PHY no silicio (73.5/73.10) — tudo que o QEMU pode dizer sobre o
  `esp_wifi_start` ja' foi dito.
* `wifi_ap_record_t`: os offsets usados (ssid +6, rssi +44, auth +48)
  vieram do `esp_wifi_types_generic.h` do IDF 5.5.6; o buffer e' de 128 B
  por registro (o struct tem ~92 B) para nao depender de padding.

## 87. Round 75: Fase C do WiFi — a ppTask roda, bloqueia e acorda

A Fase B (§86) deixou o `esp_wifi_init_internal() -> 0`, a ppTask *criada*
(handle devolvido) mas sem kproc, e o `start` chegando na PHY.  Esta
rodada faz a ppTask **rodar de verdade como kproc**, bloqueia no
`_queue_recv` com o processo dormindo (e a janela de registrador
salva/restaurada) e acorda no `wakeup` -- o caminho que faltava para o
scan andar sozinho.  Tambem entram o kproc dos `ets_timer` do blob (o
papel da "esp_timer task" do IDF) e o bloqueio de verdade nos outros
primitivos (semaforo, mutex, event group).

O que **nao** mudou: o init/set_mode/start continuam rodando no boot
(como na Fase B), a vtable tem os mesmos 120 slots, os `.a` do IDF nao
foram tocados e o entry continua `0x40378004`.

### 87.1 O problema de verdade: `sched()` dentro de uma cadeia windowed

O §86.9 tinha o desenho do bloqueio: salvar 24 registradores (AR0..23) e
trocar de processo.  Implementando isso apareceu o problema que o desenho
nao cobria: **o kernel (call0) chama `sched()` de dentro da cadeia
windowed do blob** -- e nao so' no nosso bloqueio:

* `lock()`/`unlock()` do port (`os/port/taslock.c`) chamam `sched()`
  quando ha' processo de prioridade maior (`anyhigher()`);
* `print()` pega o `fmtl` (lock) e o `unlock` no fim pode chamar `sched()`;
* `malloc`/`qiwrite` idem.

O `setlabel`/`gotolabel` do Inferno salva sp/pc/a12..a15 e **nao conhece
o `WINDOWBASE`**.  Com a janela rotacionada (o blob roda em 0 -> 2 -> 4),
qualquer um desses `sched()` trocaria de processo com as janelas vivas e
o processo seguinte herdaria uma base errada.  No QEMU isso apareceu como
`WINDOWBASE` virando 0/1/13 no meio de um `print` e faults de janela.

A solucao: um **hook no `sched()`** (`os/port/proc.c`).  Se
`WINDOWBASE != 0`, o `sched()` de verdade e' adiado para um contexto
call0 em `WINDOWBASE=0`:

```
sched():
	if(up != nil && wifi_win_active() && wifi_win_sched() == 0)
		return;		/* a troca ja' aconteceu, com as janelas salvas */
	... caminho normal (call0, WB=0) ...
```

`wifi_win_active()` le' o `WINDOWBASE`; `wifi_win_sched()` (em
`wifi/osi_block.c`, o asm em `wifi/wblock.S`):

1. salva as janelas **0..W** (W = WINDOWBASE) numa area por processo
   (`Wsave`, 16 x 64 B) e o `PS` (INTLEVEL/WOE/...);
2. troca para `WINDOWBASE=0` e para uma **pilha privada** (2 KB, por
   processo), chama o `sched()` de verdade (que agora ve' WB=0) e dorme;
3. ao acordar, restaura as janelas 0..W, o `WINDOWSTART` e o `PS`, e
   devolve o controle para o chamador C, que continua em `WINDOWBASE=W`.

O `sched()` de verdade e' chamado do mesmo processo, na pilha privada:
o `setlabel(&up->sched)` grava sp/pc/a12..a15 do contexto WB=0, entao a
troca de processo e' a normal do Inferno (o scheduler sempre roda em
WB=0 e todo processo e' retomado em WB=0 -- ver 74.2).

### 87.2 Os detalhes que o QEMU cobrou (todos necessarios)

1. **A base tem que ser 0.**  O `WINDOWBASE` e' um registrador global do
   core e o boot terminava em **base 9** (herdada das chamadas windowed
   da ROM/PSRAM).  Codigo call0 nao liga, mas a cadeia do blob e'
   [base, base+2, ...] e a restauracao assume 0..W.  `kproctramp` (l.s)
   agora **normaliza `WINDOWBASE=0` e `WINDOWSTART=0`** na entrada de
   todo processo de kernel (salvando sp/arg/func em EXCSAVE5/6/7, que nao
   sao janelados).  Assim todo kproc (e a ppTask) roda em call0 na janela
   0, e a cadeia do blob e' sempre 0 -> 2 -> 4.
2. **`entry` marca o bit da janela no `WINDOWSTART`, `retw` limpa o da
   janela que sai** -- foi medido no QEMU (`ws=0x200` com `wb=9` no fim
   do boot).  Trocar `WINDOWBASE` para uma janela com o bit **limpo** e'
   *underflow*: por isso o `wblock.S` escreve `WINDOWSTART = mask` (bits
   0..W) **antes** de qualquer `wsr windowbase` -- tanto no laco de
   derrame quanto na volta.
3. **A restauracao comeca SEMPRE na janela 0** e sobe de 2 em 2 ate' W.
   A primeira versao despachava direto para o bloco da janela W e
   restaurava a janela W **em WB=0** (registradores no lugar errado); o
   sintoma no QEMU era o `ret` com `a0` = ponteiro da area de derrame.
   O bloco k restaura `a0,a1,a12..a15` (o suficiente para uma janela
   windowed: `a8..a15` do chamador sao consumidos pelo `call8`) e passa
   para k+2; o bloco final (k==W) restaura os 16 e faz o `ret`.
4. **A janela 0 e' call0, mas nao e' so' ABI:** o `psram_romcall` (escrito
   a mao) usa **a4** depois do `callx8` (o `save`), contando com o
   isolamento da janela.  A restauracao da janela 0 inclui `a4` e usa
   `a2` (morto: `mov a2, a10` depois do call) como rascunho para trocar o
   `WINDOWBASE`.
5. **Nada de alocar dentro do hook.**  A `Wsave` (e a pilha privada) sao
   criadas **antes** de entrar no blob (`wifi_wsave_prepare()` no inicio
   de cada kproc, em WB=0).  Se o `malloc` do proprio hook pegasse um
   lock e o `unlock` chamasse `sched()`, o hook recursaria em cima da
   mesma `Wsave`.
6. **O `PS` volta no fim.**  O hook entra com `rsil 15`, e o ultimo ato
   do asm e' restaurar o PS salvo (INTLEVEL/WOE).  `rsync` antes do `ret`.
7. **O autoteste (`wifi/blocktest.c` + `wbt_tramp` em `wblock.S`).**  Uma
   funcao WINDOWED (janela 2) chama um trampolim (janela 4) que chama um
   callback call0 que bloqueia; outro kproc acorda.  O callback confere
   `WINDOWBASE==4` na entrada e na volta e um valor callee-saved
   (0x1234abcd) -- e o driver confere que o blob voltou com o valor certo
   pelo `retw`.  No QEMU:

   ```
   [wifi] block: primeiro bloqueio real (up 3c835110, wb=4, sem timeout)
   wifi: blocktest ok (wb 0->8->4, com tick: 4->4, r=0x5a)
   ```

   O `com tick: 4->4` e' um `delay(50)` de proposito **dentro** da janela
   4: ~5 ticks do relogio interrompem a cadeia e o `rfe` tem que devolver
   o `WINDOWBASE` certo (devolve).  E' o mesmo que o MAC/BB vao fazer no
   silicio.

### 87.3 Os kprocs (ppTask e timer)

`_task_create_pinned_to_core` continua devolvendo `pdPASS` com o handle,
mas agora **cria o kproc de verdade** quando ha' scheduler
(`wifi_task_proc()` em `osi.c`).  No boot (`up == nil`, §86.3) a criacao
fica *pedida* (`t->req`) e `wifi_start_tasks()` -- chamada do
`kdemoproc` (main.c), antes do `disinit` -- cria os kprocs pendentes e o
kproc dos timers.  Por isso o log do WiFi agora tem **duas partes**: a do
boot (init/set_mode/start/PHY) e a da Fase C (depois do `chandevinit`).

* `wifi_task_proc()`: prepara a `Wsave`, chama a funcao da task do blob
  pelo `psram_romcall` (call0 -> call8, janela 0 -> 2) e, se ela
  retornar, dorme para sempre.  A ppTask nao retorna (laco do blob).
* `wifi_timer_kproc()`: `wifi_timer_poll()` a cada 2 ms num kproc proprio
  (o papel da "esp_timer task" do IDF).  Sem ele o scan nao avanca de
  canal; antes era o laco do teste que bombeava os timers por 6 s.

### 87.4 Bloqueio de verdade nos primitivos

Com o hook do `sched()`, bloquear e' so' chamar o `sleep`/`tsleep` do
kernel em qualquer `WINDOWBASE`:

| primitivo | antes (Fase B) | agora |
|---|---|---|
| `_semphr_take(sem, N)` | devolvia 0 | `sleep`/`tsleep(&sem->r)`; `_semphr_give` faz `wakeup` |
| `_mutex_lock` | devolvia 0 se tomado | bloqueia no `r` do Sem (recursivo continua dono-dono) |
| `_queue_recv(q, N)` | devolvia 0 | bloqueia em `&q->r` ate' `q->cnt > 0` (ate' `portMAX_DELAY`) |
| `_queue_send*` | nao acordava | `wakeup(&q->r)` (tambem de ISR: `wakeup` ja' e' seguro) |
| `_event_group_wait_bits` | devolvia o estado | bloqueia; `set_bits` faz `wakeup` |
| `_task_delay(ticks)` | laco curto/no-op | `tsleep(10*ticks ms)` |

Contexto de boot (`up == nil`) e ISR (`INTLEVEL != 0`) continuam **sem
bloquear** (devolvem falha/0 como antes) -- o `_semphr_take` do
`pp_create_task` no boot, por exemplo, continua devolvendo 0 e o init
segue (o blob ignora o retorno, §86.1).

`wifi_impersonate` continua **1**: os ioctls dos processos (set_mode,
start, scan_start) rodam no proprio chamador (`current_task_is_wifi_task`
verdadeiro para todos), como na Fase B; a ppTask roda em paralelo e
processa o que os timers/ISR posam na fila.  E' o modo de bring-up; o
caminho assincrono puro (ioctl -> fila -> ppTask) fica para quando o
silicio confirmar o resto (74.11).

### 87.5 O que o QEMU validou (evidencia)

Imagem `out/flash-wific-qemu.bin` (shell + `WIFI=3 WIFIPHY=0`),
`out/wific-qemu.log`:

```
wifi: blocktest ok (wb 0->8->4, com tick: 4->4, r=0x5a)
[wifi] task wifi: kproc 3c836bf8 rodando (pilha do kernel, 8192 B, wb=0 ws=0x0)
wifi: --- Fase C: ppTask/timer kprocs iniciados ---
wifi: WIFIPHY=0: scan nao roda no QEMU (sem radio); ppTask bloqueada=2
[wifi] queue_recv(3c8208f8): timeout sem item
wifi: wake da ppTask: 1 acordadas, 3 bloqueios
[wifi] task wifi: proc 3c836bf8 estado 6 pc=42008281 pri=7
wifi: Fase C: 27 slots, 3 bloqueios (1 acordadas), 43 voltas do timer, ultimo slot 29 (_queue_recv)
disinit: root=Sh prog=3c871918 nprog=5871 entry=3c871b88 entryoff=52
```

* a ppTask e' um kproc (`estado 6` = `Wakeme` depois do teste: ela fica
  dormindo no `_queue_recv` da fila do blob);
* `bloqueada=2` = o bloqueio do autoteste + o da ppTask;
* o *wake* sintetico (`wifi_test_wake()` faz `wakeup` sem mensagem) tira
  a ppTask do sleep, ela ve' a fila vazia e volta a dormir (`3 bloqueios`,
  `1 acordada`) -- e' o caminho `wakeup -> ready -> sched -> restauracao
  das janelas` completo;
* o timer kproc deu 43 voltas em ~0,3 s de boot (2 ms cada);
* o shell sobe normalmente depois.

O `WIFIPHY=0` nao chama `start`, entao **o scan nao roda no QEMU** (o
QEMU tambem nao emula o radio).  Com `WIFIPHY=2` (PHY falsa) o start
trava no `pll_cal exceeds 2ms` do blob, como na Fase B -- nao ha' como
validar o scan sem silicio.

### 87.6 No silicio: a imagem e o que observar

`out/flash-wific.bin` = shell + `WIFI=3 WIFIPHY=1` (a de silencio).
Gravar:

```
./scripts/flash.sh out/flash-wific.bin /dev/cu.usbmodem5CBC4437941
```

Ordem esperada no console (a parte do boot e' a mesma da Fase B):

1. bloco do shim (8 linhas), `wifi_osi_funcs_register -> 0`,
   `wifi_get_init_state() -> 1`;
2. `[wifi] task wifi: 6144 B, prio 23, core 0 (kproc adiado ate' o scheduler)`
   + `semphr_take(...): sem contexto de processo` + `task_delay no boot`;
3. `[wifi] esp_wifi_init_internal -> 0x0`;
4. `wifi: --- Fase B: set_mode/start ---`,
   `esp_wifi_set_mode(STA) -> 0x0`, `phy: register_chipv7_phy(...)` (~1 s),
   `phy: ... -> 0 (g_phyFuns ok)`, `esp_wifi_start -> 0x0`;
5. `slots chamados = ...` / `ultimo slot = ...` (fim do boot);
6. depois do `chandevinit` (kdemoproc):
   `wifi: blocktest ok (wb 0->8->4, com tick: 4->4, r=0x5a)`,
   `[wifi] task wifi: kproc ... rodando`,
   `wifi: --- Fase C: ppTask/timer kprocs iniciados ---`,
   `[wifi] block: primeiro bloqueio real (up ..., wb=4, sem timeout)`;
7. `wifi: --- Fase C: scan (ppTask real + timer kproc) ---`,
   `esp_wifi_scan_start(nil, 0) -> 0x0`;
8. `wifi: scan_get_ap_num -> 0x0, N APs (...)` a cada 100 ms por 6 s;
9. com N != 0: `wifi: scan_get_ap_records -> 0x0, N APs` e as linhas
   `wifi:   0: ssid "..." rssi .. canal .. auth ..` — **e' o marco da
   Fase C**;
10. `wifi: Fase C: ... bloqueios ... voltas do timer ...`.

Se parar, o que cada ponto quer dizer:

| onde para | hipotese | o que mandar |
|---|---|---|
| `blocktest FALHOU (wb 0->8->4, ...)` | o chaveamento de janela nao voltou como devia (registrador/`WINDOWBASE`) | a linha inteira + as `[wifi]` anteriores |
| `*** fault` logo depois de `task wifi: kproc ... rodando` | o hook do `sched()` ou a restauracao das janelas (mas o autoteste passou antes: ver o `wb ... -> ...` dele) | dump do fault (a0..a15/ps/epc/wb/ws) |
| nenhum `block: primeiro bloqueio` | a ppTask nem chegou no `_queue_recv` (morreu antes, ou o kproc nao foi criado) | o log ate' o fim + `wifi_task_dump` (sai no resumo) |
| `esp_wifi_scan_start -> 0x30xx` | o start nao completou/estado | idem Fase B; ver os slots no fim |
| `0 APs` ate' o fim | ppTask/timer rodando mas nenhum beacon: ISR do MAC/BB nao entregou (fontes 0/4) ou o radio nao esta' de pe' | `scan_get_ap_num` + as linhas do `phy:` |
| `*** fault` dentro do scan/ISR | o handler do MAC/BB (blob) chamado do ISR; o dispatcher chama `wifi_callw` de ISR | dump + a linha `wifi:` anterior |

O ponto que o QEMU **nao** decide e' o do sempre: PHY, MAC/BB acordando e
o ISR entregando beacon.  Tudo o que e' software (ppTask, bloqueio,
wakeup, timers) esta' validado no QEMU.

### 87.7 Arquivos (round 75)

| arquivo | mudanca |
|---|---|
| `wifi/osi_block.c` *(novo)* | `Wsave` por processo, `wifi_block()` (sleep/tsleep), `wifi_win_sched()` (hook), `wifi_wsave_prepare()`, `wifi_delay()` (task_delay), autoteste (`wifi_blocktest`, kprocs `wbt`/`wbtwake`), kproc do timer (`wifi_timer_kproc`), `wifi_test_wake`/`wifi_task_dump` |
| `wifi/wblock.S` *(novo)* | `wifi_win_block` (salva janelas 0..W, pilha privada, chama o helper em WB=0, restaura) e `wbt_tramp` (trampolim windowed do autoteste) |
| `wifi/blocktest.c` *(novo)* | `wbt_run`: funcao WINDOWED (janela 2) que chama o trampolim (janela 4) |
| `wifi/osi.c` | Rendez em `Sem`/`Q`/`EG`; `_semphr_take`/`_mutex_lock`/`_queue_recv`/`_event_group_wait_bits` bloqueiam; `give`/`unlock`/`send`/`set_bits` acordam; `_task_create*` cria kproc (ou adia); `wifi_start_tasks()`; `_task_delay` -> `wifi_delay`; `wifi_task_dump`; `semphr_give(nil)` silencioso |
| `wifi/wifi.c` | `wifibringup()` (set_mode/start no boot) separado de `wifi_afterboot()` (kprocs + autoteste + scan); scan com `tsleep` (sem bombear timers a mao); resumo da Fase C |
| `os/port/proc.c` | hook no `sched()` (`#ifdef WIFI`): se `WINDOWBASE != 0`, `wifi_win_sched()` |
| `l.s` | `kproctramp` normaliza `WINDOWBASE=0`/`WINDOWSTART=0` (processo novo sempre em call0/janela 0) |
| `main.c` | `wifi_afterboot()` no `kdemoproc`, antes do `disinit` |
| `Makefile` | `wifi/osi_block.o wifi/wblock.o wifi/blocktest.o` no `WIFI_OBJ`; regra windowed do `wifi/blocktest.o`; `../port/proc.o: $(IMGSTAMP)` (o hook e' `#ifdef WIFI`: sem a dependencia um build sem WiFi reusa o `proc.o` com hook) |

Nada toca nos `.a` do IDF: `wifi/extract.py --check` continua com os cinco
hashes do §70.10.  `ckimage.py` passa nos dois sentidos (entry
`0x40378004`, DROM 1 pagina, congruencia de 64 KB, checksum, sha256, ELF x
segmentos) e o FS na particao continua com a soma `d42a94e0`.

### 87.8 Memoria (medido, shell, `WIFI=3`)

| secao | Fase B (§86) | Fase C | delta |
|---|---:|---:|---:|
| `.irom` | 608.918 | 613.870 | +4.952 |
| `.rodata` (DROM) | 36.868 | 36.868 | 0 |
| `.dramro` | 69.008 | 69.520 | +512 |
| `.data` | 47.176 | 47.176 | 0 |
| `.bss` | 102.972 | 103.316 | +344 |
| `kernel.bin` (app) | 762.720 | **768.240** | **+5.520** |
| `_bss_end` | 0x3fcbe83c | 0x3fcbeb94 | +856 |
| DRAM livre (com a pilha) | ~180 KB | ~192 KB | |

(A "sem WiFi" medida nesta arvore e' 470.336 B de app -- era 470.304 no
§86.8; o delta e' de rounds anteriores, nao desta.)

O delta vs a Fase B (762.720) e' **+5.520 B** de app, quase todo o
`osi_block.c` + `wblock.S` + `blocktest.c`.  O `Wsave` (1.152 B) + pilha
(2 KB) por processo que bloqueia ficam no heap (3 KB na ppTask).

### 87.9 Regressao (o que nao podia quebrar)

* **sem `WIFI`**: `make image` linka 470.336 B, zero linhas `wifi:` no
  boot, shell sobe (QEMU).  O hook do `sched()` e' `#ifdef WIFI`.
* **wm com `WIFI=3 WIFIPHY=0`**: sobe no QEMU (`wm: ctxt ok`,
  `wm: window ok`, ...) com a Fase C rodando (ppTask dormindo, timer).
* **timer/IRQ/janelas/touch/sensores/e-ink/FS**: so' `l.s` (o
  `kproctramp`) e `proc.c` (o hook) foram tocados fora de `wifi/`; o
  `WINTEST` do §69.4 nao foi rebuildado nesta rodada, mas o autoteste do
  bloqueio exercita o mesmo mecanismo de janelas.
* **init/set_mode/start**: o log do boot e' identico ao da Fase B (mesmos
  25 slots no init).

### 87.10 O que fica aberto

1. **Silicio**: PHY (§86.5), MAC/BB acordando, ISR entregando beacon e o
   scan listando redes.  E' o item 4 do §86.9, o unico que o QEMU nao
   decide.
2. **ISR do MAC/BB no silicio**: o dispatcher de nivel 1 ja' chama o
   handler do blob (`wifi_osi_isr_dispatch` -> `wifi_callw`), e
   `_set_intr`/`_ints_on` estao ligados ao `intr.c`; falta o silicio
   confirmar que as fontes 0 (MAC) e 4 (BB) caem nas linhas certas e que
   o handler nao derruba nada.  Se der fault dentro do ISR, o dump diz.
3. **Caminho assincrono puro**: hoje `wifi_impersonate=1` faz os ioctls
   rodarem no chamador.  Com o bloqueio funcionando, o proximo passo e'
   desligar a impersonate (ioctl -> fila -> ppTask -> semaforo) -- mas
   isso so' faz sentido depois do silicio confirmar o resto, porque o
   caminho sincrono e' o que ja' chegou na PHY.
4. **NVS na particao** e **event loop** (`_event_post`): ainda RAM/OK
   sem fio (§86.9 itens 4/5 da Fase B).

## 88. Round 76: o `start` no silencio para depois do `_event_post` (o traco)

A `flash-wific.bin` do round 75 foi gravada no Sticky e **parou dentro do
`esp_wifi_start()`**, logo depois do `_event_post`:

```
wifi: esp_wifi_set_mode(STA) -> 0x0 (ok)
[wifi] phy: register_chipv7_phy(init_data, cal, FULL) ...
[wifi] phy: register_chipv7_phy -> 1 (g_phyFuns ok)
[wifi] slot 98 _coex_enable: stub (devolve 0)
[wifi] slot 45 _event_post: ... devolve OK
<fim -- 65 s, nada mais, sem fault, sem beat>
```

(O `-> 1` do `register_chipv7_phy` **nao e' erro**: a funcao devolve o
estado da calibracao; o que importa e' `g_phyFuns` ter sido instalada, e
foi.)

### 88.1 O que o QEMU diz do mesmo trecho

Com `WIFIPHY=2` (PHY falsa) o QEMU **reproduz a parada no mesmo lugar**:
depois do `_event_post` o blob entra no `chm_init()` (gerente de canal),
arma/desarma `ets_timer`s e chama `chm_set_current_channel()` ->
PHY; com a tabela falsa o `wait_rfpll_cal_end` estoura o timeout de 2 ms
(`phy: error: pll_cal exceeds 2ms!!!`) e trava.

Um traco de slots (`WIFITRACE`, ver 75.2) mostra a ultima atividade antes
da parada:

```
wifi: [t] > 45 ra=8200fea1   <- _event_post
wifi: [t] < 45
wifi: [t] > 1  ra=82028b2a   <- _env_is_chip (chm_init)
wifi: [t] < 1
wifi: [t] > 57 ra=82030548   <- _timer_disarm
wifi: [t] > 21 ra=82028b45   <- _mutex_lock
wifi: [t] > 22 ra=82028b60   <- _mutex_unlock
wifi: [t] > 59 ra=82028c6c   <- _timer_setfn (chm_init, 1o timer)
wifi: [t] > 59 ra=82028c7d   <- _timer_setfn (chm_init, 2o timer)
wifi: [t] < 59
<fim>
```

Os `ra` (com os 2 bits de `callinc` no topo; o PC e' `ra & 0x3fffffff`)
caem em `chm_init` (0x42028c6c / 0x42028c7d), que e' quem arma os
`ets_timer` do canal e chama `chm_set_current_channel()`.

### 88.2 A causa provavel: o bring-up roda no contexto de BOOT

O init/start do WiFi continuam rodando em `main()`, **antes do
`schedinit()`**: nao ha' scheduler, nao ha' o kproc dos timers (entao os
`ets_timer` armados por `chm_init` nunca disparam), nao ha' a ppTask e as
interrupcoes estao mascaradas (`INTLEVEL=15`).  Tudo o que o start espera
de um timer/evento/task nao pode acontecer -- e' a mesma classe de
problema que a Fase C resolveu para a ppTask, mas o bring-up ficou de
fora no round 75.

### 88.3 A instrumentacao nova: `WIFITRACE`

* `wifi/gen.py` gera, em cada trampolim da vtable, um bloco `#ifdef
  WIFITRACE` que chama `wifi_trace_slot` **antes** e
  `wifi_trace_slot_out` **depois** da implementacao;
* `wifi/wblock.S` salva/restaura a2..a7 e o `a0` e chama
  `wifi_trace_print(slot, ra, out)` em `wifi/osi_block.c`;
* a saida e' `wifi: [t] > N ra=... us=...` (entrada) e `< N ...` (saida),
  com o **RA do blob** (o `a12` que o trampolim guardou) e o SYSTIMER em
  us.  So' imprime no contexto de boot (`up == nil`), com teto de 800
  linhas.
* build: `make image INITMOD=/dis/sh.dis WIFI=3 WIFIPHY=1 WIFITRACE=1`
  -> `out/flash-wific-tr.bin`.

O RA identifica o ponto exato do blob: `ra & 0x3fffffff` e' o PC, e o
`kernel.elf` tem os simbolos do blob (`nm -n kernel.elf`).  No QEMU a
imagem de traco para no `register_chipv7_phy` (esperado, sem PHY), com
`> 53` e sem `< 53`.

### 88.4 O experimento do bring-up em kproc (nao fechado)

Antes de pedir outro silencio, tentei mover o init+start para um kproc
(como o `wifi_afterboot` ja' faz com o scan):

* **funciona a maior parte**: o `esp_wifi_init_internal` roda no kproc,
  o `_semphr_take` do `pp_create_task` **bloqueia de verdade** (wb=10) e
  a ppTask (criada no init) o acorda; o init devolve 0 com 27 slots
  (`15(1) 16(1) 29(1)` novos), e no QEMU `WIFIPHY=2` o start chega no
  mesmo `pll_cal` de antes;
* **dois bloqueios** apareceram e nao foram fechados nesta rodada:
  1. `up->pri = 0` (PriLock) foi usado para o `unlock()` do kernel nao
     chamar `sched()` no meio da cadeia windowed funda (a ppTask chega em
     **WB=14**, com a janela 0 ja' derramada na pilha LIFO).  Mudar
     `up->pri` *depois* do `ready()` quebra a contabilidade do runq: o
     boot trava depois do bring-up (a `wakeup` acorda o kdemoproc mas o
     scheduler nao o escala mais).  O certo e' criar o kproc ja' com a
     prioridade (`kprocpri()`), nao mexer em `up->pri`;
  2. mesmo com a prioridade certa, um `sched()` vindo de um lock com
     **WB=14 e a janela 0 derramada** nao e' suportado pelo save/restore
     atual (ele assume 0..W todas vivas).  O hook precisaria empurrar as
     janelas para a pilha LIFO do §69.4 em vez de restaurar direto.

Por isso a imagem desta rodada mantem o bring-up no boot (identico ao
round 75) e entrega so' o **traco**.  O caminho do kproc fica para o
proximo round, com `kprocpri()` e o hook ciente do LIFO.

### 88.5 O que fazer com a imagem de traco

`out/flash-wific-tr.bin` = shell + `WIFI=3 WIFIPHY=1 WIFITRACE=1`.
Gravar e capturar o console ate' parar:

```
./scripts/flash.sh out/flash-wific-tr.bin /dev/cu.usbmodem5CBC4437941
```

O que olhar: as **ultimas linhas `wifi: [t]`**.  Elas dizem o ultimo slot
chamado e o ponto do blob (`ra`).  Se a ultima for um `> N` sem o `< N`
correspondente, a parada esta' **dentro** daquele slot; se for um `< N`,
a parada e' no codigo do blob *depois* daquele retorno (o `ra` do `< N` e'
o ponto de retorno; o codigo seguinte esta' logo depois dele).

No silencio a sequencia deve passar pelo que o QEMU mostrou
(`45`, `1`, `57`, `21/22`, `59`, `59`) e **continuar** (PHY real) -- o
que vier depois e' o que interessa.  Se parar no `59`/`chm_init` como no
QEMU, e' o `chm_set_current_channel` (PHY/MAC); se for mais adiante,
o ultimo `ra` diz onde.

### 88.6 Artefatos

| artefato | bytes | sha256 |
|---|---:|---|
| `out/flash-wific.bin` (16 MB, shell + `WIFI=3 WIFIPHY=1`) | 16.777.216 | `70b0599a531264edcfa49163c3b5eb13664f7dda1f64458e17efd74142bab075` |
| `out/flash-wific-tr.bin` (16 MB, idem + `WIFITRACE=1`) | 16.777.216 | `e6ad45e441d31051ec3560ec5d8a36782aab8b44b166f542864565fbd61dfa4a` |
| `out/flash-wific-qemu.bin` (16 MB, `WIFIPHY=0`) | 16.777.216 | `d6ae7ee57b7f23c065624bed8e393187c895cf444e3e605db7b9cfe73e146143` |
| app do `flash-wific.bin` | 768.448 | `c788ac4c9da55039bed47899135b51d1f41425ce9c9f784f447264a6a0b2a5e6` |
| app do `flash-wific-tr.bin` | 769.888 | `448df9d12b42f98b4042775f8acf69986ecdf9ededfd428f32dcec6027da05f5` |
| app do `flash-wific-qemu.bin` | 768.448 | `def51d166800a2ef17f353f5e2e2dcb76ad38c3b47dbbab2df0ea1c0bb6027c6` |

Entry `0x40378004`; `ckimage.py` ok nos tres; blobs intactos.  O codigo da
imagem sem traco e' o do round 75 (o unico delta e' o `#ifdef WIFITRACE`,
que nao entra no build normal) -- o QEMU valida boot, blocktest, ppTask e
shell (`out/wific-qemu.log`).

## 89. Round 77: `kprocpri()` + o bring-up no kproc (resultado)

O traco de silencio do round 76 confirmou o do QEMU: a parada e' depois dos
dois `_timer_setfn` do `chm_init`, no `chm_set_current_channel()`/PHY.
Pedido: fechar os dois bloqueios (prioridade do kproc e o hook do `sched()`
ciente do LIFO) e mover o bring-up para um kproc.

### 89.1 `kprocpri()` (feito)

`port/proc.c` agora tem `kprocpri(nome, fn, arg, flags, pri)`: igual ao
`kproc()`, mas com a prioridade gravada **antes** do `ready()`.  O `kproc()`
virou uma chamada com `PriNormal`.  Mudar `up->pri` depois do `ready()`
(como na primeira tentativa) deixa o `occupied`/runq inconsistente e o
boot trava depois do bring-up.

### 89.2 O hook do `sched()` ciente do LIFO (feito e **revertido**)

Implementei o modelo do §69.4: `Wsave.wsorig` (offset 88) guarda o
`WINDOWSTART` de origem; o save pula as janelas com o bit limpo (elas estao
na pilha LIFO), o switch deixa so' o bit 0 e a restauracao repoe `wsorig`
janela a janela, deixando as derramadas para o *fill* do hardware.

Resultado: **nao ficou estavel** -- com o hook novo o proprio caminho raso
(o `blocktest` do round 75, wb=4) passou a falhar (`blocktest FALHOU`,
depois `fault nivel 64`).  Descobri tambem que **o hook nao pode imprimir**:
um `intrputs`/`snprint` de diagnostico dentro dele corrompia o estado (era
o que derrubava o cenario com varios processos).  O hook foi **revertido**
para a versao validada do round 75; o `wsorig` fica no Wsave (setado, nao
usado) para a proxima rodada.

### 89.3 O bring-up no kproc: init funciona, scheduler morre depois

Com `kprocpri("wifi", ..., PriLock)` + `wifi_noblock` (ninguem bloqueia
durante o init/start; o `_semphr_take` do `pp_create_task` devolve 0 como no
boot) o bring-up **roda inteiro no kproc**:

* `esp_wifi_init_internal -> 0x0`, 27 slots (15/16/29 novos), sem fault;
* `set_mode` ok e o `start` chega no mesmo ponto do QEMU (`event_post` ->
  `chm_init` -> `pll_cal` com a PHY falsa) -- no QEMU;
* a ppTask nasce no init e, no modo normal (sem noblock), bloqueia de
  verdade (o handshake `_semphr_take` a wb=10 foi observado).

**Mas**: quando o kproc do bring-up termina e chama `sleep`, o sistema
inteiro para (sem fault, sem beat) -- com `kprocpri`, com espera por
`tsleep` em vez de `wakeup`, e com o `blocktest` desligado.  O suspeito e' o
primeiro `sched()`/hook depois do bring-up (a ppTask nova) ou o
`runproc()` sem fila; nao deu tempo de fechar.  Por isso a imagem
**confiavel** continua com o bring-up no boot.

### 89.4 Imagem experimental (diagnostico)

`out/flash-wific-kp.bin`: bring-up no kproc (`PriLock` + `noblock`), shell
+ `WIFI=3 WIFIPHY=1`.  No silencio o log mostra **ate' onde o `start` vai**
dentro do kproc (que e' o dado decisivo: o PHY/MAC real passa ou nao do
`chm_set_current_channel`), mesmo que o sistema pare depois do bring-up.

### 89.5 Artefatos (round 77)

| artefato | bytes | sha256 |
|---|---:|---|
| `out/flash-wific.bin` (confiavel: bring-up no boot) | 16.777.216 | `b45804fe732192e4230378da4010466ed881428ee112fecbdcd73f22a1f3129e` |
| `out/flash-wific-tr.bin` (idem + `WIFITRACE=1`) | 16.777.216 | `708afb9f71f9d002cf48ee4a109496d6bdb13ffb4179fb76fa196c6c41bf36eb` |
| `out/flash-wific-qemu.bin` (`WIFIPHY=0`) | 16.777.216 | `766cd44093177eb9a955051de16aef5d1abe951aaeea630f809bd35aaa6fa215` |
| `out/flash-wific-kp.bin` (**experimental**: bring-up no kproc) | 16.777.216 | `b1563b0102d5405a861b575f1415a156ab1aef32654b3fb66d64f5db5c66a2e4` |

QEMU: `out/wific-qemu.log` (seguro: init, blocktest, ppTask bloqueia/acorda,
shell) e `out/wific-kp-phy2-qemu.log` (kproc: init + set_mode + start ate'
o `pll_cal` da PHY falsa).

### 89.6 Round 78: kproc + `WIFITRACE` (para o silencio)

O resultado da `flash-wific-kp.bin` no silencio parou no mesmo ponto, mas sem
o traco nao da' para saber se passou do `chm_init`.  A imagem
**`out/flash-wific-kp-tr.bin`** = bring-up no kproc + `WIFITRACE=1` responde
isso: o emissor do traco agora imprime tambem durante o bring-up (gate em
`wifi_noblock`, nao em `up == nil`), entao as linhas `> 1/57/21/22/59`
aparecem mesmo com o init rodando no kproc.

No QEMU (`WIFIPHY=2`) a sequencia do start no kproc e' a mesma do boot:
`45` -> `1` (`_env_is_chip`) -> `57` -> `21/22` -> `59` (`_timer_setfn`) x2
-> silencio.  `out/wific-kp-tr-phy2-qemu.log` (222 linhas `[t]`).

### 89.7 Round 79: perfil de PC (`WIFIPROF`)

Pedido do round 78: amostrar `epc`/`ur->pc` no tick enquanto o bring-up
roda no kproc, com anel e despejo quando ele nao volta.

* **`wifi/wifiprof.c`** (novo): anel de 512 PCs (5,12 s a 100 Hz).  O
  `clockintr` chama `wifi_prof_tick(ur)` (sob `#ifdef WIFI` + flag
  `wifi_prof_on`, entao o custo fora do build de perfil e' um teste).
  O bring-up chama `wifi_prof_start()`/`wifi_prof_stop()` (`#ifdef
  WIFIPROF`).
* **Watchdog**: 5 s depois do inicio, se o bring-up nao terminou, o
  proprio ISR despeja (com `intrputs`, seguro no ISR): nº de amostras, PC
  atual, `wb`, histograma de 4 KB (top 10) e as ultimas 10 amostras.
* **Sonda de registradores**: o despejo imprime `0x60033d14` (o handshake
  em que o `hal_init` gira), `SYSCON WIFI_CLK_EN` (0x60026014) e
  `WIFI_RST_EN` (0x60026018) -- para ver se o clock/reset estao certos no
  silencio.
* Build: `WIFIPROF=1` (flag no Makefile/IMGCONF), `wifi/wifiprof.o` na
  `WIFI_OBJ`.

**Resultado no QEMU (`WIFIPHY=2`, kproc+trace+prof):** 500 amostras,
`487` no bucket `0x4202d000`, PC atual `0x4202d6ae`, `wb=14`.  Decodificando:

```
4202d6a9: memw
4202d6ac: l32i.n a3, a2, 0
4202d6ae: bbci a3, 0, 4202d6a9      ; gira enquanto o bit 0 for 0
```

com `a2 = 0x60033d14` (escrito com bit 1 antes).  Ou seja: **o `hal_init`
espera um handshake de hardware no registrador 0x60033d14 do MAC**; no
QEMU ele le 0 (nao modelado) e gira para sempre.  No silencio o despejo
do `flash-wific-kp-prof.bin` dira' se o mesmo acontece (bit 0 nunca sobe)
e a sonda mostrara' `clk_en`/`rst_en`.

Suspeita a investigar se o bit nao subir no silencio: o `hal_init` roda
antes do `mac_txrx_init` e espera o MAC sair de um estado de reset/halt;
nossos `_wifi_reset_mac` (pulso em `WIFI_RST_EN`) e `_wifi_clock_enable`
(`WIFI_CLK_EN |= 0x78078F`, igual ao `wifi_module_enable` do IDF-S3)
podem nao ser suficientes -- falta ver o valor real dos registradores.

**Imagem**: `out/flash-wific-kp-prof.bin` = bring-up no kproc +
`WIFITRACE=1` + `WIFIPROF=1` (shell + `WIFI=3 WIFIPHY=1`).  Log do QEMU:
`out/wific-kp-prof-phy2-qemu.log`.

### 89.8 Round 80: o perfil no silencio — mesma parada do QEMU

Perfil do `flash-wific-kp-prof.bin` (20336497) no silencio:

```
[wifi] prof: 500 amostras, pc=4202dc34 wb=14, fora=0x2
[wifi] prof:   4202d000  419
[wifi] prof: reg 60033d14=0 clk_en=fffce7bf rst_en=0
[wifi] prof:   ult 4202dc36 (x6)
```

Decodificando no `kernel.elf` **daquela imagem** (app `a6ca9b93`, que eu
reproduzi exatamente com o mesmo build):

```
4202dc1c <hal_init>:            ; libpp/hal_mac.o
4202dc24: memw
4202dc27: l32i.n  a3, a2, 0     ; a2 = 0x60033d14
4202dc29: or      a3, a3, a8    ; a8 = 2  -> liga o bit 1
4202dc2f: s32i.n  a3, a2, 0
4202dc31: memw
4202dc34: l32i.n  a3, a2, 0     ; <-- PC no silencio
4202dc36: bbci    a3, 0, 4202dc31   ; gira enquanto o bit 0 = 0
```

Ou seja: **o silencio para no MESMO laco do QEMU** (`hal_init+0x18/0x1a`);
a diferenca de endereco (0x4202dc34 vs 0x4202d6ae) e' so' o build (o
`hal_init` muda de offset entre imagens -- `nm` confirma `hal_init` em
0x4202dc1c nesta).

`clk_en = 0xfffce7bf`: e' o default do registrador (`0xfffce030`) **com os
nossos bits** (`| 0x78078F`) -- `0xfffce7bf & 0x78078f = 0x78078f`, isto e',
**todos os bits de clock WiFi/BT que o IDF liga estao ligados**.  Nao e'
clock.

`0x60033d14 = 0`: o blob escreveu bit 1 e le 0 -- o handshake do MAC nao
responde (nem retem o bit 1).  Hipoteses: (a) o registrador e'
write-only/self-clearing e o bit 0 ("pronto") depende do MAC sair de um
estado que nunca sai; (b) o bloco do MAC nao esta' respondendo (leitura 0
em tudo).

**Imagem nova**: `out/flash-wific-kp-prof2.bin` = kproc + traco + perfil,
com **janelas do bloco do MAC** no despejo (`0x60033d08`, `0x60033d1c`,
`0x60033c2c`, `0x60033000`, `0x60033400`) e **dois despejos** (5 s e 10 s).
Se todas as janelas lerem 0 no silencio, o bloco esta' morto (clock/power
do modem); se lerem valores, o problema e' so' o 0xd14.

## 90. Round 86: o console no vidro (`/dis/vt.dis`) — o VT como modo principal

Diretriz do dono: "UART não serve (é só leitura para mim). Quero boot →
terminal no vidro".  A Mesa deixa de ser o padrão e vira um comando; o
primeiro pixel é um console de texto que roda o `sh` de verdade.

### 90.1 O que é

`/dis/vt.dis` (fonte em `inferno-os/appl/vt/vt.b`, ~1.6 KB de fonte, 34 KB
de `.dis`).  Com `INITMOD=/dis/vt.dis` o boot cai num VT de 66x17 células
de 6x13 px lógicos (12x26 físicos), com:

- **régua de 16 px**: ícone de teclado (alvo), `vt`, marcador de rolagem
  `↑N`, relógio de parede (HH:MM) e bateria (`percent=`) quando existem;
- **corpo de texto** L0/L3, sem cinza, com cursor estático de 2 px;
- **teclado virtual pt-BR** 12x4 de 32x32 px lógicos (6,9 mm, alvo do
  design): letras + acentos, camada 123/abc, ⇧, del, espaço, retorno, ↑/↓
  (rolagem), `|`, `>`, `/`, `-`, `.`;
- **scrollback** de 512 linhas visuais, por swipe vertical (24 px), pelos
  botões físicos GPIO5/6 e pelas setas do teclado; a régua mostra quanto se
  voltou;
- **`sh -i` sobre dois pipes** (ver 90.2); `mesa` e `wm` digitados no
  prompt entregam o vidro a `/dis/mesa.dis` / `/dis/wm/wm.dis`.

### 90.2 O shell e o bug do `argv[0]`

O `sh` roda num kproc deste Prog, com fd 0 no cano de leitura e fd 1/2 no
de escrita (`sys->pipe`, depois `sys->dup`), o mesmo modelo de um VM/kprocs
que o terminal da Mesa já provou.  O VT guarda uma cópia de `/dev/cons`
antes do `dup` e nunca mais usa 0/1/2.

`sh->init(nil, "-i" :: nil)` **não** é interativo: o `sh` consome o
primeiro argv como nome do programa, então `-i` virava a flag de *login* e
o modo interativo era decidido por `isconsole(fd 0)` — falso num pipe.  O
prompt não aparecia e o shell respondia com um `system()` por linha.  A
chamada correta é `"sh" :: "-i" :: nil`: o nome do programa é `sh`, o `-i`
entra no laço de opções e força `Context.INTERACTIVE` mesmo com fd 0 num
cano.  Daí em diante o `sh` imprime `; ` no fd 2 (que é a saída) e o VT
faz eco e edição de linha localmente.

Detalhe: o `pctl(FORKFD/FORKNS)` que o `sh` faz é por Prog (cada `spawn`
cria um Prog com Osenv copiado), então os pipes do VT não são afetados.

### 90.3 Fontes: zero arquivos, glifos embutidos

O renderer não usa `Font.open`, `.font` nem `.pack`.  O `vt.dis` carrega
124 células de 6x13 (ASCII 32..126, acentos latinos maiúsculos e
minúsculos do pt-BR, `·`, ↑ e ↓) — extraídas de `fonts/misc/latin1.6x13`
no build e embutidas como 1612 inteiros, uma linha de 6 bits por célula.
No init elas viram 6 bytes por linha (0 = tinta, 250 = papel); cada linha
de texto é composta num buffer de 400x13 em Limbo e escrita com **um**
`writepixels` (GREY8).  A régua é um buffer de 400x16 e o teclado um de
384x128.  Nada de compose, camadas ou bandas: o desenho vai direto para a
imagem da tela.

Custo no boot: **zero aberturas de fonte**.  Aberturas de arquivo do VT no
boot: 3 do `Display.allocate` (`/dev/draw/new`, `data`, `refresh`), 1
`/dev/cons`, 1 `/dev/time`, 1 `/dev/battery`, 1 `/dis/sh.dis`, 1
`/dev/pointer`, 1 `/dev/buttonsinfo`, 1 `/dev/buttons` (se houver
botoeira) e 1 `/dev/keyboard` → **10–11** (mais o que o próprio `sh` abre:
o seu arquivo de wait e `$Env`).

### 90.4 Boot até o prompt

QEMU (máquina ociosa, flags de entrega), relógio do kernel:

```
perf: boot/2 proc=467182 (+19484) epd0=591616 (+124434) epd=693837 (+102221) ...
perf: boot/3 ink1=788316 (+56511) ink1=2663310 ... ref1=2795925
vt: console em 2240ms (pipes+sh=120ms; sh -i, 0 fontes)
```

- `dis0` = 732 ms; primeiro pixel do VT = 788 ms (+56 ms de init: buffers
  de pixel + primeira régua/corpo); **prompt = 2,21 s**.
- Dos ~1,45 s entre o primeiro pixel e o prompt: ~120 ms são os pipes, os
  `dup` e o `load` do `sh.dis`; o resto (~1,3 s) é o init do `sh` no QEMU
  (carregar os módulos, o `waitfd`, o `runfile`).
- Rodando 3 QEMUs juntos o prompt escorregou para 2,9 s — o número bom é
  o da máquina ociosa.

No silício os números do dono dão `app=191 psram=129 clock=49 rootfs=72
epd=911` ms (≈1,35 s até o fim do epd).  Com o corte do 90.5 (‑0,3 a
‑0,55 s no default conservador), o init do VT (~0,1–0,3 s, sem abrir
fonte) e o start do `sh` (pipes + 3 `dup` + `load` do `sh.dis` + os ~6
syscalls do init do `sh`, a ~0,16 s por handoff a 160 MHz), a **estimativa
é 2 a 3 s** até o prompt -- e o start do `sh` já é a maior fatia.  É o
próximo degrau: carregar o `sh` durante o primeiro frame ou um builtin
mínimo no lugar dele no boot; medir no vidro.

### 90.5 O `epd init` medido e cortado

`epdinit()` ganhou uma linha por etapa (medida com o próprio SYSTIMER que
ele calibra), impressa no fim, depois de todas as medições:

```
epd: init clock=... tab=... pwr=... pins=... probe=... soft=... spi=... total=... delayus=...
```

QEMU, antes → default → `EPDFAST=1`:

| etapa | antes | default | EPDFAST=1 |
|---|---:|---:|---:|
| clock (calibração) | 2 445 us | 31 us | 32 us |
| tabelas | 99 | 102 | 116 |
| trilhos (`PWRMS`) | 2 120 | 2 517 | 610 |
| pinos | 341 | 347 | 152 |
| probe (resets+BUSY) | 49 400 | 40 912 | 20 654 |
| softinit | 30 748 | **20** | 21 |
| spi2 (autoteste) | 18 182 | 18 183 | 19 554 |
| **total** | **100 890** | **62 081** | **41 107** |

O que mudou (default, sem knob):

1. **Calibração**: `delay(100)` virou `delay(1)`.  A unidade já sai da
   primeira amostra; 100 unidades de espera eram 100 ms no silício (375 ms
   numa unidade com o laço antigo) para refinar um número que não precisa.
2. **BUSY ocioso**: eram 200 amostras de `delay(2)` = **400 unidades** de
   `delay()` (400 ms a 1 ms/unidade, 1,5 s na unidade antiga) e era o maior
   custo do init inteiro.  Agora são 20 amostras de `delay(1)` = 20
   unidades; o nível depois do reset é estável em microssegundos e a janela
   só protege contra um painel que acorde o BUSY depois (a detecção do
   SSD2677 continua: nível alto já na primeira leitura).
3. **softinit duplicado**: o `epdinit` rodava reset + SW reset + dois FILLs
   e o **primeiro refresh rodava a mesma sequência 100 ms depois**.  O
   `epdinit` não roda mais o softinit (`EPDINITSOFT=1` restaura); o painel
   sobe no primeiro refresh, com o frame já desenhado — é também o "subir o
   painel o mais tarde possível".
4. `EPDFAST=1` (knob, testar no vidro): trilhos 20 unidades em vez de
   `PWRMS`=100, pinos 2 em vez de 10, resets 5+5 ms em vez de 10+10 ms,
   janela do BUSY 10 amostras.

Unidades de `delay()` no init: **612 antes, 132 no default, 34 com
EPDFAST=1**.  A unidade medida é impressa (`delay(1)=...`), então a
estimativa no silício é `unidades x unidade + os waits reais` (resets
20 ms cada, SW reset 10 ms, FILLs do primeiro refresh): a 1 ms/unidade,
~712 ms antes → ~180 ms default → ~55 ms com EPDFAST; a 0,5 ms/unidade,
~406 → ~106 → ~37 ms.  O QEMU confirma a proporção (‑38% default, ‑59%
com EPDFAST); o valor absoluto do silício só o vidro confirma.

Não muda: níveis L0..L3 (o frame da Mesa continua com o mesmo hash
`5b1a4a2c…`), o parcial mono e o `nchg=0` (o epd continua pulando o
refresh sem mudança).

### 90.6 Refresh

Texto é L0 sobre L3: cada tecla compõe só a linha corrente (um
`writepixels` de 400x13) e o epd manda um parcial mono de ~50 px mudados;
abrir o teclado muda ~7 500 px e ainda cabe no parcial.  O `nchg=0` é
pulado pelo epd (a VT só redesenha quando algo mudou; a saída do `sh` é
coalescida numa janela de 400 ms).  A limpeza periódica (5 parciais de
texto) continua sendo do `epd.c`.

### 90.7 Handoff `mesa` / `wm`

`mesa` ou `wm` digitados no prompt não vão para o `sh`: o VT carrega o
módulo (`load App`), devolve fd 1/2 ao console (os prints do app vão para
o UART, onde o campo os vê), para de desenhar e de consumir entrada e
chama o `init` do app num kproc.  O `/dev/pointer` do kernel é uma fila de
estado (todos os leitores acordam com o mesmo evento), então o handoff não
rouba toques; os botões físicos são fila de consumo único e podem perder
até um evento no handoff.  A Mesa sobe inteira no QEMU (screenshot
`out/vt-mesa.png`).

### 90.8 Testes (QEMU) e o frame da Mesa

Roteiro do teclado virtual (coordenadas de 400x240; cada tecla 32x32,
centro em `(24+32c, 128+32r)`, espaço em `(136,224)`, retorno em
`(296,224)`):

```
CLICKS="200,120;280,160;56,160;136,224;280,192;88,160;248,128;56,160;296,224" \
  CLICKAT=13 TAPGAP=1.4 CLICKHOLD=0.2 POSTCLICK=12 \
  HEADLESS=1 SHOT=out/vt-ls.png ./scripts/run-qemu-display.sh out/flash-vt.bin
```

digita `ls /dis` e a listagem aparece no vidro.  `cat /dev/time`,
`echo oi > /tmp/x` e `cat /tmp/x` foram validados no mesmo roteiro (o log
`out/vt-scenario.log` tem os `vt: submit`/`out[...]` de uma build de
sonda).  O `mesa` sobe a interface (ver 90.7).  O frame de referência da
Mesa com o mesmo kernel/rootfs: `out/mesa-check.png` =
`5b1a4a2c5ba209ba9df084acd14ef2614c025b05d9b3323c47a5301c93ceaf38`.

Screenshots: `out/vt-prompt.png` (prompt inicial), `out/vt-ls.png` (saída
do `ls`), `out/vt-kbd.png` (teclado aberto com `cat /dev/time` digitado),
`out/vt-scroll.png` (rolagem com `↑12` na régua), `out/vt-mesa.png`.

### 90.9 O bug dos mount points (clone limpo)

Os diretórios vazios do rootimg (`dev`, `prog`, `chan`, `env`,
`mnt/mesa`, `tmp`, `data`) não existem num clone (git não guarda
diretório vazio).  `make rootfs` num clone limpo gerava um FS sem `/dev`:
o boot logava `bind err: '/dev' file does not exist` e o
`Display.allocate` falhava (`/dev/draw/new` não existia) — o console subia
sem tela.  O alvo `rootfs` agora recria os mount points antes do
`mkroot.py`; é o que permite `make rootfs && make image` num clone
limpo, que é o caminho que o `vt.dis` (novo arquivo em `rootimg/dis`)
exige.

### 90.10 O que fica aberto

- **Swipe de dedo real**: o código está lá (24 px, `scrollby`), mas o
  QEMU só testou a rolagem pelas setas do teclado (o lançador só injeta
  toque, não arrasto).  Testar no vidro.
- **^C / matar comando**: o `sh` está sobre um cano, sem disciplina de
  terminal; não há como mandar sinal.  Um `kill` do comando exigiria o pid
  no `#p` e mataria o Prog inteiro (o `sh` divide o Prog com o VT).
- **`wm` do VT**: a Mesa foi testada; o `wm` usa o mesmo caminho mas não
  foi validado no QEMU.
- **EPDFAST=1 e os resets de 5 ms**: só o vidro confirma que o painel
  sobe limpo; o default conservador é o da imagem entregue.
- **Fonte**: o conjunto embutido cobre ASCII + latim-1 acentuado + `·` +
  setas; qualquer outro rune (emoji, cirílico, `…`) sai como `?`.  Para
  ampliar, basta acrescentar células em `glyphpixels()` e no
  `glyphslot()`.

## 91. Round 87 (P0): power-up do modem e `phy_wifi_enable_set` antes do `hal_init`

O estudo do NuttX (§`docs/nuttx-wifi-ble.md`, commit `95977b7`) mostrou
duas coisas que o IDF (e o NuttX, que compila o mesmo `phy_init.c`) faz e
o nosso bring-up não fazia.  Esta rodada implementa as duas e põe uma
sonda nos registradores que decidem a questão, para **uma** rodada de
silício.

### 91.1 O que faltava

1. **`esp_wifi_power_domain_on()`** (alias de
   `esp_wifi_bt_power_domain_on()`, `phy_init.c:476`, alias na `:1279`) é
   chamado pelo `esp_wifi_init()` **antes** do `esp_wifi_init_internal`.
   Ele tira o domínio do modem de PD/ISO e pulsa o reset do modem
   (`MODEM_RESET_FIELD_WHEN_PU = 0x2A1F`).  O nosso init ia direto ao
   blob; o único power-up era o do `_phy_enable`, que roda **no meio** do
   init (o blob chama o slot 53).  Ou seja: o `hal_init` (libpp) começava
   a escrever no bloco do MAC antes de o domínio ter sido ligado como o
   IDF liga.
2. **`phy_wifi_enable_set(1)`**: o adapter (`esp32s3_wifi_adapter.c:1953`)
   faz `esp_phy_enable(PHY_MODEM_WIFI)` e **depois**
   `phy_wifi_enable_set(1)`.  O nosso `_phy_enable` fazia só o
   `register_chipv7_phy` (o miolo do `esp_phy_enable`).  No S3 o
   `phy_wifi_enable_set` liga o BIT(1) do `SYSCON_WIFI_BB_CFG`
   (`0x6002600c`) — a porta do baseband do WiFi.

As duas coisas ficam *antes* do `hal_init` na ordem do programa, que é
onde o silêncio para (o laço em `0x60033d14`).

### 91.2 A sequência do power-up (`wifi/wifi.c`)

`wifi_power_domain_on()`, chamada em `wifishiminit()` logo antes do
`esp_wifi_init_internal` (só em `WIFI>=2`), com os valores do IDF 5.5.6:

```c
RTC_CNTL_DIG_PWC  (0x60008090) &= ~(1<<17);   /* WIFI_FORCE_PD   */
microdelay(10);                               /* esp_rom_delay_us(10) */
WIFI_CLK_EN       (0x60026014) |= 0x78078F;   /* wifi+bt common */
WIFI_RST_EN       (0x60026018) |= 0x2A1F;     /* MODEM_RESET_FIELD_WHEN_PU */
WIFI_RST_EN       (0x60026018) &= ~0x2A1F;
RTC_CNTL_DIG_ISO  (0x60008094) &= ~(1<<28);   /* WIFI_FORCE_ISO  */
```

Detalhes que valem registro:

* **não há espera entre o set e o clear do reset** no IDF/NuttX; o único
  `delay` da sequência é o de 10 µs depois do `DIG_PWC`.  O
  `microdelay(1)` deste port vale ~3,75 µs a 80 MHz (`clock.c`), então
  `microdelay(10)` é ≥ 10 µs (o `esp_rom_delay_us(10)` é o mínimo).
* **o clock comum fica ligado**.  O IDF o desliga no fim porque o
  `wifi_bt_common_module_enable/disable` é refcounted; aqui não há
  refcount e o `_phy_enable` já depende dele.
* a leitura de volta sai numa linha só:
  `wifi: power_domain_on pwc=… iso=… rst=… clk=…`.  No silício o
  esperado é `pwc` com bit 17 = 0, bit 18 = 1 e bit 30 = 0 (≈
  `0x41000`), `iso` com bit 28 = 0, `rst` com os bits `0x2A1F` em 0 e
  `clk` = `0xfffce7bf` (o default `0xfffce030` com `0x78078F` — o mesmo
  valor medido no silêncio do round 80).

O `_phy_enable` continua fazendo o power-up de novo (é o que já
funcionava: a PHY calibra, `register_chipv7_phy -> 1`); a sequência é
idempotente.

**Correção de valor**: o `MODEM_RESET` do `osi.c` era `0x2b0f`, que tem o
BIT(8) (que não é reset nenhum) no lugar do BIT(4) (`BTMAC_RST`).  O
valor do `MODEM_RESET_FIELD_WHEN_PU` (`syscon_reg.h:219`) é **`0x2a1f`**
(BB|FE|MAC|BTBB|BTMAC|RW_BTMAC|RW_BTMAC_REG|BTBB_REG), e é esse que os
dois pulsos usam agora.

### 91.3 `_phy_enable`: `phy_wifi_enable_set(1)`

Em `osi_phy_enable()`, depois do `register_chipv7_phy`:

```c
memset(a, 0, sizeof a);
a[0] = 1;
wifi_callw((void*)phy_wifi_enable_set, a);   /* ABI windowed */
wifi_osi_log("phy: phy_wifi_enable_set(1)");
```

e `phy_wifi_enable_set(0)` no `osi_phy_disable()`.

O símbolo **já estava no pull** (`libphy/phy_reg.o`, 46 B: read-modify-
write do `0x6002600c`) mas **não estava no `kernel.elf`**: o
`--gc-sections` descartava a seção porque nenhum objeto nosso a
referenciava (o `phy_init.o` referenciava, mas o `.text` dele não era
puxado por ninguém).  A referência nova resolve as duas coisas (chamada
e link).  `nm` na imagem entregue: `phy_wifi_enable_set` em
`0x42094444`.

### 91.4 A sonda: antes e depois da janela de 5 s

`wifi_probe_dump(tag)` (`wifi/wifi.c`) imprime duas linhas com os oito
registradores, via `intrputs` (sem lock, serve no boot **e** no ISR):

| registrador | endereço | o que diz |
|---|---|---|
| `RTC_CNTL_DIG_PWC` | `0x60008090` | bit 17 `WIFI_FORCE_PD` (0), bit 18 `WIFI_FORCE_PU` (1), bit 30 `WIFI_PD_EN` (0) |
| `RTC_CNTL_DIG_ISO` | `0x60008094` | bit 28 `WIFI_FORCE_ISO` (0) |
| `SYSCON_WIFI_RST_EN` | `0x60026018` | os bits `0x2A1F` do pulso, depois dele, em 0 |
| `SYSCON_WIFI_CLK_EN` | `0x60026014` | `0x78078F` presente |
| MAC `0x60033c00` | | "MAC enable/disable" (bits 4..7; é o que o `WIFIKICK` mexia) |
| MAC `0x60033d04` | | dentro da janela do handshake |
| WDEV `0x6003507c` | | `WDEV_RND`: se **muda** entre leituras, o WDEV responde; se fica 0, a janela do MAC não responde |
| MAC `0x60033d14` | | o handshake em que o `hal_init` gira (bit 1 = pedido, bit 0 = pronto) |

Pontos de chamada (todos com tag no console):

* `pos-powerup` — logo depois da sequência do §91.2;
* `pos-init` — depois do `esp_wifi_init_internal`;
* `pre-setmode` / `pre-start` — em volta do `set_mode` e antes do
  `esp_wifi_start` (**é esta a última fotografia no caso de silêncio**);
* `pos-start` / `fim` — se o start voltar;
* `pos-boot` — no `wifi_afterboot()`, com scheduler/tick/ppTask vivos;
* `depois5s` / `depois10s` — no despejo do `WIFIPROF` (o dump de 5 s/10 s
  que já existia ganhou a sonda; as janelas do MAC e o teste de escrita
  do `0xd14` continuam).

### 91.5 `WIFIINT`: por que as interrupções precisam ser abertas no start

O dump de 5 s é feito **pelo ISR do tick**.  O bring-up roda no `main()`,
antes do `schedinit()`, com `INTLEVEL=15` (o `splhi()` do boot): o tick
**não roda**, então no contexto de boot o despejo nunca sairia.  (No
round 80 ele saía porque o bring-up rodava num kproc; esse caminho ficou
experimental e não é o da imagem confiável — §89.3.)

`WIFIINT=1` abre as interrupções **só em volta do `esp_wifi_start`**:

```c
ps = spllo();
r = wifi_callw(esp_wifi_start, a);
splx(ps);
```

Neste ponto do boot a única linha ligada no `INTENABLE` é a do clock
(`intrinit()` zera, `clockinit()` liga uma), e o blob só arma MAC/BB por
`_set_intr`/`_ints_on` — o traço mostra que ele **não chega lá antes do
`hal_init`** (os slots 2/4/5 não aparecem no `start`).  Se o start
voltar, o PS original é reposto e o boot segue mascarado como sempre.

O risco conhecido: se o power-up funcionar e o start chegar ao
`mac_txrx_init`/`_ints_on`, a ISR do MAC pode disparar no meio do start
(no IDF é o normal — o start roda numa task com interrupções abertas —
mas neste port o caminho ISR→blob ainda não foi exercitado no silício).
Por isso a imagem sem `WIFIINT` também vai junto (§91.6): se o log parar
com um fault depois das linhas novas, é só gravar a outra.

### 91.6 O que o QEMU validou

| build | resultado |
|---|---|
| **sem `WIFI`** (`make image INITMOD=/dis/sh.dis`) | zero linhas `wifi:`; prompt; 8232 KB livres (`out/wifi-p0-qemu-default.log`) |
| `WIFI=3 WIFIPHY=0 WIFIPROF=1 WIFITRACE=1 WIFIINT=1` | prompt; `power_domain_on` + sondas; 25 slots no fim do init; Fase C: ppTask bloqueia/acorda, 27 slots, blocktest ok; 8200 KB livres (`out/wifi-p0-qemu-phy0.log`) |
| `WIFI=3 WIFIPHY=2 WIFIPROF=1 WIFITRACE=1 WIFIINT=1` | reproduz a parada de sempre no `hal_init` (o QEMU não modela `0x60033d14`), **sem fault**, e agora com o despejo de 5 s: `500 amostras, pc=420323d6 wb=7`, bucket `0x42032000` (454), `probe depois5s` e `depois10s` (`out/wifi-p0-qemu-phy2.log`) |

O `pc=0x420323d6` é `hal_init+0x1a` (`hal_init` em `0x420323bc` nesta
imagem): o mesmo laço `l32i.n a3, a2, 0` / `bbci a3, 0, ...` do round 80.
Ou seja, **o QEMU confirma que (a) a sequência nova roda, (b) o caminho
da PHY falsa pula o `register_chipv7_phy` inteiro e por isso a linha
`phy: phy_wifi_enable_set(1)` só aparece com `WIFIPHY=1` (silício), e
(c) com `WIFIINT` o despejo de 5 s sai com o sistema "parado"** — que é
exatamente o que se quer no silêncio.

### 91.7 A imagem de silício

```
cd inferno-os/os/esp32s3
make image INITMOD=/dis/sh.dis WIFI=3 WIFIPHY=1 WIFIPROF=1 WIFITRACE=1 WIFIINT=1
cd ../../..
ELF=inferno-os/os/esp32s3/kernel.elf ./scripts/mkflash.sh \
	inferno-os/os/esp32s3/kernel.bin out/flash-wifi-p0.bin \
	inferno-os/os/esp32s3/rootfs.img
```

| artefato | bytes | sha256 |
|---|---:|---|
| `out/flash-wifi-p0.bin` (16 MB, shell + `WIFI=3 WIFIPHY=1` + sonda + `WIFITRACE` + `WIFIPROF` + `WIFIINT`) | 16.777.216 | `d3078c790f4cf66577675a461935941ee6a2668405adacde452a808178dc2c94` |
| app da `flash-wifi-p0.bin` | 805.648 | `7cbba7ed8724b912b52b422a740936ee8c067ec467fcac3292cc2795aae4c727` |
| `out/flash-wifi-p0-noint.bin` (idem, **sem** `WIFIINT`: fallback) | 16.777.216 | `ad66ae42e904cb8788a921a0314c407bfb8dda8f0e8b72fc6c631eaf81e91856` |
| app da `flash-wifi-p0-noint.bin` | 805.552 | `73ea8981fe491177b6a9d3e80f4ff85955510f0644250309e74ce0005891d983` |

`ckimage.py` ok nas duas (entry `0x4037800c`, 5 segmentos, checksum e
sha256 do app, `.iram`/`.irom` batendo com o ELF).  O FS embutido é o do
`rootfs.img` desta árvore no momento do build (639.248 B, 176 qids,
`mkflash` confere magic/soma) — o `INITMOD` é `/dis/sh.dis`, então o FS
do VT não muda nada no teste.

Símbolos desta imagem (para decodificar o log do silício):

```
hal_init            420323bc   (o laço que trava: +0x1a = 420323d6)
wifi_probe_dump     42012434
esp_wifi_start      420141f8
chm_init            4202d31c
register_chipv7_phy 4203d010
phy_wifi_enable_set 42094444
clockintr           4200c540   (o ISR que despeja com WIFIPROF)
```

### 91.8 O que olhar no silício

Gravar `out/flash-wifi-p0.bin` e capturar o console até parar:

```
./scripts/flash.sh out/flash-wifi-p0.bin /dev/cu.usbmodem...
```

| o que aparece | leitura |
|---|---|
| `wifi: power_domain_on pwc=… iso=… rst=… clk=…` com pwc bit17=0/bit18=1, iso bit28=0, rst sem `0x2A1F`, clk `0xfffce7bf` | a sequência nova escreveu e o registrador aceitou (é a prova que faltava) |
| `wifi: [t] < 61` e **slots/`[t]` novos depois dele** | passou do `hal_init` → era o power-up/`phy_wifi_enable_set`; seguir para o scan |
| para no mesmo laço, e depois de 5 s: `[wifi] prof: 500 amostras, pc=… wb=…` + `wifi: probe depois5s …` e `depois10s …` | continua girando; as sondas dizem **por quê**: `rnd` mudando = WDEV responde (janela do MAC gated); `rnd` fixo = o bloco do MAC não responde; `pwc`/`iso`/`rst` dizem se o domínio ficou ligado |
| `wifi: esp_wifi_start -> 0x0` + `[wifi] prof: bring-up terminou, sem despejo` + `probe pos-start` | o start voltou (o caso melhor) |
| `5` no LFT/poll ou fault | mandar o log inteiro |

Se o log parar com um fault **depois** de linhas `[t]` novas, gravar
`out/flash-wifi-p0-noint.bin` na mesma sessão: é a mesma imagem sem as
interrupções abertas no start (era o comportamento de todos os rounds
anteriores).

### 91.9 Memória

| | app | `.irom` | `.dramro` | `.bss` |
|---|---:|---:|---:|---:|
| árvore atual, `WIFI=3 WIFIPHY=1` (antes deste round) | 802.000 | 636.350 | 79.520 | 133.908 |
| + este round (sem `WIFITRACE`/`WIFIPROF`/`WIFIINT`) | 802.848 | 636.910 | 79.816 | 133.908 |
| imagem entregue (+ trace + prof + `WIFIINT`) | 805.648 | 639.342 | 80.176 | 135.964 |

O delta do round é **+848 B** de app (power-up + sondas + `phy_wifi_enable_set`);
o resto (`+2.800 B` de app, `+2.056 B` de `.bss`, quase todo o anel de
512 PCs) é a instrumentação que já existia e só entra ligada.  A árvore
já estava ~34 KB acima do §87.8 por rounds posteriores (epd/vt/proc), não
por esta rodada.

### 91.10 O que fica aberto

- **O `chm_init` e os `ets_timer`**: mesmo passando o `hal_init`, o
  `start` ainda arma dois `ets_timer` no `chm_init` e eles só disparam se
  houver um kproc de timer rodando — no contexto de boot não há
  scheduler.  Ou seja: o power-up pode levar o start adiante e parar no
  ponto do §88.1 (timers).  O caminho do bring-up num kproc (§89.3)
  resolveria a parte dos timers, mas o scheduler morria **depois** do
  bring-up; fechar isso é o próximo round, não este.
- **`WIFIINT` no caminho de sucesso**: se o start voltar com as
  interrupções abertas, o `splx(ps)` as fecha de novo; nada foi medido no
  silício sobre a ISR do MAC disparando durante o start (no QEMU ela não
  dispara porque o MAC não é modelado).  Se der fault, a `-noint` está
  pronta.
- **`phy_bbpll_en_usb(true)`**: o `esp_phy_load_cal_and_init` do IDF faz
  esse passo antes do `register_chipv7_phy` (`CONFIG_ESP_PHY_ENABLE_USB`).
  A PHY já calibra sem ele; fica anotado para o round em que o rádio
  precisar de USB/PHY mais fina.
