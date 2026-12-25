# GC do Dis: como é hoje e o que fazer neste port

> **English summary — the body of this document is in Portuguese.** It is the
> garbage-collector analysis written after the measurements in
> [`dis-performance.md`](dis-performance.md); this summary is the reference.
>
> **What it is.** A reading of `libinterp/gc.c`/`heap.c` and `os/port/dis.c`
> plus QEMU counters (`gcnruns`, `gcsweeps`, `gcepochs`): what Dis actually
> collects, when, and what it costs on this port.
>
> **What it decides.** Dis is refcount plus a cycle collector, already
> incremental and tri-color; it is not a plain mark-sweep. The CPU path is not
> the problem (~105 sweeps for 53.8M Dis instructions, rate unchanged). The cost
> is the idle collector re-sweeping an unchanged heap and the allocator
> (`poolalloc` ≈ 228 Xtensa instructions, `destroy`+`poolfree` ≈ 158). The
> recommended order is G3 (idle GC only after heap changes) → G1 (gate by
> allocation with a real memory limit) → G4 (iterative deep-free) → G2 (whole
> `marklist`) → G5 (young-object free-list/arena); G6/G7/G8 are analysed and
> rejected for now.
>
> **What remains open.** Only the plan and the measurement hooks; the GC changes
> themselves were not implemented in this round.
>
> Análise das opções de coleta de lixo para o Dis no ESP32-S3 (Sticky).
Companheiro de `docs/dis-performance.md` (que tem o modelo de custo do
interpretador e as medições de instruções).

Fontes dos números: `libinterp/gc.c`, `libinterp/heap.c`,
`os/port/alloc.c`, `os/port/dis.c` (lido linha a linha); medição no QEMU
com o kernel instrumentado (`DISPROF`, ver `dis-performance.md §7`);
contadores que já existem no `perf.c` (`gcnruns/gcsweeps/gcepochs`,
impressos como `perf: gc fatias=.. varreduras=.. epocas=..`).

---

## 0. Resumo para decisão

* **O Dis não é "mark-sweep": é refcount + coletor de ciclos.** Todo
  ponteiro guardado faz `incmem()`/`Setmark()` e toda atribuição faz
  `destroy()`; quando o contador chega a zero o bloco é liberado **na
  hora**. O `rungc()` só recolhe o que o refcount não recolhe: **ciclos**
  (um `ref T` que aponta para si, um `sh` que carrega `$self`, um
  widget que aponta para o pai) e objetos que ficaram "presos" por
  refcount em estruturas profundas.
* O coletor **já é incremental e tricolor**, com barreira de escrita
  (`Setmark`) e varredura fatiada por `quanta` (50..750 blocos), com
  épocas que só terminam quando uma passagem inteira não encontra nada
  para propagar (`nprop == 0`). "Tri-color concorrente estilo Go" não é
  uma opção nova: é o que existe, só que **não há concorrência possível**
  ( um núcleo, VM cooperativa) e o fatiamento já é entre fatias.
* **O custo do GC não está no caminho de CPU.** Medido: 53,8 M de
  instruções de Dis no `bench.dis` → **105 varreduras** de um heap de 428
  blocos (≈ 45 mil inspeções de cabeçalho); a taxa de instruções não
  muda (5,3-5,6 M/s). O portão de 1/256 fatias = 1 coleta a cada **524 mil
  instruções**, e `memlow()` é **inalcançável** (§1.3).
* **O custo do GC está no ocioso e na alocação.** Na Mesa (heap de 1,16 MB,
  3.082 blocos), em 12 s de boot: **113 varreduras** e 37 épocas para
  166 mil instruções de Dis — ou seja **~2 inspeções de cabeçalho por
  instrução executada**, quase tudo vindo do GC ocioso
  (`execatidle()`) re-varrendo um heap que não mudou. No silício isso é
  tráfego de PSRAM e consumo de bateria a cada acordar.
* A alocação (`poolalloc` = 228 instruções Xtensa) e a liberação
  (`destroy`+`poolfree` = 158) dominam o custo de heap: **~6 instruções
  de Dis equivalentes por objeto** (§3). Um coletor geracional não ajuda
  aí (não há lixo acumulado: o refcount já libera); **uma free-list por
  tamanho ou uma arena *bump* ajuda muito**.

