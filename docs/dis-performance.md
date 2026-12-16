# Dis: performance do interpretador no port ESP32-S3

> **English summary — the body of this document is in Portuguese.** It is the
> cost-model study and QEMU measurement log of the Dis interpreter on the S3
> (2026-11-29); this summary is the reference for its verdict and numbers.
>
> **What it is.** A line-by-line cost model of `vmachine()`/`xec()`, the decode
> table and the heap, plus measurements with a new `DISPROF` instrumentation
> (off by default) and a Limbo micro-benchmark (`appl/bench/bench.b`, run by
> [`scripts/bench.sh`](../scripts/bench.sh)).
>
> **What it decides.** The GC gate counts scheduling slices, not instructions:
> one collection every 256 slices ≈ 524k Dis instructions, and `memlow()` is
> unreachable. The whole Mesa boot is ~166k Dis instructions; a tap's compose
> is ~2.7k, so wall time is in C (`memdraw`/Tk), flash and the panel, not in the
> interpreter. `sys->print` cost is the 115200-baud UART, not the handoff. No
> Xtensa JIT is possible here (4 KB IRAM, no MPU/`segflush`) — *superseded:
> PSRAM is executable through the instruction-bus alias and the JIT now
> exists, see [`dis-jit.md`](dis-jit.md).* Priorities:
> measure silicon first, then peephole superinstructions, hot decode modes,
> code/metadata in DRAM, allocator fast paths, and fewer RPCs.
>
> **What remains open.** The proposal list (P2–P8) is documented, not
> implemented; the silicon benchmark still has to confirm the QEMU rates.
>
> Sessão de pesquisa/análise (não implementa nada no `dis.c` de produção).
Todos os números abaixo saíram de: (a) **medição no QEMU** com o kernel
instrumentado (`DISPROF`, ver §7), (b) **contagem estática** de instruções
Xtensa no `kernel.elf` (objdump), (c) os logs de silício que já estão no
`docs/port-plan.md`. Cada tabela diz de onde veio.

Arquivos analisados: `inferno-os/os/port/dis.c` (escalonador e
`vmachine()`), `libinterp/xec.c` (laço e as ~180 operações),
`libinterp/dec.c` (256 funções de decodificação, geradas por
`decgen.c`), `libinterp/optab.h` (tabela de opcodes),
`include/interp.h`/`isa.h` (estruturas `REG`, `Inst`, `Heap`),
`libinterp/gc.c`, `libinterp/heap.c`, `os/port/alloc.c`.

---

## 0. Resumo: o que os números mudam na decisão

Três medições derrubam premissas que estavam no plano:

1. **O portão do GC não conta instruções, conta fatias (`quanta`).**
   O `gccounter++` do `vmachine()` está *fora* do `r->xec(r)`, então
   ele anda uma vez por fatia de `PQUANTA=2048` instruções. Com
   `(++gccounter&0xFF)==0`, o `rungc()` roda **1 vez a cada 256 fatias =
   1 vez a cada 524.288 instruções de Dis**, não a cada 256 instruções.
   Medido: 53,8 M de instruções de Dis → **105 varreduras** completas do
   heap (e 428 blocos no heap), ou seja ~0,001 inspeção de bloco por
   instrução. **O GC não é o custo do Limbo em regime de CPU**; o que
   sobrou de caro é a *alocação* (refcount + pool) e o *despacho*.
   (O comentário do `dis.c` deste port fala "1 a cada 256 passos"; o
   InferNode documenta o mesmo laço como "every 256 scheduling rounds" —
   é isso: 256 fatias.)

2. **A Mesa executa ~166 mil instruções de Dis no boot inteiro**
   (init + fontes + imagem + YAML + primeiro frame + um toque), medido no
   QEMU com o contador do `xec()`. O compose de um toque é **~2,7 mil
   instruções de Dis** e 110 ms de parede (QEMU): o tempo está no
   `memdraw`/`Tk` (C), no flush e no refresh do painel, **não** no
   interpretador. A estimativa de "~100k instruções/s" do plano veio de
   dividir tempo de parede (que inclui I/O, flash, refresh) por uma
   contagem de instruções *suposta*; a contagem real é muito menor e a
   taxa real é muito maior (ver §3.6).

3. **`sys->print` não custa 325 ms: custa o UART.** Uma linha de ~50
   bytes leva ~4,25 ms no QEMU e o mesmo no silício, porque
   `uartputc()` espera a FIFO a 115200 baud (87 µs/byte, laço ocupado —
   `os/esp32s3/uart.c:66`). O `release()/acquire()` em si é da ordem de
   microssegundos: 2.000 `sys->millisec()` (cada um com handoff) em
   <10 ms no QEMU. Os "325 ms por print" do `port-plan §77.6` eram
   **contenção** (o `lateinit` queimando `delay()` de 10 ms em laço e o
   rearme do touch), já removida no round 82 — o número precisa ser
   re-medido no silício com o `bench.dis` (§7), não herdado.

Consequência para prioridades: **otimizar o interpretador rende pouco no
tempo de parede da Mesa** (ele é minoria), mas (a) é barato e previsível,
(b) vale para qualquer carga Limbo de verdade (parsers, terminal, jogos),
e (c) o modelo de custo abaixo mostra onde estão 40-70% do trabalho por
instrução — o que também explica por que o JIT do InferNode rende 8-14x
onde rende.

### Top-5 ações (detalhe em §5)

