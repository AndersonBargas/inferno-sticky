# Dis JIT para Xtensa (ESP32-S3)

> **English summary — the body of this document is in Portuguese.**
>
> **What it is.** A Dis-to-Xtensa compiler (`libinterp/comp-xtensa.c`), a
> port of upstream `comp-arm.c`, that compiles each module when it loads.
> Generated code lives in PSRAM and runs at the instruction-bus alias of the
> same pages (`os/esp32s3/jitmem.c`); the cache MMU is shared by both buses,
> so no IRAM is needed. This replaces the old verdict in
> `dis-performance.md` ("no JIT possible: 4 KB of IRAM").
>
> **How to use it.** On by default since 2026-12-16. `make image JIT=0`
> boots interpreted; `echo 0 > /dev/jit` / `echo 1 > /dev/jit` switch it
> at run time for the modules loaded afterwards (`2` also prints each module,
> its size and compile time, and where a compiled module raised an error).
>
> **What it gives.** With QEMU's deterministic clock (`ICOUNT=2`), loops,
> calls, array and byte work run 7.5–8.8x faster than the interpreter;
> allocation-heavy work 1.2–1.6x (the C allocator dominates). `sh`, `wm`,
> the menu and `acme` run compiled in QEMU; `jitcheck.dis` (exceptions,
> case, strings, channels, alt, spawn, lists, adts) gives the same results
> compiled. On the Sticky (§3.1): 7–9x on loops, calls, arrays and bytes,
> 1.5x on allocation; +0.7–0.9 MB of PSRAM with wm + acme open, internal
> RAM unchanged.
>
> **Costs.** About 11.5 bytes of code per Dis instruction after the
> compaction of §5.1 (it was 22-23; the 12-byte `Inst` array is freed):
> ~0.65 MB of PSRAM for the 46 modules of a vt + wm + acme session (1.25 MB
> before). Compiling takes ~4 µs per Dis instruction.
>
> **Semantics change.** A nil dereference in compiled code raises
> "dereference of nil", as Inferno specifies. The interpreter on this port
> reads near address 0xFFFFFFFF instead and carries on; that masked a
> `tl nil` in `wm.b` (fixed here).

## 1. Por que agora dá

O estudo de 2026-11 (`dis-performance.md §1.6 e §5`) descartou o JIT porque a
IRAM livre era 4 KB e o S3 não tem MPU para W^X. Mas a MMU do cache do S3 é
**compartilhada** entre o barramento de dados e o de instruções: a entrada
é `(vaddr & 0x1FFFFFF) >> 16`, então a página de PSRAM que o `psram.c`
mapeia em `0x3C800000+n` também aparece em `0x42800000+n`. É o mesmo
mecanismo que a IDF usa em `CONFIG_SPIRAM_FETCH_INSTRUCTIONS`.

O código é escrito pelo endereço de dados e executado pelo de instruções,
depois de sincronizar os caches (`jitexec()`):

1. *write-back* das linhas do D-cache do intervalo (o I-cache lê a PSRAM,
   não o D-cache);
2. *invalidate* das linhas do I-cache no endereço de instruções.

As duas operações são os registradores de "sync" do EXTMEM (endereço,
tamanho, bit de início, espera o *done*). `JITTEST=1` faz o teste no boot:
gera `addi a2,a2,42; ret`, executa, reescreve no mesmo lugar e executa de
novo. Passou no QEMU e no Sticky (`f(1)=43`, depois `8`).

## 2. Como o compilador funciona

`comp-xtensa.c` segue o `comp-arm.c` do Inferno: duas passadas por módulo
(a primeira mede, a segunda gera), um *punt* para o operador C do
interpretador em tudo que não é gerado inline, e macros no fim de cada
módulo para `frame`, `ret`, `mcall`, `case`, contagem de referências e os
erros. O resto do Inferno já sabe conviver com módulos compilados e
interpretados ao mesmo tempo (`xec.c`, `exception.c`, `devprog.c`).

**Layout de um bloco**: `[literais][palavra de volta][código]`. O `L32R`
só alcança para trás (256 KB), então os literais vêm antes do código. A
palavra de volta guarda a distância até o início da alocação, para o
`freecode()` liberar um bloco a partir do endereço de código (`heap.c` e
`load.c` usam `freecode` para `t->initialize` e `m->prog` compilados).

