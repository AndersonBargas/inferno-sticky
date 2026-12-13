# InferNode: o que eles fizeram e o que serve para o Sticky

> **English summary — the body of this document is in Portuguese.** It is a
> 2026-11-29 survey of the InferNode fork; this summary is the reference for
> what was taken from it and what was not.
>
> **What it is.** A reading of <https://github.com/infernode-os/infernode>
> (JIT, native kernels, GC, allocator, diagnostics, published benchmark
> numbers) compared with stock Inferno and with this ESP32-S3 port.
>
> **What it decides.** InferNode's big win is its AMD64/ARM64/RISC-V JIT
> (7.2–14.2×); there is no Xtensa backend, and a JIT here is not viable (4 KB
> IRAM, no MPU/W^X, no `segflush`). Its five GC fixes are small and portable
> (adaptive gate, whole `marklist`, idle GC only after heap changes, iterative
> deep-free, `/dev/heaptypes`) and became proposals G1–G5 in
> [`gc-options.md`](gc-options.md). Its boundary-cost table is the ruler used to
> question the old "325 ms per syscall" figure. The 64-bit allocator quantum
> change does not apply to this 32-bit port.
>
> **What remains open.** Nothing was ported here; these are research notes and
> the bridge to the GC plan.
>
> Pesquisa de 2026-11-29 sobre <https://github.com/infernode-os/infernode>
(comparação com o Inferno "de fábrica" e com o nosso port ESP32-S3).
Fontes primárias: os documentos do próprio repositório
([`docs/JIT.md`](https://github.com/infernode-os/infernode/blob/master/docs/JIT.md),
[`docs/BENCHMARKS.md`](https://github.com/infernode-os/infernode/blob/master/docs/BENCHMARKS.md),
[`docs/PERFORMANCE-SPECS.md`](https://github.com/infernode-os/infernode/blob/master/docs/PERFORMANCE-SPECS.md),
[`docs/history/LESSONS-LEARNED.md`](https://github.com/infernode-os/infernode/blob/master/docs/history/LESSONS-LEARNED.md),
[`docs/BAREMETAL.md`](https://github.com/infernode-os/infernode/blob/master/docs/BAREMETAL.md)),
os PRs/commits citados e o diff dos mesmos.

---

## 0. Resumo em cinco linhas

1. **O grande trabalho do InferNode é JIT**, não um Dis melhor: três
   backends (`comp-amd64.c`, `comp-arm64.c`, `comp-riscv64.c`), compilação
   no *load* do módulo, `emu -c1`. Ganho medido: **7,2-14,2x** na suíte v1
   (6 benchmarks de computação) e **2,6-6,8x** na v2 (26 benchmarks, com
   chamadas de função); `branch` chega a **36x**, `Function Calls` só
   **2,8x**.
2. **Não há backend Xtensa** e não há sinal de um: os backends ativos são
   64-bit. Um JIT para o nosso S3 não é copiável (IRAM de 4 KB, sem MPU,
   sem `segflush`).
3. **No coletor de lixo eles fizeram cinco correções pequenas e
   cirúrgicas**, todas portáveis para nós: portão adaptativo
   (`memlowpass`), `marklist` inteira, rodadas de GC ocioso só quando o
   heap mudou (+ intervalo mínimo), liberação de cadeia funda sem
   recursão, e um `/dev/heaptypes` para diagnóstico.
4. **No alocador**, a lição de 64 bits (quanta 127) não se aplica (nosso
   port é 32-bit e usa 31, correto), mas a de *dimensionar os pools* sim.
5. **O que o InferNode mede de "custo de fronteira"** (canal 0,35 µs,
   syscall 2,1 µs, spawn 3,9 µs, pipe 15 µs, 9P 22 µs, carregar módulo
   36 µs, rodar um comando 84 µs — Pi 5, kernel nativo) é a régua para
   desconfiar de "325 ms por syscall" e para decidir onde cortar RPC.

---

## 1. O que é

Fork moderno do Inferno OS (o mesmo `os/`, `libinterp/`, `emu/`,
`limbo/`), com:

* **JIT** para AMD64/ARM64/RISC-V 64, ligado por `emu -c1` (ou por
  `MUSTCOMPILE` no módulo);
* **GUI SDL3** (Lucia/Xenith) no lugar do X11/Carbon;
* **kernel nativo** para ARM64 bare-metal (Raspberry Pi 3/4/5),
  compilado com `INFERNO_NATIVE`, rodando o mesmo Dis no hardware;
* **múltiplas VMs** no mesmo kernel (`#X`, o comando `vm`, cada uma num
  núcleo, conversando por 9P);
* build por scripts (`build-*.sh`), ~1.047 módulos `.dis`
  (`tools/dis-manifest.txt`), suíte de testes em `tests/` rodada pelo
  `tests/runner.dis`;
* diagnósticos novos em `/dev` (`heaptypes`, `memtags`, `busec`).

O que **não** mudou: o formato `.dis`, o compilador Limbo (só recompilado
para 64 bits), o laço do `xec()` (continua `dec[]` + `optab[]`, duas
chamadas indiretas por instrução — não há "threaded code" nem
superinstruções), e as estruturas `Heap`/`Type` do GC.

---

## 2. JIT: o que rendeu e o que não

| suíte | interpretador | JIT | ganho |
|---|---|---|---|
| v1 (6 benchmarks de computação) — AMD64 | 21.255 ms | 1.500 ms | **14,2x** |
| v1 — Windows AMD64 | 19.115 | 1.437 | 13,3x |
| v1 — macOS ARM64 (M4) | 16.697 | 1.735 | 9,6x |
| v1 — ARM64 Linux (Jetson) | 38.320 | 4.615 | 8,3x |
| v1 — ARM64 bare metal (Pi 3B+) | 273.572 | 37.816 | 7,2x |
| v2 (26 benchmarks) — AMD64 | 1.504 | 263 | **5,7x** |
| v2 — macOS ARM64 | 1.086 | 413 | 2,6x |

Por categoria (v2, AMD64): `Branch & Control` **36x**, `Memory Access`
22x, `Integer ALU` 14x, `Byte Ops` 12,6x, `Big (64-bit)` 7,5x,
`List Ops` 5,8x, **`Function Calls` 2,8x**.

A leitura que importa para nós: **o ganho do JIT é proporcional ao
despacho que ele elimina** — laço/branch (nosso `jmp`, `blew`, `bnew`,
`addw`) rende 14-36x, e chamada de função (`frame`/`mcall`/`ret`, com
alocação de frame, validação de `Modlink` e checagem de tipo) só 2,8x.
É a mesma assimetria do nosso modelo de custo (`dis-performance.md §2`:
`addw` = 38 instruções Xtensa, `mcall` = 122, `new` = 315).

Outros fatos do JIT que valem como aviso:

* cobertura ARM64: **155 de ~171 opcodes (91%)** compilados; o resto cai
  no interpretador (strings complexas, conversões float, send/receive);
* *bounds check* em toda acesso a array por default (`emu -B` desliga;
  era um bug antigo: a flag existia e não era setada, e o JIT amd64/arm64
  não checava nada);
* W^X: macOS `MAP_JIT` + `pthread_jit_write_protect_np`, Linux
  `PROT_EXEC`, Windows `VirtualAlloc`+`VirtualProtect`; no bare-metal o
  código compilado sai do **pool do kernel** e `segflush()` é do port;
* compilação no *load* tem custo por módulo: "um script de 2 ms não ganha
  nada e paga a compilação";
* `MUSTCOMPILE`/`DONTCOMPILE` vêm de `pragma` no Limbo; o limbo *hospedado*
  (`/dis/limbo.dis`) marca `MUSTCOMPILE`, o que quebra em emulador sem
  JIT — nós usaríamos o limbo nativo do host, então isso não nos afeta.

**Para o nosso port**: um `comp-xtensa.c` nos moldes de `comp-arm.c`
(~2.000 linhas) + `das-xtensa.c` + um `segflush` que o S3 não tem. A
IRAM útil é de 4 KB (só o trampolim de boot, `port-plan §46/§47`) e o
código teria que executar de IROM (flash, cache de instrução de 32 KB)
— o S3 **não** permite escrever e executar a mesma página sem um
mecanismo que ele não tem. **Não é viável.** O valor do JIT do InferNode
para nós é a *validação do diagnóstico*: eliminar despacho rende muito em
laço, pouco em chamada.

---

## 3. GC: as cinco mudanças (todas portáveis)

### 3.1 Portão adaptativo — `memlowpass()` (PR #845)

Substitui `memlow()` por uma função que decide *por passagem do
escalonador*:

```c
int memlowpass(int n) {
	if(cur > max/4*3) return 1;        /* passou de 3/4: toda passagem */
	if(cur > max/2)   return (n & 7) == 0;  /* passou de 1/2: 1 em 8 */
	return 0;
}
```

O comentário do commit é o dado: *"toda passagem depois da metade tinha o
coletor marcando o heap inteiro de novo e de novo enquanto um programa
grande rodava, **três quartos da CPU** numa página com um realm
JavaScript de 400 MB"*. É exatamente o risco que o nosso `memlow()`
(cru, `cursize > maxsize/2`) tem se o heap algum dia passar de 4 MB —
hoje ele é inalcançável (`gc-options.md §1.3`).

### 3.2 `marklist` inteira (commit `28a8c6a`)

O `marklist` antigo parava quando o `quanta` acabava e deixava a cauda
como `propagator`, "para o sweep pegar". Como lista feita por prepend
tem as células **abaixo** do head e o sweep anda para cima, a lista
andava **uma fatia por passagem**: com a `lexicon` do `wm/osk` no heap
(~250 mil objetos), **54 passagens por época**. A versão nova marca a
lista toda de uma vez e para quando a célula já é `mutator` (já marcada
nesta época): **5 passagens por época**.

### 3.3 GC ocioso só quando o heap mudou (mesmo commit)

* `heapactivity()` = `heapmem->nalloc + nfree` (novo, em `os/port/alloc.c`);
* `idlegcpending()` = há época pendente **e** o heap mudou desde a última
  rodada;
* `idlegc()` = 3 épocas **contadas a partir do `gccolor` do início da
  rodada** (não "3 desde a última mudança", que num desktop que aloca
  reinicia sempre e nunca termina — "QEMU: 185 épocas em dois minutos
  parados");
* `Idlegcgap = 60 s` entre rodadas (bateria): sem isso, "um desktop
  ocioso nunca está parado" e o núcleo coleta sem parar;
* o `vmachine()` dorme `Idlegcms = 10 ms` (em vez de para sempre) quando
  há coleta pendente, e roda `idlegc()` ao acordar.

Números deles: no Pi 4, 22,6 M objetos inspecionados por minuto ocioso
antes, 3,3 M depois (com `Idlegcgap=10 s`); épocas: uma a cada 4,5 min
antes (com 250 mil objetos e marklist antiga), e **sob QEMU nenhuma
época terminava**. É a mesma doença que medimos no nosso boot da Mesa
(113 varreduras / 348 mil inspeções em 12 s, `gc-options.md §2.2`).

### 3.4 Liberar cadeia funda (PR #829)

`destroy()` abandonava ao coletor qualquer cadeia mais funda que a
recursão (`gchalt > 64` / pilha C); com o coletor rodando raramente, uma
lista de 4000 células ficava presa. A correção: fila `dq[]` + `DDEPTH=64`
e o `destroy()` mais externo drena a fila. Nós temos o mesmo
`gchalt > 64` no `heap.c:225`.

### 3.5 Diagnóstico `/dev/heaptypes` (commit `28a8c6a`)

`libinterp/heapaudit.c` + `devcons.c`: lê o heap **sob `acquire()`** e
imprime, por tipo e módulo que o declarou, `count bytes kind owner`
(`obj`/`list`/`array`), mais os contadores do coletor (`runs`, `epochs`,
`sweeps`, `halted`, `broken`, `destroys`, `inspects`) e o que a última
passagem achou para propagar, por tipo. Duas leituras difundidas nomeiam
um vazamento. É o instrumento que nos falta (temos `perf: gc` e o
`beat mem=`, mas não "com o quê").

---

## 4. Alocador e pools

* **Quanta = 127 em 64 bits** (era 31): a correção que fez o port 64-bit
  funcionar. Em 32 bits, 31 está certo — o nosso port usa 31
  (`os/port/alloc.c:44`) e **não** deve mudar.
* `BHDRSIZE` com `uintptr` (não `int`) — idem, não nos afeta.
* Pools dimensionáveis no boot: `emu -pheap=1024m -pmain=1024m
  -pimage=1024m`; o nosso port fixa `heapmem` = `conf.npage*BY2PG` (~8 MB
  com PSRAM, ~148 KB sem) e `imagmem` = 2 MB (`main.c:63,99`). **Lição**:
  deixar um `profile`/boot-arg ajustar, porque a PSRAM é dividida com o
  framebuffer e o `xalloc` é comum aos três pools.
* Lição de 64-bit que **não** se aplica: `WORD`/`IBY2WD`/`BHDRSIZE` são
  de port 64-bit; o nosso é 32-bit e já está correto.

---

## 5. Diagnóstico e testes (o que copiar de processo)

* `tests/` + `tests/runner.dis`: 181 testes de correção do JIT
  (216 no Windows), rodados em `-c0` e `-c1`; benchmarks comparam
  *resultado* entre JIT e interpretador. **Lição**: qualquer mudança no
  interpretador tem que produzir os mesmos resultados — é o nosso
  "checksum do bench + hash de frame da Mesa".
* `/dev/memtags` (blocos do pool por PC de alocação), `/dev/heaptypes`,
  `/dev/busec` (microssegundos, "para medir honestamente").
* `tools/boundary-bench` + a tabela de custo de fronteira (§6).
* Documentação de *história* (`docs/history/`) com os becos sem saída —
  inclusive "sob QEMU nenhuma época terminava", que é o tipo de coisa que
  só aparece medindo.

---

## 6. O que eles medem de custo de fronteira (régua para nós)

Pi 5, kernel nativo, ida e volta (µs):

| travessia | mesmo VM | VM→VM (outro núcleo) |
|---|---|---|
| canal Limbo | 0,35 | |
| chamada de sistema (`write` em `/dev/null`) | 2,1-2,2 | |
| spawn + ver o filho sair | 3,9 | |
| pipe | 15,0 | 22,5 |
| `file2chan` (leitura) | 11,5 | 11,8 |
| 9P para servidor Limbo | 22,3 | 19,0 |
| 9P para `/tmp` (memfs) | 32,3 | |
| carregar módulo já carregado | 14,0 | |
| carregar módulo novo | 36,3 | |
| rodar um comando | 83,8 | 258,5 |

"Três preços, não dez": dentro do programa (canal, 0,35 µs), para o
kernel e volta (~2 µs), entre processos (10-30 µs, não importa se pipe,
9P ou mount). **Para nós**: um `sys->print`/`read`/draw RPC é uma
travessia *dentro do mesmo kernel* (release/acquire + `kwrite`): devia
custar ~2 µs de handoff, não 325 ms. Isso fecha o diagnóstico de
`dis-performance.md §0.3`: o que doía era contenção, não a travessia.

---

## 7. Dez lições aplicáveis ao S3 (com ganho e custo)

| # | lição | o que ganharíamos | custo/risco |
|---|---|---|---|
| 1 | **Despacho é o custo**: branch/laço rende 14-36x com JIT, chamada só 2,8x | confirma que superinstruções (`jmp+blew`, `indw+addw`) e não "otimizar `mcall`" é o caminho; 15-25% das instruções | 2-3 dias, risco médio (peephole no load) |
| 2 | **JIT Xtensa não é viável** aqui (4 KB de IRAM, sem W^X) | evita um projeto de semanas que não caberia | — |
| 3 | **Portão adaptativo `memlowpass()`** | evita o "3/4 da CPU" se o heap crescer; 20 linhas | 2 h, risco baixo |
| 4 | **GC ocioso só quando o heap mudou** (+ gap de 60 s) | corta ~100% do desperdício ocioso medido (113 varreduras/boot) — bateria e PSRAM | 1 dia, risco baixo |
| 5 | **`marklist` inteira** | passagens por época 3 → 1-2; libera ciclos de listas grandes mais rápido | 2 h, risco médio-baixo |
| 6 | **`destroy` com fila (DDEPTH=64)** | memória de cadeias fundas volta na hora, em vez de esperar época | 2 h, risco baixo |
| 7 | **`/dev/heaptypes`** (objetos por tipo/módulo + contadores) | achar vazamento de Limbo (hoje só sabemos o total no `beat`) | 1 dia, risco baixo, só diagnóstico |
| 8 | **Pools dimensionáveis no boot** (`-pheap` etc.) | ajustar heap/imagem/framebuffer sem recompilar; o nosso `memlow()` é inútil porque o teto é 8 MB | 4 h, risco baixo |
| 9 | **Régua de fronteira** (0,35 µs canal, 2 µs syscall, 15-30 µs processo) | mede se um RPC de draw/print é razoável; prioriza "menos RPCs" sobre "RPC mais rápido" | 1 h (o `bench.dis` já mede syscall/print/spawn) |
| 10 | **Teste de correção por resultado** (mesmo resultado em `-c0`/`-c1`; 181 testes) | disciplina para qualquer mudança no interpretador/GC: checksum do bench + hash de frame da Mesa + suíte do `sh` | contínuo |

Menções honrosas (não prioritárias):

* **kernel nativo bare-metal** (Pi 3/4/5): o Dis rodando como kernel, com
  o JIT tirando memória executável do pool do kernel — é o mesmo modelo
  do nosso port, e os números deles ("bare metal custa 14-17% mais em
  código reto e é muito mais barato em alocação de frame, porque o pool
  do kernel é melhor que o `malloc` do host") confirmam que o nosso pool
  não é o problema; o *caminho* de alocação é.
* **múltiplas VMs por núcleo (`#X`, `vm`)**: no S3 (1 núcleo) não rende,
  mas o padrão "uma VM por app, 9P entre elas" é uma saída de
  robustez/isolamento se um dia o Mesa travar o interpretador.
* **JS engine sobre Dis** (`docs/JS-ENGINE.md`): evidência de que o Dis é
  usado como alvo de runtime de linguagem — o que reforça que otimizar
  laço/branch (e não `mcall`) é o que importa.

## 8. O que **não** copiar

* **JIT** (§2) — inviável no S3.
* **Quanta 127 / `BHDRSIZE` com `uintptr`** — correções de port 64-bit;
  o nosso é 32-bit e está certo com 31.
* **Multi-VM por núcleo** — 1 núcleo.
* **`MUSTCOMPILE` nos módulos** — se algum dia houver JIT; hoje só
  quebraria o load (`compiler required`).
* **Pools de 1 GB** — a PSRAM é 8 MB e o framebuffer mora nela.

---

## 9. Links

* Repositório: <https://github.com/infernode-os/infernode>
* JIT: <https://github.com/infernode-os/infernode/blob/master/docs/JIT.md>
* Benchmarks (v1/v2, cross-language, custo de fronteira):
  <https://github.com/infernode-os/infernode/blob/master/docs/BENCHMARKS.md>
* Especificações de performance (tamanhos, pools, startup):
  <https://github.com/infernode-os/infernode/blob/master/docs/PERFORMANCE-SPECS.md>
* Lições do port 64-bit (quanta 127, BHDRSIZE):
  <https://github.com/infernode-os/infernode/blob/master/docs/history/LESSONS-LEARNED.md>
* Port bare-metal (pools, `/dev`, console):
  <https://github.com/infernode-os/infernode/blob/master/docs/BAREMETAL.md>
* PR #845 — portão adaptativo `memlowpass()`:
  <https://github.com/infernode-os/infernode/pull/845>
* PR #829 — liberar cadeia funda em `destroy()`:
  <https://github.com/infernode-os/infernode/pull/829>
* Commit `28a8c6a` — `marklist` inteira, GC ocioso com `heapactivity()`,
  `/dev/heaptypes`, `gc_cycle_test`:
  <https://github.com/infernode-os/infernode/commit/28a8c6af8d976df4ed3045df5053a82a84b6ef7e>
* Inferno original (para comparar): <https://github.com/inferno-os/inferno-os>