| # | Ação | Ganho estimado | Risco | Esforço |
|---|---|---|---|---|
| 1 | Medir o silício com `bench.dis` (substituir as estimativas por números) | — (habilita o resto) | nenhum | 1 h |
| 2 | *Superinstruções* por peephole no load: `jmp+blew`, `indw+addw`, `lenc+indc`, `frame+mcall` | 15-25% das instruções de Dis executadas | médio (reescreve código no load) | 2-3 d |
| 3 | Despacho: especializar os 8 modos de endereçamento quentes (tirar a chamada ao `dec[]`) | 5-10% | baixo | 2-4 h |
| 4 | Mover `prog` (Inst*) e o `MP` de módulos para DRAM/IRAM e o `R` para `.data` fixo | 5-15% no silício (cache miss), ~0 no QEMU | baixo | 1 d |
| 5 | Cortar trabalho no lado C (draw/Tk) e no número de RPCs — é onde o tempo da Mesa está de fato | 10-40% do compose | baixo | varia |

---

## 1. Como o Dis executa neste port

### 1.1 O laço

`libinterp/xec.c:1696` (`xec()`), chamado uma vez por fatia pelo
`vmachine()`:

```c
R = p->R;                       /* cópia de 60 B do Prog para o global R */
R.MP = R.M->MP;
R.IC = p->quanta;               /* 2048 */
...
else do {
        dec[R.PC->add]();       /* 1a chamada indireta: decodifica operandos */
        op = R.PC->op;
        R.PC++;
        optab[op]();            /* 2a chamada indireta: executa */
} while(--R.IC != 0);
p->R = R;
```

Ou seja: **já é "threaded code"**, mas com **duas chamadas indiretas por
instrução** e o estado da VM num **global** (`REG R`, 60 bytes, em
`.bss`/DRAM), não em registradores. Não há `switch`, não há *computed
goto*, e não há JIT (`comp-xtensa.c` não existe; `m->compiled` é sempre 0
porque `cflag` é 0 — `libinterp/load.c:511`).

### 1.2 O decode (`dec.c`)

256 funções geradas (`decgen.c`), uma por combinação de 8 bits do campo
`add` do `Inst`: 3 bits para o destino, 3 para a origem, 2 para o
operando do meio (`ARM`). Cada uma faz 1-3 somas de ponteiro e grava
`R.s`, `R.d`, `R.m`. Exemplos (contagem Xtensa em §2):

| `add` | função | o que faz | Mesa |
|---|---|---|---|
| `0x8a` | `D8A` | `s=FP+ind; d=&d.imm; m=FP+reg` | 15,9% |
| `0x09` | `D09` | `s=FP+ind; d=FP+ind; m=d` | 13,7% |
| `0x11` | `D11` | `s=&s.imm; d=FP+ind; m=d` | 13,3% |
| `0x89` | `D89` | `s=FP+ind; d=FP+ind; m=FP+reg` | 12,2% |
| `0x1a` | `D1A` | `d=&d.imm; m=d` (é o `jmp`) | 11,2% |
| `0x4a` | `D4A` | `s=FP+ind; d=&d.imm; m=&R.t` | 6,2% |
| `0x92` | `D92` | `s=&s.imm; d=&d.imm; m=FP+reg` | 6,1% |
| `0x0d` | `D0D` | `s=FP+ind; d=DIND(FP,d)` (duplo indireto) | 4,1% |

Os 8 cobrem **82%** das instruções da Mesa e 96% do `bench.dis`.

### 1.3 O opcode (`optab.h`)

256 ponteiros de função, um por `op` (0..`MAXDIS`), com as ~120 operações
em `xec.c` e as de string/canal/lista em `string.c`/`alt.c`/`xec.c`.
`optab[IECLR]` é um slot vazio.

### 1.4 O estado

`REG R` é **global** (definido em `xec.c:7`). Toda função `OP()` lê
`R.s`/`R.d`/`R.m` da memória e o laço recarrega `R.PC` a cada instrução
(o GCC não mantém `R.PC` num registrador entre as duas chamadas porque
qualquer `OP` pode mexer em `R`). Cada acesso é um `l32r` (literal pool)
+ `l32i` — barato em DRAM quente, mas é *trabalho*: 2 cargas de `R.PC`,
2 cargas de tabela, 2 `callx0`, 1 store de `R.PC`, 4 instruções de
`R.IC`... 18 instruções Xtensa por instrução de Dis **só de despacho**
(§2).

### 1.5 Fatias, escalonamento e o portão do GC

`vmachine()` (`os/port/dis.c:1037`):

```c
if(tready(nil) == 0) { execatidle(); sleep(&isched.irend, tready, 0); }
if(isched.vmq != nil && (isched.runhd == nil || ++cycles > 2)) { iyield(); ... }
r = isched.runhd;
if(r != nil) {
        FPrestore(&o->fpu);  r->xec(r);  FPsave(&o->fpu);   /* 2048 instruções */
        ... rodízio da fila ...
        gccounter++;
        if((gccounter & 0xFF) == 0 || memlow()) { ... rungc(isched.head); ... }
}
```

Pontos que importam:

* **`gccounter` anda por fatia**, não por instrução (ver §0.1). O `rungc`
  daqui é a única coleta em regime de CPU; o resto drena no
  `execatidle()` (GC ocioso), que roda até `gccolor+3` épocas sempre que
  não há nada para rodar.
* `memlow()` (`os/port/alloc.c:93`) é `heapmem->cursize > maxsize/2`, e
  `maxsize` foi setado com `conf.npage*BY2PG` ≈ 8 MB (`main.c:63`), então
  o gatilho só dispara com ~4 MB de heap — a Mesa usa **87 KB** (o
  `beat` imprime `mem=87KB/428`). **`memlow()` é inalcançável na
  prática**: não existe coleta por pressão de memória neste port.
* `PQUANTA=2048` (`interp.h`) e `quanta` do GC = 50..750 blocos por
  passagem, adaptativo pela fração de lixo (`gc.c:366`).