Ordem recomendada: **G3** (GC ocioso só quando o heap mudou) → **G1**
(portão por alocação + `memlow()` com limite real) → **G4** (liberar
cadeia funda) → **G2** (`marklist` inteira) → **G5** (arena/free-list) →
G6/G7/G8 (avaliadas e **não** recomendadas agora, com o porquê).

---

## 1. O GC atual, linha a linha

### 1.1 Refcount é o coletor principal

`Heap` (`interp.h:340`) = `{int color; ulong ref; Type *t; ulong hprof;}`.
`destroy(v)` (`heap.c:214`): `--h->ref`; se 0, chama `t->free(h,0)`,
`freetype(t)` e `poolfree(heapmem,h)` (devolve ao pool do Dis, que é a
PSRAM).

Toda operação que guarda um ponteiro chama `incmem()` (`heap.c:285`), que
por campo do mapa de bits faz `h->ref++` **e** `Setmark(h)`:

```c
#define Setmark(h)  if((h)->color!=mutator) { (h)->color = propagator; nprop=1; }
```

Ou seja: **a barreira de escrita já existe e é obrigatória** (é o que
mantém vivo o que está em pilha/frame/estrutura enquanto a varredura
corre). O preço: `movp` = 31 instruções Xtensa (vs 9 de `addw`), `indw`
= 26, e cada store de ponteiro carrega um branch + store de cor.

### 1.2 O coletor de ciclos

Estado (`gc.c`): `gccolor` (0,1,2) girando; a cada época
`mutator=gccolor%3`, `marker=(gccolor-1)%3`, `sweeper=(gccolor-2)%3`.
Objetos nascem com `color = mutator`. A varredura (`rungc`) percorre a
cadeia de blocos do pool (`poolchain(heapmem)` + `B2NB`, **por
cabeçalho**) e para cada bloco `MAGIC_A`:

* cor `propagator` → é alcançável: vira `mutator` e roda `t->mark()`
  (que marca os filhos com `Setmark`, isto é, `propagator`);
* cor `sweeper` → é lixo de duas épocas atrás: `t->free(h,1)`,
  `freetype(t)`, `poolfree`. **Não checa `ref`** — a correção depende de
  todo objeto vivo ter sido marcado na época (por isso a barreira em
  todo store e o `rootset` com **todos** os `Prog` da lista
  `isched.head`, inclusive os bloqueados em canal/alarme);
* cor `mutator` → já tratado nesta época, pula.

A fatia é limitada por `visit = quanta` (só blocos `MAGIC_A` contam), com
`quanta` adaptativo entre 50 e 750 pela fração de lixo
(`quanta = 400 + 35*(100*gce/gct)`, `gc.c:366`). Terminada a passagem
(`base == nil`):

* `nprop == 0` → **época completa**: `gccolor++` e `rootset(p)` marca
  raízes (frames de todos os `Prog`, `M->origmp` de todos os módulos,
  `ptrtab` — objetos segurados por C, ex. `Image`/`Font` do draw);
* `nprop != 0` → houve propagação: mais uma passagem (até achar uma
  passagem "limpa").

Ou seja: **1 época ≈ 1,0-1,1 passagens** quando o heap está parado, e
**2+ passagens** quando o mutador mexeu em ponteiros durante a varredura.
Medido na Mesa: 113 varreduras / 37 épocas ≈ **3 passagens por época**
(o boot aloca e mexe muito).

### 1.3 Quando ele roda

Três gatilhos, todos no `os/port/dis.c`:

1. **`vmachine()`**, a cada 256 fatias: `(++gccounter&0xFF)==0`.
   Como `gccounter++` está **fora** do `r->xec(r)`, isso é **1 coleta a
   cada 256 × 2048 = 524.288 instruções de Dis**. Uma coleta = uma fatia
   de 50-750 blocos. Em regime de CPU, ~0,001 bloco por instrução.
2. **`memlow()`** → `heapmem->cursize > heapmem->maxsize/2`. Mas
   `maxsize` foi setado com `conf.npage*BY2PG` ≈ 8 MB (`main.c:63`,
   `poolsize(heapmem, nb, 0)`), e a Mesa inteira usa **1,16 MB**.
   **Esse gatilho nunca dispara** — não existe coleta por pressão de
   memória neste port. (Se um dia o heap passar de 4 MB, aí ele dispara
   *a cada fatia*, que é o caso patológico que o InferNode corrigiu com
   `memlowpass()` — ver G1.)