**Registradores** (ABI `call0`): `a12` = `&R`, `a13` = `R.FP`, `a14` =
`R.MP` (preservados pelas funções C), `a2`–`a10` de rascunho, `a11` só para
endereços de operandos com deslocamento grande, `a0` é o link de `CALL0`.
`comvec`, gerado uma vez, é a entrada a partir do `xec()`: salva `a0` e
`a12`–`a14` na pilha C, grava o endereço da própria saída em `R.xpc` e
salta para `R.PC`.

**Saltos**: os desvios condicionais para instruções Dis usam a forma longa
(desvio curto invertido sobre um `J`), para que o tamanho seja igual nas
duas passadas. Um módulo com mais de 120 KB de código (o `J` alcança
±128 KB) é gerado de novo em modo *far*, com todo salto via `L32R`+`JX`;
o `sh` (153 KB) usa esse modo. Acima de 250 KB no total o módulo fica
interpretado.

**Inline** hoje: `movw/movb/movl/lea/movpc`, aritmética e lógica de
`word`/`byte`, `mulw`, deslocamentos, todos os desvios de `word` e `byte`,
`jmp`, `call`, `frame`, `ret`, `mcall`/`mframe` com imediato, `case`,
`goto`, `movp`/`headp`/`tail` (com contagem de referência e cor do GC),
`movm`/`headm`, `lena`/`lenc`/`lenl`, `indc`/`indw`/`indb`/`indl`/`indf`/`indx`
(com verificação de limites), `cvtbw`/`cvtwb`/`cvtwl`/`cvtlw`. O resto
(alocação, strings, canais, `big`, `real`, divisão) é *punt*. Todo *punt*
de instrução grava `R.PC`, para uma exceção levantada pelo operador C
achar o tratador certo.

**Escalonamento**: cada desvio para trás desconta `R.IC` e devolve o
processador ao `xec()` quando a fatia acaba, como o interpretador.

**nil**: um acesso por ponteiro nil no código gerado lê perto de
`0xFFFFFFFF` e dá *LoadProhibited*. O `_exc` do `trap.S` reconhece uma
falha de carga/escrita com `EPC` em `0x42800000`–`0x42FFFFFF`, guarda o PC
e volta (`rfe`) para `jitresume`, que aponta `R.PC`/`R.FP` e levanta
"dereference of nil" como exceção Limbo. Os acessos com teste explícito
(`indc`, `tail`, `headp`, `headm`, arrays) chamam a macro de erro direto.

**Depuração**: `m->pctab` guarda o deslocamento nativo de cada pc Dis
(serve também ao `devprog`/`devprof`). Com `/dev/jit` em 2, cada erro em
código compilado imprime `jit: <erro> in <Módulo> at dis pc N`.

## 3. Medições (QEMU, `ICOUNT=2`, `bench.dis` escala 10)

`ICOUNT=2` (novo no `runqemu.sh`) dá ao QEMU um relógio virtual de 4 ns por
instrução: os tempos passam a contar instruções Xtensa e repetem
exatamente de uma execução para outra. Não modela cache nem PSRAM, então
compara caminhos de código, não prevê o silício.

| teste | interpretador | interpretador + HOTDEC | JIT | ganho (JIT vs. interp.) |
|---|---|---|---|---|
| arith | 2.380 ms | 2.630 ms | 270 ms | 8,8x |
| call | 1.850 ms | 1.920 ms | 210 ms | 8,8x |
| index | 4.440 ms | 4.980 ms | 590 ms | 7,5x |
| bytes | 3.610 ms | 4.050 ms | 420 ms | 8,6x |
| obj (`ref T`) | 1.130 ms | 1.180 ms | 830 ms | 1,4x |
| alloc (`array[100]`) | 1.240 ms | 1.310 ms | 820 ms | 1,5x |
| str (`sprint`) | 3.410 ms | 3.470 ms | 2.940 ms | 1,2x |
| gc | 230 ms | 240 ms | 140 ms | 1,6x |
| print / spawn | 40 / 110 ms | 40 / 100 ms | 50 / 100 ms | — |