* `execatidle()` chama `rungc` em laço **sem verificar se o heap mudou**:
  num aparelho ocioso isso roda 3 épocas a cada acordar. É trabalho de
  CPU/PSRAM/bateria jogado fora (ver `docs/gc-options.md`, G3).

### 1.6 Sem compilador nativo

`load.c:511`: `compile()` só é chamado com `cflag` (opção `-c`) ou
`MUSTCOMPILE`. `cflag=0` neste port e não existe `comp-xtensa.c`; pior,
o `compile()` do port é um **stub que devolve `nil`** (`stubs.c:255`), então
um módulo com `MUSTCOMPILE` nem carrega ("compiler required"). Todo
Limbo é interpretado. Um JIT para Xtensa seria um `comp-xtensa.c` novo
(~2000 linhas nos moldes de `comp-arm.c`) + `das-xtensa.c` +
`segflush()` (o S3 não tem MPU para W^X; teria que executar de IRAM, que
tem 4 KB de trampolim — **inviável** neste port, ver §6).

---

## 2. Modelo de custo (estático, `objdump` do `kernel.elf`)

Contagem de instruções Xtensa por função (sem dados, sem padding;
`-Os`, ABI `call0`). Fonte: `xtensa-esp32s3-elf-objdump -d kernel.elf`,
corte por símbolo.

| função | instr. | papel |
|---|---|---|
| laço do `xec()` | **18** | por instrução de Dis: 2 `l32r` + 2 `addx4` + 2 `l32i` + 2 `callx0`, `R.PC` load/store, `op`/`add` load, `R.IC` (4) |
| `D11` | 11 | decode (s=imm, d=FP) |
| `D1A` | 7 | decode do `jmp` |
| `D92` | 11 | decode (branch com imediato) |
| `D8A` | 12 | decode (branch) |
| `D09` | 11 | decode (FP/FP) |
| `D89` | 13 | decode (FP/FP/FP+reg) |
| `D4A` | 14 | decode (branch c/ imediato) |
| `D0D` | 15 | decode (duplo indireto) |
| `D24` | 17 | decode (duplo indireto MP/MP) |
| `addw` `subw` `andw` `xorw` `blew` `bnew` | 9 | ALU/branch |
| `movw` / `lea` / `jmp` | 7 / 5 / 5 | movimento |
| `lenc` | 12 | `len s` |
| `indw` | 26 | `a[i]` (int) |
| `indb` | 28 | `b[i]` (byte) |
| `movp` | 31 | mover ponteiro (refcount + barreira) |
| `indc` | 37 | `s[i]` (string, ascii/rune) |
| `new` | 23 | `ref T` → `nheap` |
| `nheap` | 35 | aloca `Heap`+payload |
| `poolalloc` | **228** | *melhor caminho* do alocador (BST + split) |
| `destroy` | 63 | refcount-- + `t->free` + `poolfree` |
| `poolfree` | 95 | devolve ao pool (coalesce) |
| `frame` | 39 | abrir frame |
| `call` | 13 | chamada intra-módulo |
| `mcall` | **91** | chamada inter-módulo (valida `Modlink`, refcount) |
| `ret` | 48 | retorno (fecha frame, `freeptrs`, `destroy(M)`) |
| `newa` | 51 | `array[n] of T` |
| `stringcmp` | 74 | `beqc`/`bnec` |
| `insc` | **140** | concatenação de string |

Custo por instrução de Dis executada, somando as três partes:

| instrução típica | despacho | decode | op | **total** |
|---|---|---|---|---|
| `addw` (D09, 13,7% Mesa) | 18 | 11 | 9 | **38** |
| `blew` (D8A, 15,9%) | 18 | 12 | 9 | **39** |
| `movp` (D89, 12,2%) | 18 | 13 | 31 | **62** |
| `lenc` (D11, 13,3%) | 18 | 11 | 12 | **41** |
| `indc` (D0D/D24) | 18 | 15 | 37 | **70** |
| `jmp` (D1A, 11,2%) | 18 | 7 | 5 | **30** |
| `mcall` | 18 | 13 | 91 | **122** |
| `new` | 18 | 11 | 23+35+228 | **315** |

Duas leituras:

* **O despacho (18) + decode (7-15) é 25-33 instruções de 38-70** nas
  operações simples — 40-70% do trabalho. É exatamente por isso que o JIT
  do InferNode rende 14-36x em laço e só 2,8x em chamada de função.
* **Alocar é caríssimo**: `new` ≈ 315 instruções Xtensa (≈ 8x um `addw`),
  e um `array` (`newa`) idem + `memset`. Isso bate com a medição do
  `bench.dis`: cada `ref` custa **~28 instruções de Dis equivalentes** em
  tempo (§3.7). `poolalloc` sozinho (228) é maior que o laço inteiro.

Estas contagens são estáticas: no silício há ainda *cache miss* de
PSRAM (o `Inst` mora no heap do Dis, na PSRAM; ver §4.6) e o custo de
`l32r`/literal pool. No QEMU não há modelo de cache, então as razões
entre operações valem, os valores absolutos não.

---

## 3. Medições no QEMU

### 3.1 O instrumento

`DISPROF=1` (novo, desligado por default; ver §7) conta no laço do
`xec()`:

* `dispro_total`, `dispro_op[256]`, `dispro_add[256]`: total, opcode e
  modo de endereçamento por instrução (2-3 instruções Xtensa de custo,
  ~1-3%);
* `DISPAIR=1`: matriz 17x17 de pares (op anterior, op atual) entre os 16
  opcodes mais quentes (`hotidx[256]`, 4 instruções);
* `dis.c` imprime uma linha por segundo com `MACHP(0)->ticks` (10 ms) e
  despeja o histograma uma vez: no `progexit()` do primeiro prog (fim de
  um benchmark) ou aos `DISPROFMS` de uptime.