3. **`execatidle()`** (`dis.c:104`), sempre que não há nada para rodar:
   roda até **3 épocas** (`done = gccolor+3`) em laço, com `sched()` a
   cada 256 fatias, **sem verificar se o heap mudou desde a última vez**.
   É o único gatilho que roda de verdade num aparelho ocioso — e é onde
   está o desperdício medido (§2.2).

4. **Pelo relógio**, desde a correção da issue #156: uma fatia de coleta a
   cada 40 ms (`Busygcgap`) enquanto a VM não dorme. Um programa sempre em
   chamadas de sistema (o shell escrevendo no console sem parar) quase não
   conta fatias e nunca deixa a VM ociosa. No QEMU uma época levava 5 a 10 s
   nessa carga e agora leva perto de 1 s. Com `IDLEGC=1`, o do release, o
   master já era lento assim; sem ele, o que fazia o coletor andar era uma
   troca de processo a cada tick, defeito do escalonador que também foi
   corrigido. Teste: caso `gc` do `scripts/healthtest-qemu.py`.

### 1.4 O que o GC nunca vê

* **O código e os tipos dos módulos** (`Module.prog`, `Module.type[]`)
  são `malloc` (pool `mainmem`), **fora** do `heapmem`; o `rungc` só
  varre `heapmem`. Então "região read-only por módulo" (a pergunta 5 do
  pedido) **já existe** para código e tipos; o que está no heap é o
  `MP` (dados do módulo, mutáveis, um por instância) e as strings
  literais que o `MP` referencia.
* Pilhas do Dis (frames) estão no `heapmem` (alocadas por `newstack`) e
  são marcadas pelo `rootset` via `Prog->R.FP/EX` de **todos** os progs.
* Objetos de C (`Image`, `Font`, `FD`…) entram em `ptrtab` via
  `ptradd()` e são marcados como raiz — é o que impede o sweep de
  liberar um `Image` que só o C conhece.

---

## 2. Custos medidos neste port

### 2.1 Em CPU (bench, heap de 87 KB / 428 blocos)

| grandeza | valor |
|---|---|
| instruções de Dis executadas | 53,85 M |
| coletas (`rungc`) | 362 (≈100 do portão + o resto ocioso) |
| varreduras completas do heap | 105 |
| épocas completas | 54 |
| inspeções de cabeçalho (estimada: 105 × 428) | ~45 mil |
| efeito na taxa de instruções | **nenhum medível** (5,3-5,6 M/s com e sem) |

Conclusão: com o portão de 1/256 fatias, **o GC não é o custo do Limbo em
regime de CPU**. (Antes do conserto do round anterior o `rungc` rodava a
cada uma das ~3.900 fatias de 8 M de instruções, sem portão, e cada
coleta varria 400-750 blocos: isso é **0,2-0,4 bloco inspecionado por
instrução executada**, o maior custo de Limbo do port. Com o portão,
8 M de instruções dão ~15 coletas do portão — medido no bench: 113
coletas para 16,2 M de instruções, quase todas do ocioso.)

### 2.2 Em ocioso (Mesa, heap de 1,16 MB / 3.082 blocos, 12 s de QEMU)

| grandeza | valor |
|---|---|
| instruções de Dis executadas | 166 mil (até o dump em t=12 s) |
| fatias de GC | 1.792 |
| varreduras completas | 113 |
| épocas | 37 |
| inspeções de cabeçalho (113 × 3.082) | **~348 mil** |
| inspeções por instrução de Dis | **~2,1** |

Ou seja: no boot da Mesa (que passa a maior parte do tempo **bloqueada**
esperando I/O e o refresh do painel), o coletor inspeciona **duas vezes
mais cabeçalhos do que o interpretador executa instruções**. Cada
inspeção é um `B2NB` + leitura de `magic`/`color` num bloco na **PSRAM**
(cache miss): no silício isso é ~50-100 ciclos por bloco →
**17-35 M de ciclos ≈ 0,1-0,2 s** só nesse trecho, e o mesmo trabalho se
repete a cada vez que o aparelho fica ocioso (com a bateria pagando).