As somas de verificação (`sum=`) são as mesmas nos três. (Contando
instruções, o `HOTDEC` sai um pouco pior; o ganho dele medido antes era de
tempo de parede, ver `baseline.md`.)

Uma sessão vt → `wm` → menu → `acme` no QEMU com tela compila 46 módulos,
1,25 MB de código no total; `beat` mostrava `psram=3036/7792K`. A
compilação custa ~4 µs por instrução Dis com o relógio do `ICOUNT`
(`jitcheck`: 760 instruções em 3,2 ms).

### 3.1 No Sticky (2026-12-16, master aa5a7b0a)

`bench.sh image 1`, ms, sem → com JIT: arith 250 → 30, call 190 → 20,
index 450 → 60, bytes 400 → 50, obj 120 → 80, alloc 120 → 80, str 330 →
280, gc 30 → 20; print e spawn iguais (10 ms). Somas iguais (a do
`syscall` é o relógio, muda com o tempo da execução). Nenhum fault.

Memória, vt → `wm` → menu → `acme`, parado ~20 s:

| | sem JIT | com JIT |
|---|---|---|
| heap (`mem=`) | 2.019 KB | 2.724 KB (+705 KB) |
| PSRAM | 2.340 / 7.792 K | 3.229 / 7.792 K (+889 K; inclui o wm/memory aberto, ~20–40 KB) |
| RAM interna | 25 / 48 K | 25 / 48 K |

46 módulos, 1.257.660 bytes de código (Sh 153 KB, Vt 142 KB, Exec 64 KB,
Acme 64 KB, Textm 60 KB, Xfidm 55 KB, Wm 53 KB, Editcmd 51 KB). Compilação:
630 ms no total, a maior 84,5 ms; o vt passou a abrir em 1,52 s em vez de
1,22 s. Com isso o JIT virou o padrão.

## 4. Como testar

```sh
# conferência: mesma saída interpretado e compilado
cd inferno-os/os/reterminal-sticky && make image JIT=2 INITMOD=/dis/sh.dis
# no sh: jitcheck   (deve terminar com "jitcheck: all ok")

# bench determinístico, A/B
ICOUNT=2 ./scripts/bench.sh qemu 10 400
JIT=0 ICOUNT=2 ./scripts/bench.sh qemu 10 900

# no aparelho
./scripts/bench.sh image 1            # out/flash-bench.bin (JIT=0 para comparar)
# ou, num kernel qualquer: echo 0 > /dev/jit antes de abrir os programas
```

### 4.1 Sem memória no meio da compilação

Um módulo é compilado por inteiro ou continua interpretado. Tudo que pode
falhar (o bloco de código, o código de cada tipo, a tabela de pcs) vem antes
do *commit* no fim do `xcompile()`: só ali os links exportados, as tabelas de
`case`/`goto`, os handlers de exceção e o `entry` passam a apontar para o
código novo, por um trecho que não aloca nem levanta erro. Os tipos que já
ganharam `initialize`/`destroy` nessa tentativa ficam em `tdone`; numa falha
o `xcompileundo()` libera o código deles e zera os ponteiros, porque os
destrutores chamam o `MacFRP` do bloco do módulo, que é liberado.

Antes cada link era reescrito logo antes de compilar o tipo do seu frame. Se
faltasse memória num tipo, o módulo ficava interpretado com links que eram
endereços de código já liberado, lidos como instruções Dis na chamada
seguinte.

O teste é o `jitfault.dis` numa imagem com `FAULTTEST=1`
(`scripts/faulttest-qemu.sh`, roda no CI): `echo fail N > /dev/jit` faz
falhar a N-ésima alocação da próxima compilação. Para N = 1, 2, ... ele
carrega o `jitvictim.dis`, chama as funções exportadas e o descarta; as
respostas têm de estar certas com o módulo compilado ou não, e os blocos de
código e o pool `main` têm de voltar ao que eram.

## 5. Memória: para onde vão os bytes (2026-12-16)

Medido no QEMU com `make image JIT=2 JITPROF=1 INITMOD=/dis/sh.dis` e, no
sh, `jitload /dis/*.dis /dis/*/*.dis /dis/*/*/*.dis` (`jitload` carrega cada
módulo sem rodar, então o JIT compila todos); `python3 scripts/jitprof.py
<log>` soma as linhas `jitsz`/`jitop`/`jitnarrow`.