Limite conhecido: **o QEMU não modela PSRAM nem cache** e o relógio
virtual do QEMU é tempo de parede do host, então as taxas absolutas são
"instruções de Dis por segundo de emulação neste Mac" (5,3-5,6 M/s em
laço nesta medição, mas o relógio é o do host: ver a nota de variância em
§3.2). Servem para **comparar A/B** e para **contar instruções**, não
para prever o silício.

### 3.2 `bench.dis` (QEMU, escala 10; 53,8 M de instruções)

| teste | n | tempo | taxa | observação |
|---|---|---|---|---|
| arith (add/xor/branch) | 2.000.000 | 1.810 ms | 1.104 k iter/s | ~4,9 instr/iter |
| call (`addone`) | 2.000.000 | 1.480 ms | 1.351 k/s | ~4 instr/call |
| index (`a[i&255]++`) | 2.000.000 | 2.990 ms | 668 k/s | 2 `indw` + 2 `andw` |
| bytes (`b[i&255]=`) | 2.000.000 | 2.590 ms | 772 k/s | `indb`+`cvtwb` |
| obj (`ref Item`) | 200.000 | 1.040 ms | 192 k/s | **5,2 µs cada** |
| alloc (`array[100] of byte`) | 200.000 | 1.130 ms | 176 k/s | **5,7 µs cada** |
| bigalloc (`array[4096]`) | 5.000 | 30 ms | 166 k/s | 6 µs cada |
| str (`sprint("%d-%d")`) | 200.000 | 2.160 ms | 92 k/s | **10,8 µs cada** |
| gc (ciclo `c.next=c`) | 40.000 | 150 ms | 266 k/s | 3,8 µs cada |
| syscall (`millisec`) | 2.000 | <10 ms | >200 k/s | **<5 µs cada** |
| print (linha de ~20 B) | 80 | 230 ms | 347 linhas/s | **2,9 ms/linha** |
| spawn + canal | 1.000 | 150 ms | 6,6 k/s | **150 µs cada** |

Taxa de instruções nas janelas: **5,3-5,6 M/s** em laço puro,
**1,5-1,9 M/s** em alocação/string, **0,8-1,2 M/s** em print/spawn.
Atenção: o QEMU sem `-icount` usa o relógio do **host**, então as taxas
absolutas variam 20-25% com a carga da máquina (a primeira medição desta
sessão deu 4,2-4,4 M/s no mesmo binário); **as contagens de instruções
são determinísticas** (53.852.222 nas duas). Compare A/B sempre no mesmo
momento, e use as contagens, não as taxas, para julgar uma mudança.

### 3.3 Mix de opcodes (o que otimizar)

`bench.dis` (sintético, laço). Os percentuais são os mesmos em qualquer
escala (a escala 10, `DISPROF`, dá 53,85 M e o mesmo mix; a 16,16 M é da
execução com `DISPAIR`, que é a que conta os pares):

| opcode | % | par seguinte mais comum | % |
|---|---|---|---|
| `addw` | 27,5 | `addw→jmp` | 16,0 |
| `jmp` | 16,0 | `jmp→blew` | 16,0 |
| `blew` | 16,0 | `addw→addw` | 11,1 |
| `andw` | 14,8 | `blew→andw` | 7,4 |
| `indw` | 7,4 | `andw→indw` | 7,4 |
| `indb` | 4,4 | `indw→addw` | 3,7 |
| `cvtwb` | 4,1 | `blew→addw` | 3,7 |
| `xorw` | 3,7 | `blew→xorw` | 3,7 |
| `movp` | 2,2 | | |
| `new`/`newa`/`lea`/`mcall`/`frame` | 0,3 cada | | |

`mesa.dis` no QEMU (o workload que interessa) — total **166.015**:

| opcode | % | por quê |
|---|---|---|
| `bnew` | 13,2 | comparação de `!=` em laço (buscas, UTF-8) |
| `addw` | 12,3 | |
| `jmp` | 11,2 | fecho de laço |
| **`lenc`** (`len s`) | **11,0** | varredura de string |
| **`indc`** (`s[i]`) | **9,1** | varredura de string char a char |
| `blew` | 8,4 | |
| `movp` | 5,7 | |
| `movw` | 4,8 | |
| `beqw` | 3,4 | |
| `bltw` | 2,8 | |
| `lea`, `bgew`, `subw`, `indw`, `mulw`, `indb` | 1,1-1,7 | |

Três coisas saltam:

1. **Controle de fluxo (`jmp`+`bnew`+`blew`+`beqw`+`bltw`+`bgew`) = 40%
   das instruções** da Mesa. O par `jmp→blew` do `bench` (16%) é o fecho
   de laço do codegen do Limbo: **dois despachos para fechar um laço**.
2. **String = 20%** (`lenc`+`indc`), e são as operações mais caras por
   instrução depois de `mcall` (`indc`=37, `lenc`=12 Xtensa). O padrão
   `for(i=0; i<len s; i++) c := s[i]` aparece em YAML, layout de texto e
   contagem de runes — e cada `len s`/`s[i]` é um despacho completo.
3. `mcall`/`frame`/`ret` são só 1,4% na Mesa (o trabalho pesado está em
   C, via `runt`), mas custam 91/39/48 instruções quando aparecem — é o
   que limita o ganho do JIT (Fibonacci 3x).

### 3.4 Modos de endereçamento

Mesa: `8a` 15,9%, `09` 13,7%, `11` 13,3%, `89` 12,2%, `1a` 11,2%, `4a`
6,2%, `92` 6,1%, `0d` 4,1% → **82,7% nos 8 primeiros** de 256.
`bench`: `11` 20,5%, `91` 18,5%, `92` 16,0%, `1a` 16,0%, `89` 11,1%,
`0d` 5,2%, `09` 4,5%, `6d` 3,7% → 96%.