Esse é o número que justifica G3: o GC ocioso **não sabe que o heap não
mudou** e refaz 3 épocas a cada acordar.

### 2.3 Em alocação/liberação (o que domina o custo de heap)

| operação | instruções Xtensa | observação |
|---|---|---|
| `poolalloc` (melhor caminho) | 228 | busca em árvore BST de blocos livres + split + `ilock` |
| `poolfree` | 95 | coalesce com vizinhos |
| `destroy` | 63 | refcount + `t->free` |
| `nheap`/`heap` | 35/46 | |
| **total por `ref` novo + morte** | **~420** | ≈ 6-10 instruções de Dis equivalentes |
| medido no bench (QEMU) | 7,1 µs por `ref` | vs 1,16 µs por iteração de laço |

Um laço de UI que aloca um `ref`/`array`/`string` por item gasta mais no
alocador do que na lógica. É aqui que uma arena ou free-list rende — não
no coletor.

---

## 3. As cinco opções, na ordem pedida

Para cada uma: o que é, o que ganha, o que arrisca, o que muda no
`Type`/`Heap`, e o número estimado neste port.

### G1. Portão melhor: por bytes alocados, não por passos

**Hoje**: 1/256 fatias (≈1/524k instruções) + `memlow()` inalcançável.

**Proposta** (duas partes independentes):

* **G1a — `memlowpass(n)`** (é o que o InferNode fez no PR #845, ver
  `infernode-notes.md`): passado 3/4 do heap, coleta em toda fatia;
  passado 1/2, uma em oito. Substitui o `memlow()` booleano. O
  comentário deles é o argumento: com o `memlow()` simples, um programa
  grande com o heap passado da metade fazia o coletor "marcar o heap
  inteiro de novo e de novo", **75% da CPU** numa página com 400 MB de
  heap JS.
* **G1b — portão por alocação**: contar bytes alocados desde a última
  coleta (`heapactivity()` = `heapmem->nalloc + nfree`, ou um contador
  incrementado no `nheap`) e só rodar quando
  `alocado_desde > heap_vivo/2` (ou um mínimo de 64 KB). Isso desacopla
  o GC da taxa de instruções: um laço que só soma nunca coleta; um que
  aloca 1 MB coleta.
* **G1c — limite real**: `memlow()`/`memusehigh()` comparam com 8 MB/15 MB;
  trocar por um teto de verdade (ex. 3 MB de heap vivo) para o GC ser
  *pressionado* antes de o `xalloc` falhar (o `poolalloc` devolve `nil`
  → `error(exHeap)` → prog quebrado).

**Ganha**: elimina o caso patológico (heap grande → coleta por fatia) e
torna a coleta proporcional ao lixo. No regime atual (heap de 1 MB), o
ganho de CPU é ~0 (já é raro); o ganho é **não regredir** quando o heap
crescer (fontes, imagens, terminal) e não morrer de `exHeap`.
**Risco**: baixo. Errar o limiar só muda a frequência.
**Esforço**: 2-3 h. **Teste**: `bench.dis` (taxa não pode cair),
`perf: gc` (fatias/épocas), Mesa (hash de frame), um programa que aloca
em laço até 2 MB (não pode dar `exHeap`).

### G2. Incremental/fatiado: já é; o que falta é `marklist` inteira

O `mark` já é incremental por fatia e o `rungc` já é chamado entre
fatias. **Não há o que fatiar além disso** — com uma exceção real: o
`marklist` (`gc.c:175`) limita a lista ao `visit` restante e deixa a
cauda como `propagator`, para ser retomada quando a varredura chegar
nela. Como lista feita por *prepend* tem as células **abaixo** do head
(o sweep anda para cima), a lista anda **uma fatia por passagem**:

* InferNode mediu **54 passagens por época** com a `lexicon` do `wm/osk`
  no heap (250 mil objetos); depois de marcar a lista inteira de uma vez,
  **5 passagens** (fonte: commit `28a8c6a`, `docs/history` e o diff de
  `gc.c` em `infernode-notes.md`);
* no nosso caso: a Mesa usa listas pequenas (Tk em C), então o efeito é
  menor, mas o `sh` e o `mesa.b` (listas de fichas/linhas) usam listas.