Todos os 138 módulos do `/dis` (1,0 MB de `.dis`): 142.847 instruções Dis
viram **3,18 MB**: código 3,00 MB (21 bytes por instrução Dis), literais
248 KB (1,7 B/instr.), macros repetidas em cada módulo 77 KB (~560 B por
módulo). Os maiores: Kfs 162 KB, Dossrv 154 KB, Sh 153 KB, Vt 142 KB, SPKI
126 KB, Mdns 116 KB.

| opcode | % das instr. | % dos bytes | bytes/instr. |
|---|---|---|---|
| `movp` | 27,0 | 32,5 | 26,8 |
| `mcall` | 4,6 | 9,0 | 44,0 |
| `mframe` | 3,6 | 5,5 | 34,1 |
| `movw` | 12,4 | 4,8 | 8,6 |
| `call` | 4,1 | 4,4 | 23,9 |
| `frame` | 5,2 | 3,1 | 13,0 |
| `indw` / `indb` | 3,2 | 4,9 | 33,5 |
| ops que caem no C (`addc`, `beqc`, `new`, `slicea`, `newa`, `send`, `load`, ...) | ~5 | ~24 | 40–64 |

Das ~1,0 M instruções Xtensa geradas, 544 mil (17% dos bytes) caberiam na
forma de 2 bytes da opção de densidade (`L32I.N`/`S32I.N` com deslocamento
≤ 60, `MOV.N`, `ADD.N`, `ADDI.N`, `MOVI.N`, `RET.N`), que o LX7 do S3 tem.

### 5.1 Compactação feita (2026-12-16)

Mesma medição (`jitload` dos 138 módulos), em ordem:

| passo | total | |
|---|---|---|
| ponto de partida | 3,18 MB | |
| `movp`/`headp`/`tail` numa macro (`MOVP`: H, cor, troca, `FRP` como salto) | 2,58 MB | −19% |
| formas de 2 bytes (`ADD.N`, `MOV.N`, `MOVI.N`, `ADDI.N`, `L32I.N`, `S32I.N`, `RET.N`) | 2,20 MB | −12% |
| cauda do `punt` numa macro (`PUNT`: R.PC = endereço de retorno, chama o C, xec se R.t, volta a R.PC) e literais compartilhados por bloco | 1,98 MB | −7% |
| `mcall`/`mframe` em macros (`MCAL` preenche o frame, lr = endereço de retorno; `MFRM`) | 1,74 MB | −8% |
| `ind*` em macros (`IND0/2/3`) e só as macros que o módulo usa | **1,65 MB** | −3% |

Total: **−48%**, 11,5 bytes por instrução Dis (eram 22,3). Bench com
`ICOUNT=2`: igual, exceto `index` 690 → 750 ms e `bytes` 500 → 530 ms (a
chamada da macro de índice); no silício o código menor ajuda o cache.
`jitcheck` ganhou `countdown` e `refs` (100+ MB passando pelo heap: um
refcount errado acaba a memória), que pegaram um `ADDI.N -1` codificado
como +15 no caminho.

Macros compartilhadas entre módulos ficaram de fora: o `CALL0` alcança
±512 KB e os módulos se espalham pelos 8 MB de PSRAM, então cada chamada
viraria `L32R` + `CALLX0` (+3 bytes em ~60 mil chamadas), mais do que os
~70 KB de macros por módulo.

O AOT no flash foi para a wishlist do README: zera a PSRAM do código e o
tempo de compilação, mas pede relocação do pool de literais (endereços de
`Type` e de módulo só existem na carga) e amarra o código ao build do
kernel (o que a OTA já garante).

## 6. Próximos passos

* **Alocador**: alocação e strings ganham pouco porque o tempo está no
  `poolalloc`/`destroy` em C. A *free-list* por tamanho (G5A de
  `gc-options.md`) ajuda interpretado e compilado.
* **Tamanho do código**: §5.
* **Mais inline**: `big` (soma, comparação), `slice`, `consp`/`headw`.
* **Interpretador**: o acesso a nil não levanta exceção quando interpretado
  (lê memória perto de `0xFFFFFFFF`). O mesmo desvio de falha do `trap.S`
  poderia cobrir o laço do `xec()`.