Isso é o que justifica a proposta P3 (§5): especializar 8-9 funções de
decode, não as 256.

### 3.5 A Mesa, em instruções

| fase | instruções de Dis (QEMU) | tempo de parede (QEMU) |
|---|---|---|
| boot inteiro (load do módulo + libs + fontes + imagem + YAML + 1º frame) | **~111 k** (até t=2,09 s) | 1,09 s até o 1º print |
| resto até o 1º toque (refresh do painel, `epd: r#1 total=2.199.229us`) | ~63 k | 35 s (idle esperando o painel) |
| compose de um toque | **~2,7 k** | 110 ms (`papel=0 regua=30 ficha=40 lombada=0` + commit 70 ms) |
| compose do 1º frame | ~? (dentro dos 111 k) | 50 ms |

Ou seja: o compose do toque gasta **2,7 mil instruções de Dis em 110 ms**
— 40 µs por instrução de Dis. Não é o interpretador: é `Tk`/`memdraw`
(C), o `flush` (que marca *dirty* e acorda o `epd`) e o refresh.

No silício o `port-plan §82.5` mediu `compose ≈ 1,5 s` por toque (e
11,4 s no primeiro frame, contaminado pelo `lateinit`). Se a fração de
instruções de Dis for a mesma, o interpretador explica **no máximo
dezenas de ms** desses 1,5 s; o resto é C + PSRAM + flash + painel.
**Isso precisa ser medido, não estimado** — é o item 1 do top-5.

### 3.6 O que os números derrubam

* **"~100k instruções/s no silício"**: a taxa de *instruções de Dis por
  segundo de CPU* é outra coisa. No QEMU, 5,3-5,6 M/s; no silício, com
  ~40-70 instruções Xtensa por instrução de Dis (§2), 160 MHz e CPI
  1,5-3, o teto teórico é **0,8-2,8 M/s**; descontando 1-2 *cache misses*
  de PSRAM por instrução (§4.6), o realista fica em **0,3-1 M/s**. Ou
  seja: 100k/s é pessimista por 3-10x; o número exato só sai medindo
  (P1). O de 100k/s mede *tempo de parede com I/O*, não CPU de Limbo.
  A diferença importa: com 166 k instruções no boot, 100 k/s dariam
  1,7 s de CPU; 800 k/s dão 0,2 s.
* **"325 ms por `sys->print`"**: ver §0.3. Custo real = UART
  (87 µs/byte) + formatação; handoff é µs.
* **"o GC come o Limbo"**: ver §0.1. 105 varreduras em 53,8 M de
  instruções. O que come é `poolalloc`/`destroy` por objeto.

### 3.7 Custo de alocação e de syscall (o que sobrou de caro)

Referência: uma iteração do laço `arith` = 0,905 µs ≈ **4,9 instruções
de Dis** (≈ 0,18 µs por instrução de Dis neste QEMU).

| operação | QEMU | × iteração de laço | ≈ instruções de Dis |
|---|---|---|---|
| `ref T` (objeto pequeno) | 5,2 µs | 5,7x | **~28** |
| `array[100] of byte` | 5,7 µs | 6,2x | **~30** |
| `array[4096] of byte` | 6 µs | 6,6x | ~32 |
| `sprint("%d-%d")` | 10,8 µs | 11,9x | **~58** |
| `sys->print` (linha curta) | 2,9 ms | 3.200x | ~15.700 (UART) |
| `sys->millisec()` (handoff) | <5 µs | <5,5x | <27 |
| `spawn`+canal (1 volta) | 150 µs | 166x | **~800** |

Alocação custa o tempo de ~28-30 instruções de Dis cada — um laço de UI
que aloca um `ref`/`array` por item gasta **mais no alocador do que na
lógica**. (A contagem estática de §2 diz `new` ≈ 315 instruções Xtensa =
8x um `addw`; a diferença de 3x mostra que no QEMU o caminho do
`poolalloc`/`destroy` é proporcionalmente mais caro do que a estimativa
estática — no silício, com PSRAM, a alocação tende a ser ainda pior, não
melhor.) `spawn` custa ~800 (cria `Prog`, `newstack` de 8 KB, entrada na
fila) — caro para "1 spawn por evento", aceitável para "1 por prog".

---

## 4. Caminhos quentes do `vmachine()` — um a um

### 4.1 Despacho (o laço do `xec`)

18 instruções Xtensa por instrução, duas `callx0`. O que dá para fazer,
em ordem de ganho/esforço:

* **(P3) Especializar o decode** para os 8-9 modos quentes, com o corpo
  inline antes do `switch` (não uma cadeia de `if`: usar
  `switch(add){case 0x8a: ...; break; ...default: dec[add]();}` e deixar
  o GCC montar a tabela de saltos). Economiza 1 `callx0` + `ret` +
  ~2 instruções de prólogo por instrução nos 82% quentes: **~4-6
  instruções de ~40 = 10-15% do tempo de despacho**, 5-10% do total.
  Risco baixo: é movimento de código, sem mudar semântica; teste = mesmo
  checksum do `bench.dis` e mesmo hash de frame da Mesa.
* **(P2) Superinstruções** (§4.2) atacam o problema de verdade: 40% das
  instruções da Mesa são controle de fluxo de 1-2 instruções úteis.
* **Cache de decodificação** (pré-computar `R.s/R.d/R.m` no load e
  guardar offsets em vez de índices) não paga: o decode já é 1 soma;
  quem paga é a chamada, e a chamada não some sem fusão.