**Proposta**: portar a `marklist` do InferNode (marca a lista toda
"cobrando" do `visit`, para quando a célula já é `mutator`). É uma
mudança de ~20 linhas, local, sem tocar em `Heap`/`Type`.
**Ganha**: menos passagens por época (3 → 1-2), portanto menos varredura
e menos latência para liberar um ciclo.
**Risco**: baixo-médio (é o coração do coletor). **Teste**: `bench`
(contadores de varredura/época devem cair), Mesa, `gc_cycle_test`
equivalente (alocar 1000 ciclos e conferir que somem), rodar 10 min sem
`panic`.
**Sobre "AST/ref"**: o `ref` do Dis não tem AST; o risco real é a
invariante "célula já `mutator` foi marcada nesta época" — ela vale
porque `cons()` marca a cauda que recebe e listas não mudam depois
(é o argumento do próprio InferNode; vale conferir no nosso `cons`:
`xec.c:cons()` faz `Setmark(D2H(lv))`, sim).

### G3. GC ocioso só quando o heap mudou (o maior ganho medido)

**Hoje**: `execatidle()` roda até 3 épocas toda vez que a VM fica sem
trabalho, mesmo com o heap idêntico. Medido: 113 varreduras em 12 s na
Mesa (§2.2), ~2 inspeções por instrução.

**Proposta** (é o commit `28a8c6a` do InferNode, `os/port/dis.c`):

```
heapactivity()      -> heapmem->nalloc + nfree   (os/port/alloc.c)
idlegcpending()     -> gcruns() && (heap mudou desde a última rodada)
idlegcwait()        -> ms até poder começar outra rodada (Idlegcgap=60s)
idlegc()            -> 3 épocas a partir de gccolor, parando se houver trabalho;
                       ao terminar: idleseen = heapactivity(); idlenext = now + gap
vmachine()          -> no ocioso: tsleep(Idlegcms=10ms) e depois idlegc()
```

Detalhes que o InferNode aprendeu na prática e valem para nós:

* contar as 3 épocas **a partir do `gccolor` do início da rodada** (não
  "3 épocas desde a última mudança"): num desktop que aloca e libera
  dezenas de objetos por segundo, a contagem reiniciava a cada acordar e
  a rodada nunca terminava (QEMU deles: 185 épocas em 2 min parados);
* um intervalo mínimo entre rodadas (`Idlegcgap` = 60 s) para o
  aparelho ocioso não coletar sem parar (bateria!);
* no QEMU deles **nenhuma época terminava** com a regra do emu; aqui
  terminam (37 em 12 s), mas ao custo de 348 mil inspeções.

**Ganha**: corta ~100% do trabalho de GC ocioso quando o heap não mudou —
no nosso caso, é a maior parte das 113 varreduras. Em bateria: menos
acordar de PSRAM/CPU. Latência de liberar ciclo: no pior caso
`Idlegcgap` + 3 épocas (aqui, ~60 s + ~1 s).
**Risco**: baixo (é política, não invariante). **Teste**: `perf: gc`
(varreduras/épocas caem no ocioso), Mesa 5 min ociosa (heap não pode
crescer sem limite), um programa que cria ciclos e confere que somem em
≤ 2 min.

### G4. Liberar cadeia funda de uma vez (destruir sem recursão)

**Hoje**: `destroy()` (`heap.c:225`) tem
`if(--h->ref > 0 || gchalt > 64) return;` — com `gchalt > 64` (dentro de
um sweep) ou em cadeia mais funda que a pilha C, o bloco é **abandonado
para o coletor**. Com o GC rodando 1/524k instruções, uma lista de 4000
células descartada de uma vez fica presa por muito tempo (e um ciclo que
segura memória grande, idem).