### 4.2 `XSRC`/`XDST` (o decode) e superinstruções

Os pares medidos (§3.3) que valem fusão, com a contagem de instruções
que cada fusão elimina:

| par | % (bench) | ganho por fusão | comentário |
|---|---|---|---|
| `jmp → blew` | 16,0 | 1 despacho + 1 decode (30 instr.) | fecho de laço: `blew` já pode pular direto para o alvo do `jmp` |
| `andw → indw` | 7,4 | 1 despacho + decode (~29) | `a[i & mask]`, se a máscara for constante |
| `indw → addw` | 3,7 | 1 despacho + decode | `a[i] + k` / `a[i]++` |
| `lenc → indc` | (Mesa ~9%) | 1 despacho | `for(i<len s) s[i]` — `lenc` vira operando do `indc` |
| `frame → mcall` | (Mesa) | 1 despacho | sequência de chamada; `mcall` já recebe o frame |
| `addw → addw` | 11,1 | 1 despacho | `i++; s += ...` — pouco ganho real, evitar |

O caminho de implementação de menor risco: **peephole no load**
(`libinterp/load.c`, depois de decodificar as instruções e antes de
`m->prog` ficar read-only), reescrevendo pares em opcodes novos
(`MAXDIS` tem folga: os opcodes vão até ~175 de 255) ou em
`Inst` sintéticos que o `optab` conhece. Cuidados:

* `Inst` tem 12 bytes e o `PC` é índice no array: reescrever *no lugar*
  (sem mudar o tamanho) é o mais seguro; fusões que precisam de espaço
  exigem um novo array e o remapeamento de `Inst*` (saltos guardam
  `Inst*` em `Adr.d` quando `d.imm` foi resolvido — ver `load.c`).
* `Module.prog` é compartilhado por todas as instâncias (`Modlink`);
  o peephole tem que ser idempotente e acontecer uma vez por módulo.
* Módulos com `MUSTCOMPILE`/compilados não podem ser tocados.
* Teste: `bench.dis` (checksums), Mesa (hash de frame `hi=/lo=`),
  `sh` (comandos), e um módulo com `case`/`alt`/exceções.

Ganho estimado: 15-25% das instruções executadas (não 15-25% do tempo de
parede da Mesa, que é dominado por C).

### 4.3 `TYPE`/`TDESC` (`R.M->type[...]`, `Type*`)

`new`/`newa`/`frame`/`mframe` fazem `R.M->type[W(s)]` (uma carga em
`Module`, em DRAM) e `heap()` faz `t->ref++` (uma escrita na `Type`, que
é compartilhada e portanto *cache line disputada* entre todos os
objetos do mesmo tipo). Duas observações:

* `Type.ref++` em toda alocação **é** uma barreira de escrita: impõe uma
  linha de cache quente por tipo. Não dá para remover sem mudar o
  contrato de refcount de `Type`; dá para *adiar* (contar por módulo e
  liberar em bloco), mas o risco não compensa para 3% das instruções.
* `frame`/`mframe` fazem `initmem()` (zera ponteiros pelo mapa de bits)
  a cada chamada; `ret` faz `freeptrs()` + `freeptrs(f, f->t)` mesmo quando
  `t->np==0` (checagem barata). Em chamada quente, `frame`=39 e `ret`=48
  instruções — é o "Fibonacci 3x" do JIT. Uma fusão `frame+call` (P2)
  e um `initmem` inline para `np<=2` valem ~10-20 instruções por chamada.

### 4.4 `mcall` / `movtmp`

`mcall` (91 instruções) valida `Modlink`, faz `h->ref++`, troca `R.M` e
`R.MP`, e no caminho `runt` (chamada a C) monta/desmonta o frame. É a
operação mais cara que não aloca. Otimizações seguras:

* a checagem `if(ml == H) error(exModule);` e o `if(ml->prog == nil)`
  já são baratos; o caro é `h->ref++` (barreira) + `Setmark`;
* `R.IC = 1` quando `f->mr->compiled != R.M->compiled` nunca dispara
  (sempre 0): 2 cargas por `mcall` que dá para condicionar a
  `#ifdef COMPILED`/`m->compiled` global;
* `mcall` para função C (`runt`) faz `destroy(f->t)` indireto; o caminho
  quente da Mesa passa por aqui em ~1,4% das instruções.

`movtmp` (`xec.c:1658`) é o *mover* de canal com tipo: `incmem` (varre o
mapa de bits, `Setmark` em cada ponteiro) + `freeptrs` + `memmove`. É o
que faz `send`/`recv` de estruturas custarem caro. Para 1-2 ponteiros dá
para especializar (`mov1`/`mov2`) e evitar o laço do mapa.

### 4.5 `new`/`newz`/`newcm`

`new` = `heap(t)` → `poolalloc` (228) + `initmem`; `newz` = +`memset`;
`newcm` = `dtype()` (malloc de `Type`!) + `newc` + `freetype` — criar
canal de tipo composto **aloca um `Type` novo a cada `newcm`**, o que é
caro e fragmenta. Para a Mesa (canais de `ref`/`string`, que são
`newcp`/`newcw`) não é quente; para Limbo genérico é.

O ganho grande em alocação não é micro-otimizar `new`: é **bump arena
para objetos jovens** (§`gc-options.md` G5): `poolalloc` é 228
instruções porque procura bloco livre numa árvore; um ponteiro que anda
custa ~10. Com 87 KB de heap em uso, uma arena de 64-128 KB na **DRAM**
(reservada fora do pool) cobriria quase todo objeto de UI e cortaria
~6-8 instruções de Dis equivalentes por alocação — 5-10% de um compose
que aloca muito.

### 4.6 PSRAM: o custo que o QEMU não mostra