**Proposta** (PR #829 do InferNode): fila `dq[]` de `Heap*`; `destroy()`
recursa até `DDEPTH=64` e depois enfileira; o `destroy()` mais externo
drena a fila. Sem mudança em `Type`/`Heap`.
**Ganha**: memória devolvida na hora em estruturas fundas; menos pressão
no coletor. **Risco**: baixo. **Teste**: alocar/derrubar 100 cadeias de
4000 elos e conferir `heapmem->cursize` (o teste `destructor_test.b` do
InferNode é o modelo).

### G5. Arena /*free-list* para objetos jovens (o ganho de alocação)

**Hoje**: cada objeto = `poolalloc` (228 instruções, busca em árvore,
`ilock`, split) e cada morte = `poolfree` (95, coalesce). Medido: 7,1 µs
por `ref` no QEMU.

**Proposta A (barata, 1-2 dias)**: **free-list por classe de tamanho**
na frente do `poolalloc` — 16/32/64/128/256 B, encadeada no próprio
bloco liberado (o `Heap` já tem 16 B; um `next` em cima do payload
funciona porque o bloco está morto). Mantém o pool e o `rungc` intactos
(os blocos continuam `MAGIC_A`/`MAGIC_F`? não: blocos na free-list
ficam fora do pool, então **o sweep não os vê** — é preciso marcá-los
como `MAGIC_F` ou mantê-los numa lista que o sweep ignora, e devolvê-los
ao pool se a lista encher).
**Ganha estimado**: `poolalloc` de 228 → ~40 instruções, `poolfree` de
95 → ~15: **~5 instruções de Dis equivalentes por alocação** (~70% do
custo de alocação). No compose da Mesa, que aloca muito, isso é
**3-8% do tempo**. **Risco**: médio (invariantes do pool/sweep).
**Teste**: `bench alloc/obj` (taxa), `perf: gc`, 10 min de Mesa.

**Proposta B (estrutural, 1-2 semanas)**: **arena *bump*** de 64-128 KB
**na DRAM** para objetos pequenos, com o sweep ciente (a arena é um
"chunk" especial; objetos marcados sobrevivem a uma "promoção" para o
pool). É o análogo de um berçário, mas **sem evacuação**: como o
refcount já libera a maioria, a arena só precisa de um `free` diferido
(marcar e, no fim da época, recuperar os não marcados — que já é o que o
sweep faz).
**Ganha**: alocação ~10 instruções, objetos quentes em DRAM (cache hit)
em vez de PSRAM — o que também barateia `movp`/`indw` neles.
**Risco**: alto (é um segundo alocador dentro do heap do GC; o sweep tem
que andar as duas regiões). **Só com um plano de teste sério.**

### G6. Geracional (jovem/velho): **não vale a pena aqui**

O argumento clássico de GC geracional é: a maioria dos objetos morre
jovem e o refcount não os libera (em Java/JS). No Dis **o refcount já
libera na hora**. O que sobra para o coletor são ciclos, e um ciclo só
pode ser detectado quando *todos* os seus membros estão mortos — não há
"promoção" que ajude: um objeto em ciclo é alcançável por si mesmo, então
ele seria promovido para o velho e continuaria lá.

O que faria sentido é o **inverso**: separar "objetos que podem estar em
ciclo" (tipos com campo `ref` para o próprio tipo, ou simplesmente todos
os `ref` de ADT) e coletar só esses com mais frequência. Custo: um bit
por tipo (`Type.kind`), decidido no load; ganho: varredura menor. Como o
nosso heap é 1-3 mil blocos, o ganho é ~nada. **Não fazer.**

Se o objetivo for "reduzir pausa", a resposta é G2/G3 (menos passagens,
coleta só quando muda), não gerações.

### G7. Tri-color concorrente com write barrier (estilo Go): já é o desenho

O coletor **é** tricolor incremental com barreira de escrita
(`Setmark` em todo store de ponteiro) e varredura fatiada. O que o Go
tem a mais:

* **concorrência real** (goroutines rodando em outros núcleos durante o
  mark) — impossível aqui: 1 núcleo, VM cooperativa, e o mutador só roda
  quando o interpretador roda. Fatiar entre `sched()` é exatamente o que
  o `rungc` já faz;
* **barreira de saturação + assist** — não se aplica (sem alocação
  concorrente);
* **`mark` assistido pelo mutador** (o mutador marca o que aloca) — aqui
  o análogo já existe: objeto novo nasce `mutator` e é "vivo por
  construção" na época.

Único ganho possível: **encurtar a fatia** (`quanta`) para reduzir a
latência de uma passagem e **mover a coleta para o ocioso** (G3). Feito
isso, não há mais nada de "concorrente" a fazer. **Não fazer.**

### G8. Região/arena por módulo (código e strings read-only)

O pedido: "os módulos Dis são imutáveis — o código e as strings podem
viver numa região read-only, aliviando o GC".