O heap do Dis (e portanto `Module.prog`, os `Inst`, os frames, as
strings) está **todo na PSRAM** (`main.c:132`: banco 1 =
`PSRAM_POOL_BASE`). Cada `R.PC->add`, `->op`, `->s.ind`, `->d.ind` é um
acesso a `Inst` em PSRAM; um `Inst` tem 12 bytes, então 2-3 instruções
tocam a mesma linha (32 B) — mas **uma instrução de Dis custa 1-2
*misses* de cache** (o `Inst` e o dado do frame). Com PSRAM a 40 MHz
octal e linha de 32 B, um miss custa ~40-120 ciclos de CPU.

Duas ações de alto impacto e baixo risco (P4):

1. **Copiar `Module.prog` (o array de `Inst`) para DRAM** no load (é
   read-only depois do load, `len = nprog*12`; a Mesa tem 35 KB, o `sh`
   41 KB — cabe nos ~200 KB livres de DRAM). Isso tira 1 miss por
   instrução executada. O mesmo para `Module.type[]` (ponteiros) e para
   os `Type` de frame.
2. **`REG R` para uma posição fixa e alinhada** (já é global; só garantir
   que não compartilha linha com nada que escreva) — barato.

`Module.prog` é apontado por `Modlink.prog` (por instância) e por
`R.PC`; `load.c` aloca com `malloc` (pool do Dis). Trocar por
`xalloc`/DRAM exige um `free` correspondente em `unload()` e cuidado com
`m->prog` compartilhado. Teste: rodar `ls`/`sh`/Mesa e comparar hashes.

---

## 5. Propostas priorizadas

Legenda: **G** = ganho estimado (no tempo de *instruções de Dis*, salvo
nota), **R** = risco, **E** = esforço, **T** = como testar.

### P1. Medir o silício antes de otimizar (G: —, R: nenhum, E: 1 h)

`./scripts/bench.sh image` gera `out/flash-bench.bin`; gravar em 0x0 e
ler as 12 linhas. O que isso resolve:

* a taxa real de instruções de Dis (iter/s × instruções por iteração do
  §3.2) e portanto se o interpretador é 5% ou 50% do compose;
* o custo real de `sys->print` (a dúvida dos 325 ms);
* o custo real de alocação e de `spawn`;
* com `DISPROF=1` na mesma imagem, o mix de opcodes do *seu* workload.

### P2. Superinstruções por peephole no load (G: 15-25%, R: médio, E: 2-3 d)

Fusões, na ordem: `jmp+blew` (fecho de laço, 16% no bench), `lenc+indc`
(9% da Mesa), `frame+mcall`, `indw+addw`/`andw+indw` (índice constante).
Implementar como opcodes novos (`MAXDIS`→~185) **sem mudar o formato do
`.dis`** (o peephole roda no load, não no compilador), com um flag
`-DSUPEROP` para A/B. T: checksums do bench + hash de frame da Mesa +
suíte do `sh`; comparar `dispro_total` (tem que cair ~15-25% para o
mesmo trabalho).

### P3. Especializar o decode dos 8 modos quentes (G: 5-10%, R: baixo, E: 4 h)

`switch(R.PC->add)` com os corpos de `D11/D09/D8A/D89/D1A/D4A/D92/D0D`
inline e `default: dec[add]()`. Cuidado: `R.t` (modo `AXIMM`) tem que ser
copiado igual (`D4A` faz `R.t = (short)R.PC->reg; R.m = &R.t`). T: mesmo
`dispro_total` e mesmos resultados; medir a taxa no bench (esperado
+5-10%).

### P4. Mover código e metadados para DRAM (G: 5-15% no silício, R: baixo, E: 1 d)

`Module.prog` e `Module.type[]` em DRAM (uma cópia no load, `free` no
`unload`). Sem efeito no QEMU (não modela cache) — medir no silício.
T: `ls`, `sh`, Mesa, e `pctl` de memória; conferir `kernel.map` (DRAM
livre ~200 KB? `dram` tem 0x66000 = 408 KB e o `.bss` cresce).

### P5. Tirar o custo de alocação do caminho quente (G: 5-10% no compose, R: médio, E: 1 sem)

Arena *bump* para objetos pequenos e jovens, em DRAM, com o sweep do GC
ciente dela (`docs/gc-options.md` G5). Alternativa mais barata: cache de
blocos por tamanho (free-list por *size class*, 16/32/64/128 B) na frente
do `poolalloc` — corta a busca na árvore (228 instruções) para ~30.

### P6. Cortar instruções no lado Limbo da Mesa (G: 5-15% do compose, R: baixo, E: 1 d)

20% das instruções da Mesa são `len s`/`s[i]`. Padrões a trocar no
`mesa.b`/libs Limbo: guardar `len` em variável, usar `sys->tokenize` em
vez de varredura manual, trocar laço `for(i<len s)` por `for(i in s)`
se o compilador gerar menos despachos (medir com `DISPROF`), e evitar
`sprint` em laço (13 µs cada).

### P7. Menos RPCs e menos C no compose (G: 10-40% do compose, R: baixo, E: varia)

Aqui está o tempo de parede. Medir com `perfdraw` por fase
(`papel/regua/ficha/lombada`) e atacar: (a) uma chamada de draw por
frame em vez de N; (b) `memdraw` com `np==0`/fill em vez de `draw`
genérico; (c) não redesenhar o que não mudou (o `part` do epd já existe).

### P8. GC: o gate adaptativo e o GC ocioso (G: bateria/idle, R: baixo, E: 4 h)

`memlow()` é inalcançável (§1.5) e o `execatidle()` roda 3 épocas mesmo
com o heap parado. Ver `docs/gc-options.md` (G1/G2/G3), com o
`memlowpass()` do InferNode como referência.

### O que NÃO fazer

* ~~**JIT para Xtensa**~~ — **superado (2026-12-16)**: a premissa estava
  errada. A MMU do cache é compartilhada entre os barramentos de dados e
  de instruções, então a PSRAM já é executável pelo alias `0x42800000`,
  sem IRAM. O JIT existe agora: ver [`dis-jit.md`](dis-jit.md).
* **Trocar `dec[]` por uma cadeia de `if`**: 3-8 comparações custam mais
  que a `callx0`; só `switch` (tabela de saltos) ganha.
* **Mexer no formato do `.dis`/no `limbo`**: o compilador do host é
  binário de outra árvore (`../hostbuild/limbo`); qualquer mudança de
  formato quebra os `.dis` já gravados e o `rootfs.img`.
* **`mcall`/`ret` "inline"**: o ganho é real (91/48 instruções) mas
  envolve `Modlink`/`freeptrs`/exceções; é o lugar onde um bug custa
  caro (use-after-free de módulo).
* **Mover o heap para DRAM**: não cabe (408 KB de DRAM no total, o
  framebuffer já está na PSRAM de propósito).

---

## 6. O que é seguro mexer neste port (peculiaridades)

| peculiaridade | consequência para otimizar |
|---|---|
| ABI **`call0`** em todo o C (`-mabi=call0` no Makefile) | não há janela de registradores a preservar; `callx0` é barato (1 instrução) mas não inline. O `-mabi=windowed` só existe em `wtest.c` (teste do trap). **Não** mudar para windowed: o `trap.S` tem handlers testados para `call0`. |
| `psram_romcall` (trampolim para a ROM na IRAM) | qualquer função nova que a ROM chame tem que passar por ele; o `wintest` cobre 24 níveis. Não colocar código novo na IRAM sem contagem de espaço (4 KB). |
| **Sem FPU** (`FPinit` salva um `fpu` de mentira; `double` é software) | `REAL`/`SREAL` em Limbo custam ~10-50x; o compose não usa, mas `libdraw`/`libmath` usam `double` (fontes usam `sqrt`/`pow`?). Não propor nada que aumente uso de float. |
| cache de dados 64 KB, cache de instrução 32 KB, PSRAM 40 MHz | o que importa é *localidade*: `Inst` e frames na PSRAM são o custo escondido (§4.6). |
| heap do Dis = PSRAM (`heapmem`), `mainmem`/`imagmem` no mesmo `xalloc` | `memlow()`/`memusehigh()` comparam com `maxsize` de 8 MB e são inalcançáveis; qualquer proposta de GC tem que usar limite **real** (ex.: `heapmem->cursize > 2 MB` ou um teto de 4 MB). |
| 13-32 kprocs, `conf.nproc=32` | `release()`/`acquire()` pode criar um kproc `dis` novo (8 KB de pilha) se `idlevmq` estiver vazia: medir antes de assumir que syscall é barato sob carga. |
| GC varre o pool **por cabeçalho** (`B2NB`) | qualquer mudança no `poolalloc` (size class, arena) tem que manter `B2NB`/`B2LIMIT`/`MAGIC_*` consistentes, senão o `rungc` corrompe (já aconteceu, `port-plan §52`). |
| `keepbroken=1`, `execatidle` | um prog que quebra fica vivo; o GC ocioso continua rodando. |

---

## 7. Como reproduzir (receita)

Instrumentação (já no repo, **desligada por default**):

```sh
# xec.c conta (2-3 instruções por instrução de Dis), dis.c imprime
cd inferno-os/os/esp32s3
make image INITMOD=/dis/bench.dis DISPROF=1          # taxa + top-16 + modos
make image INITMOD=/dis/bench.dis DISPROF=1 DISPAIR=1  # + pares
make image INITMOD=/dis/mesa.dis DISPROF=1 MESATEST=1 DISPROFMS=12000
#   DISPROFNOEXIT=1  nao despeja no primeiro progexit (Mesa)
#   DISPROFMS=ms     quando despejar o histograma (default 20000)
```

O `Makefile` ganhou `DISPROF/DISPAIR/DISPROFMS/DISPROFNOEXIT` no
`IMGCONF`, e `../port/dis.o`/`libinterp/xec.o` dependem dele (sem isso um
`make image DISPROF=1` reusa os `.o` antigos — aconteceu na sessão).

Bench:

```sh
./scripts/bench.sh qemu 10 45    # compila appl/bench/bench.b, monta e roda
./scripts/bench.sh image 1       # out/flash-bench.bin para gravar em 0x0
```

Conferir que o binário ficou instrumentado:

```sh
NM=.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-nm
$NM inferno-os/os/esp32s3/kernel.elf | grep dispro   # tem que achar
```

Voltar ao kernel de produção: `rm -f libinterp/xec.o ../port/dis.o &&
make image` (o `DISPROF` sai do `CFLAGS`, mas o `make` não rastreia
`CFLAGS` sozinho).

## 8. Resultados brutos desta sessão

| log | o que tem |
|---|---|
| `out/bench-qemu-scale10.log` | bench escala 10 + DISPROF (53,85 M instr, mix, modos, taxa) |
| `out/bench-qemu.log` | idem, última execução (o `bench.sh` reescreve) |
| `out/mesa-prof-qemu.log` | Mesa + DISPROF (166 k instr, mix real, compose por tap) |
| `out/qemu-bench-base.log` | bench escala 1, kernel sem instrumentação (baseline) |
| `out/check-default-boot.log` | kernel default (sem DISPROF) bootando até o prompt |

Números de silício citados: `docs/port-plan.md` §77.6 (prints), §82.4-82.5
(compose, boot), §61.9/§77.10 (o que ficou aberto).