Realidade neste port:

* `Module.prog` (o array de `Inst`) e `Module.type[]` **já estão fora do
  heap do GC** (`malloc`/`mainmem`), então não pesam no sweep. O que
  pesa é **onde** eles estão: na PSRAM. Movê-los para a DRAM é a
  proposta P4 do `dis-performance.md` (ganho de cache, não de GC);
* as **strings literais** de um módulo ficam no `MP` (`Module.origmp` +
  cópia por instância), que está no heap do Dis e é **mutável** (Limbo
  permite `s[0] = ...`? strings são imutáveis, mas `MP` tem variáveis
  globais do módulo, sim). Uma "região read-only para literais" exigiria
  separar `origmp` em parte imutável (literais/tipos) e parte mutável
  (globais) — o formato `.dis` já separa os dados, mas o `readmod` copia
  tudo junto. **Risco alto, ganho pequeno** (as strings de UI são
  alocadas em tempo de execução, não literais);
* **arena por módulo para o `MP`**: o `MP` é um bloco só por instância,
  já contíguo. Não há o que ganhar.

**Veredito**: a parte útil dessa ideia é *colocação* (DRAM vs PSRAM) e
*compartilhamento* (`SHAREMP`: módulos com `rt & SHAREMP` compartilham o
`MP` entre instâncias — o `sh` do Inferno usa), não GC. **Não fazer como
estratégia de GC.**

---

## 4. Plano para o Dis deste port (ordem de execução)

Cada passo é independente e tem teste próprio; nenhum exige mudar
`Type`/`Heap`/formato de `.dis`.

| passo | o que | por que primeiro | teste |
|---|---|---|---|
| 1 | **G3** GC ocioso: `heapactivity()` + `idlegc()` + `Idlegcgap` | maior ganho medido (113 → ~5 varreduras por boot), risco baixo, é política | `perf: gc` no boot e 5 min ocioso; Mesa; ciclo somem em ≤ 2 min |
| 2 | **G1a/G1c** `memlowpass()` + limite real | evita o caso patológico e o `exHeap`; 20 linhas | `bench` + alocar 2 MB em laço |
| 3 | **G4** fila de `destroy` (DDEPTH=64) | corrige memória presa em cadeia funda; 40 linhas, teste claro | 100 cadeias de 4000 elos; `cursize` volta |
| 4 | **G2** `marklist` inteira | menos passagens por época (3 → 1-2) | varreduras/época; Mesa; `sh` com listas |
| 5 | **G5A** free-list por tamanho | 70% do custo de alocação; mexe no pool | `bench alloc`, `perf: gc`, 10 min Mesa |
| 6 | **G1b** portão por bytes alocados | desacopla GC da taxa de instruções | `bench` (laço puro não coleta; alocador coleta) |
| — | G5B (arena DRAM), G6, G7, G8 | **não** agora: risco alto / ganho ~0 | — |

Estimativa de ganho total dos passos 1-4: **~0 no tempo de CPU de um
compose** (o GC já é raro no caminho quente) e **~100% do desperdício
ocioso** (que no silício é PSRAM e bateria), mais a memória de cadeias
fundas de volta. Os passos 5-6 é que mexem em tempo de CPU
(3-8% do compose que aloca muito).

---

## 5. O que já existe para medir (não precisa inventar)

* `perf: gc fatias=<gcnruns> varreduras=<gcsweeps> epocas=<gcepochs>`
  no fim do primeiro refresh (`perf.c`, dump de `perf: gc`).
* `beat: ... mem=87KB/428` — `heapmem->cursize` e nº de blocos
  (`poolread`), a cada 5 s.
* `DISPROF` conta instruções (ver `dis-performance.md §7`) para
  normalizar "fatias por milhão de instruções".
* `gcidle`, `gcidlepass`, `gcpartial`, `gcbroken`, `gchalted` já são
  contadores globais (`dis.c`/`gc.c`): dá para imprimir no `perf: gc`
  sem custo.

Um `/dev/heaptypes` (como o do InferNode, `libinterp/heapaudit.c`) —
objetos vivos por tipo e módulo + os contadores do coletor — é o
instrumento que falta para achar vazamento de Limbo. Não é pré-requisito
de nenhum passo acima, mas é o que responde "por que o heap cresceu".
