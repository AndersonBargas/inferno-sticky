# Linguagem visual **Mesa** — Inferno no hardware portátil

> **English summary — the body of this document is in Portuguese.** It is the
> design document as written during development; this summary is the reference.
>
> **What it is.** The visual language ("form") of Mesa, the e-ink interface of
> the port: screen model, four-tone palette, space grid, typography, components,
> navigation, identity, and the contract between design and firmware. It extends
> the interaction work in [`ux-design.md`](ux-design.md), and where the two
> disagree this document wins.
>
> **What it decides.** Cards instead of windows (one card at a time, fixed
> addresses 01–08, no z-order, no overlap); a four-tone system where gray is
> immutable structure and everything that changes must land on ink or paper (the
> "paper rule": a changed pixel may only end at L0/L3, otherwise the refresh must
> be a full gray one); a two-ruler chrome (32 px ruler + 24 px spine); a layout
> that does not reflow when data changes; state expressed as a stroke, never as
> fill; typography 26/19/15/13 plus 6×13; an 8 px design grid on a 400×240
> logical screen. It also corrects `ux-design.md`: partial refresh works per
> pixel and costs ~0.93 s, not a region-wide 0.6 s.
>
> **What remains open.** Ghosting cleanup policy, the partial waveform/LUT, the
> widget budget of future cards, rotation/scale, and a few surface decisions
> recorded in §12.6 (round 83) and §12.7 (round 85): the wall clock belongs to
> the ruler, the battery is a glyph and not a tab, and panels show live data.
> Mockups live in `out/vl-*.png` (not versioned).

**O que este documento é.** A linguagem visual do Inferno no reTerminal Sticky: o que a tela
mostra, com que traço, em que tom e por quê. Não é documento de kernel: as decisões partem das
medidas reais do port (`docs/port-plan.md` §56, §57, §59, §61, §66) e dos mockups `out/vl-*.png`.
Onde ele encosta no firmware, o pedido está numerado em §10 — e não é código.

**Relação com o `ux-design.md`.** O `ux-design.md` especifica a *interação* (estados, sons, custos,
checklist). Este documento especifica a *forma*: modelo de tela, tons, tipografia, componentes,
navegação e identidade. Os dois compartilham as mesmas medidas de hardware e o mesmo piso de
1,22 s; onde divergem, vale o que está aqui para a camada visual, e o §10 é o ponto de junção.

**Uma correção que muda tudo.** O `ux-design.md` §2.4 supõe que o refresh parcial mono *apaga* os
cinzas da janela atualizada, e por isso manda desenhar em 2 tons tudo o que usa parcial. O
`port-plan.md` §61.8.6, que implementou e validou o `EPDPARTIAL` (`0x22=0xFC`), mostra outra coisa:
o controlador só aciona o pixel que **mudou**; cinza que não muda **fica no vidro**. A restrição
real é por pixel, não por região:

> **Regra do papel.** Um pixel que muda só pode terminar em **L0** (tinta) ou **L3** (papel). Se o
> destino é cinza (L1/L2), o refresh tem de ser **grey completo**. Cinza é permitido em tudo o que
> **não** muda durante o regime parcial; tudo o que muda tem de estar sobre papel.

Isso não é um detalhe: é o que permite ter os 4 tons **e** o caminho rápido ao mesmo tempo, e é a
base do modo híbrido (§7). Também corrige o número: o parcial não é 0,6 s — o LUT é ~600 ms, mas a
operação completa custa **~0,93 s** (init + planos + waveform + power-off, §61.8.6). O ganho sobre o
full é de ~0,5 s; o ganho *visual* é maior: só a área alterada pisca.

**Regra de leitura.** Todo número em px é **lógico** (400×240), salvo "(fís.)" para o painel
(800×480). 1 px lógico = 2×2 físicos = 0,216 mm. Nada aqui supõe 60 fps, sombra, transparência ou
animação. Os mockups mostram exatamente 4 níveis (0/110/176/250) e texto 1-bit: é o que o vidro
mostra, não uma idealização.

---

## 0. O que a tela é

| Item | Número | Fonte |
|---|---|---|
| Painel | 3,97", 800×480, **235 ppi**, 4 níveis | Seeed |
| Framebuffer | 400×240 GREY8 → 2×2 no painel | §56 |
| 4 níveis | `v>>6`: 0x00–0x3F / 0x40–0x7F / 0x80–0xBF / 0xC0–0xFF | §56.1 |
| Waveform grey | **1.220 ms** (piso do vidro) | §61.8 |
| Refresh completo | **1.424 ms** de painel; 1,55–2,0 s de ação | §61.8 |
| Partial mono | **~930 ms** (est.: 30+12+46+102+600+140) | §61.8.6 |
| Planos (build + SPI) | 163 ms (102 + 61) | §61.8 |
| Silêncio antes do refresh | 100 ms (`EPDQUIET`) | §61.7 |
| Desenho do `wm` | 36–485 ms | §61.8 |
| Toque → evento | 10–30 ms (est.; poll do GT911 ~10 ms) | §57 |
| FS | **12 MB** de partição, 118 qids / 103 arquivos / 257 KB | §66.5 |
| Fontes no FS | lucidasans latin1.6/.7/.8/.10/.13 + misc 6x13 | `rootimg/fonts` |
| Botões | 3: Power/AI GPIO4, ↑ GPIO5, ↓ GPIO6 (sem driver) | Seeed |
| Buzzer | passivo, GPIO48 (`#S`), `hz`/`ms` | §60 |

**O que mudou desde o `ux-design.md`:**

1. **O parcial é por pixel** (§61.8.6): a regra do papel substitui a "regra dos 2 tons por região".
2. **O FS saiu do teto de 262 KB**: a partição `rootfs` tem 12 MB (§66.5). O desenho pode contar
   com a árvore, a palavra "inferno" e as fotos no FS — o que antes era luxo.
3. **O parcial custa ~0,93 s, não 0,7 s**: a estimativa do `ux-design.md` §2.1 era otimista. O
   documento usa 0,93 s e trata o parcial como *economia de flash*, não como tempo de resposta.

**O que este documento assume:**

1. O custo é do **waveform**, não da área: um retângulo de 20×10 custa o mesmo que a tela inteira em
   grey. Não existe "atualizar só o relógio" em grey.
2. O único canal abaixo de ~50 ms é o **som**. O vidro não confirma um toque antes de ~1,4 s.
3. Durante o waveform o vidro **pisca**; texto nesse intervalo não é lido. Nada é projetado para ser
   lido ali.
4. **Cinza é estrutura**; tinta é o que muda (regra do papel, acima).
5. A tela lógica é 400×240: 0,216 mm por pixel; a grade de projeto é de **8 px**.

---

## 1. Princípios

### 1.1 A tese

E-ink não é um display lento; é um **display de estado**. A interface não deve tentar parecer
rápida — deve ser **previsível**. A metáfora que organiza tudo:

> **A tela é uma folha impressa. O waveform é a impressora. O que está no vidro é o estado; o que
> não mudou não é reimpresso.**

Numa janela, a tela é uma *vista* para um processo: ela pode estar desatualizada, coberta, em
segundo plano. Numa ficha, a tela é a **própria folha**: o que está impresso é o estado atual, com
data e regime. Não há "atrás", não há "carregando", não há "minimizado".

### 1.2 O que "retido" significa para o usuário

| O que o usuário percebe | O que o sistema faz |
|---|---|
| A página onde parou continua lá | a ficha guarda página, cursor, nota e rolagem ao sair |
| Voltar é reabrir a mesma folha, não recarregar | abrir = 1 transação; nenhum app é remontado |
| O número da ficha não muda | endereço fixo 01–07, impresso na pestana e na lombada |
| O carimbo diz quando aquilo foi impresso | toda ficha tem `há N · 2 tons` no rodapé |
| Só o que mudou muda | o regime parcial aciona apenas os pixels alterados |

**Retido não é "cache".** É uma promessa de leitura: o vidro nunca mostra um estado que o sistema
não tem, e nunca esquece um estado que o usuário viu. Sair de uma ficha não a destrói; abrir outra
não a apaga.

### 1.3 Por que fichas e não janelas

| Janela | Ficha |
|---|---|
| contêiner de processo | superfície de estado |
| sobrepõe, move, redimensiona | ocupa o palco inteiro; não move, não redimensiona |
| z-order (quem está na frente) | endereço fixo (01–07) e uma folha por vez |
| chrome por janela: titlebar 24 + X + □ | chrome global: régua 32 + lombada 24 |
| fechar = destruir | sair = deixar na mesa; o estado fica |
| levantar = recompor (2 refreshes) | abrir = 1 transação |
| pode ficar atrás | não existe "atrás" |
| multi-tarefa | uma ficha por vez — a tela é uma |
| diálogo flutua | decisão é um **estado** da ficha (§4.11) |

Duas janelas em 400×240 dão 190 px cada: inútil. Uma sobre a outra esconde a de baixo e custa
1,42 s para levantar. O z-order é uma dívida de 1,42 s por toque — e a dívida não tem perdão no
e-ink.

### 1.4 Os seis princípios

| # | Princípio | Consequência prática | Como testar |
|---|---|---|---|
| **P1** | **Um gesto, um estado** | o `wm` abre uma transação por gesto e publica um frame | `gap=` do log `epd`: 1 refresh por ação |
| **P2** | **Cinza não muda; tinta muda** | cinza só em estrutura estática; valores e foco em L0/L3 | revisão: todo pixel que muda tem destino L0/L3 |
| **P3** | **Nada esvazia** | a ficha mostra a última versão + carimbo; nunca um placeholder | nenhum spinner, nenhum esqueleto, nenhum "—" sem motivo |
| **P4** | **O layout não responde ao dado** | campos fixos; o valor muda dentro do campo, o resto não se move | comparar dois frames com dados diferentes: mesma geometria |
| **P5** | **Estado é traço, não preenchimento** | foco = borda 2 px, espinha 4 px ou linha invertida; nunca um cinza de fundo | nenhum estado exige L1/L2 no destino |
| **P6** | **O som confirma, o vidro registra** | ack ≤120 ms; o vidro mostra o resultado, não "carregando" | 100% das ações com tick; nenhuma espera sem gaveta |

P2 é o princípio que o hardware impõe; P3 e P4 são o que o usuário sente como "retido"; P6 é o que
impede a tela de mentir sobre o tempo.

---

## 2. Modelo de tela

### 2.1 O custo de uma janela

1. **Sobreposição** exige composição: quem está por cima precisa ser redesenhado, e recompor custa
   um refresh inteiro (o `wm` atual às vezes parte em dois → 2,9 s).
2. **Levantar** uma janela é um gesto que não muda estado nenhum: paga 1,42 s para reordenar.
3. **Mover/redimensionar** por arrasto não tem feedback durante o gesto e custa 1,42 s por quadro.
4. **Titlebar + X + □** custam 24 px de altura *por janela* e um alvo de 24 px para o dedo.
5. **Fechar** destrói o estado; reabrir recarrega. No e-ink, isso é o oposto de retido.

### 2.2 Três modelos

**M1 — Maço de fichas (uma por vez + mesa raiz).**

```
 mesa (raiz, mosaico fixo)                 ficha aberta (palco)
 ┌───────────────────────────────┐        ┌───────────────────────────────┐
 │ 01 ambiente      06 sistema   │        │ 02 log            14:32  ▮    │
 │                               │  ───►  │                               │
 │ 02 log           03 notas     │        │  corpo 168 · 384×159 úteis    │
 │                               │        │                               │
 └───────────────────────────────┘        │ carimbo  há 0 s · 2 tons      │
                                          │ lombada  ‹ mesa  01..07       │
                                          └───────────────────────────────┘
```

| Prós | Contras |
|---|---|
| área máxima para o conteúdo (400×168) | não mostra duas fichas ao mesmo tempo |
| 1 refresh por troca; o cartão é a unidade de refresh | trocar de ficha custa 1,42 s |
| estado sem ambiguidade: uma folha, um endereço | precisa de um lançador (índice/pestanas) |
| o chrome é global (régua + lombada), não por janela | telas de comparação (A×B) não existem |

**M2 — Grade de painéis vivos.**

```
 ┌───────────────┬───────────────┐
 │ 01 ambiente   │ 02 log        │   células vivas; toque expande no lugar
 ├───────────────┼───────────────┤   (sem pilha, sem profundidade)
 │ 06 sistema    │ 03 notas      │
 └───────────────┴───────────────┘
```

| Prós | Contras |
|---|---|
| visão geral; nada escondido | célula de 190×100 = 29 caracteres em `Voz`: cabe um valor, não uma lista |
| uma tela só, zero navegação | 4 células vivas = 4 carimbos e 4 ritmos na mesma folha |
| o "desktop" é literal | expandir uma célula reflui a grade inteira (full + 1,42 s) |
| | foco ambíguo com 3 botões (↑↓ não percorrem 2 colunas) |

**M3 — Dashboard fixo + painel de detalhe.**

```
 ┌──────────┬────────────────────────────┐
 │ resumo   │ detalhe                    │  duas regiões mudam por gesto
 │ fixo     │ (troca a cada seleção)     │  = 2 zonas de refresh
 │ 96 px    │ 288 px                     │
 └──────────┴────────────────────────────┘
```

| Prós | Contras |
|---|---|
| contexto sempre visível | 2 regiões mudam por gesto → 2 refreshes ou 1 composição grande |
| o resumo ancora a orientação | 288 px = 30 caracteres em `Voz`; apertado |
| | o resumo precisa ser redesenhado a cada seleção |

### 2.3 Recomendação: **M1 — maço de fichas, com a mesa em mosaico**

O modelo é o **maço**: existe um maço de fichas numeradas, a mesa é a raiz, e **uma ficha por vez**
é aberta no palco. A mesa não é uma grade de ícones: é um **mosaico fixo de 4 painéis vivos**
(herança do M2, mas estático e só na raiz). O M3 é rejeitado porque parte a tela em duas regiões que
mudam juntas — o oposto de P1.

- **Profundidade 1.** A mesa é a raiz; a ficha aberta é o nível 1. O índice é um **mapa** (não um
  nível de pilha); as pestanas são atalhos. Não há histórico: voltar é sempre "mesa".
- **Por que não uma pilha?** Com 400×240 e 1,42 s por transição, uma pilha de 3+ níveis é um
  labirinto caro. Se um app futuro precisar de drill-down, ele ganha **um** nível (2 no total) e a
  lombada nomeia o destino (`‹ sistema`).
- **A mesa é leitura, não lançador.** Os 4 painéis são instrumentos (ambiente, sistema, log, notas);
  abrir é toque, pestana numerada ou `Power` com o painel em foco.

### 2.4 O mapa

```
mesa (raiz)
 ├─ 01 ambiente   painel ──toque──► ficha 01
 ├─ 02 log        painel ──toque──► ficha 02
 ├─ 03 notas      painel ──toque──► ficha 03
 ├─ 06 sistema    painel ──toque──► ficha 06
 └─ índice (mapa) ──toque/Power──► ficha 01..07
      └─ 04 leitor · 05 calculadora · 07 sobre  (só no índice)

pestanas 01..08 (lombada) ──toque──► ficha correspondente
       └─ 09 energia ● NÃO tem pestana: abre pelo ÍCONE DA BATERIA na régua
```

| # | ficha | papel | resumo no índice |
|---|---|---|---|
| 01 | ambiente | relógio RTC + SHT40 | `23,4° · 48 %` |
| 02 | log | console do kernel | `12 novas` |
| 03 | notas | captura curta | `3` |
| 04 | leitor | texto paginado | `p. 12/90` |
| 05 | calculadora | aritmética curta | `—` |
| 06 | sistema | som, memória, versão (a bateria saiu daqui no 83) | `821/8212 KB` |
| 07 | sobre | identidade e versão | `4e` |
| 08 | terminal | sh de verdade (`/dis/sh.dis`) | pestana 08 |
| 09 | energia | BQ27220 + tendência + autonomia + perfil | **ícone da bateria**, não pestana |

**Endereços fixos.** O sistema reserva 01–09; apps carregados depois recebem ≥10, aparecem no índice
(paginado de 7 em 7) e **não** entram nas pestanas. O endereço é a identidade: `02` é sempre o log.

**A 09 é do ícone, não da lombada (round 85).** A lombada é o *índice do maço*: 8 pestanas (01–08,
38 px cada) e nenhum número gasto com a bateria. A ficha 09 é um **instrumento**, não uma ficha do
maço: abre pelo **ícone da bateria** na régua (alvo de 40×32, em qualquer view) e, aberta, o
quadrado da régua mostra o **símbolo de bateria** (contorno + nível real) no lugar do número. O
rodapé da ficha 06 diz `energia: ícone da régua` — nunca mais "pestana 09".

### 2.5 O que não existe

| Proibido | Motivo |
|---|---|
| sobreposição / z-order | cada composição custa um refresh; e a tela é uma só |
| arrastar, redimensionar | sem feedback durante o gesto; 1,42 s por quadro |
| minimizar / barra de tarefas | a mesa já é o "desktop"; a ficha não some, ela volta |
| diálogo modal flutuante | decisão é estado da ficha (§4.11) |
| hover, pressed, caret piscando | não chegam a tempo; piscar = refresh infinito |
| rolagem por pixel | paginação é a única rolagem honesta |
| transição / animação | o flash já é a transição |
| esqueleto / spinner / placeholder | P3: o último estado fica; o carimbo diz a idade |
| ícone de app / dock | número e nome; a identidade é a árvore, não um ícone |

---

## 3. Sistema de design (tokens)

### 3.1 Os quatro tons

| Nível | Mockup | Byte no FB | Papel | Onde | Nunca |
|---|---|---|---|---|---|
| **L0** | 0 | 0x00–0x3F | **tinta** | texto, fios, bordas, pestana, inversões, foco | fundos grandes (fantasma) |
| **L1** | 110 | 0x40–0x7F | **meia-tinta** | campo de identidade (Sobre), moldura da foto | texto |
| **L2** | 176 | 0x80–0xBF | **estrutura** | banda de rótulo, barras da prancha | texto que muda |
| **L3** | 250 | 0xC0–0xFF | **papel** | fundo, campos, carimbo | — |

**Papéis semânticos** (o que cada nome quer dizer):

| Papel | Nível | Exemplo |
|---|---|---|
| **fundo** | L3 papel | a mesa, o corpo da ficha, o campo |
| **superfície** | L2 estrutura (ou L1 meia-tinta) | banda de rótulo; campo de identidade e moldura de foto (L1) |
| **borda** | L0 tinta | 1 px normal, 2 px em foco |
| **texto** | L0 tinta | sempre sobre L3 (ou sobre L2 estático) |
| **destaque** | L0 tinta invertida | linha do índice, pestana, corrente; área pequena, nunca fundo grande |

Contraste (sRGB dos níveis do mockup; no vidro o contraste real é menor — comparar com
`out/panel-toolbar.jpg`):

| Par | Razão | Uso |
|---|---|---|
| L0 sobre L3 | **20,1:1** | texto, fios — o padrão |
| L0 sobre L2 | **9,7:1** | rótulo na banda |
| L3 sobre L1 | 4,9:1 | marca e título no campo de identidade |
| L0 sobre L1 | 4,1:1 | só grafismo e título grande; nunca corpo |
| L3 sobre L2 | 2,1:1 | **proibido** para texto |

**Regras dos tons:**

1. **Texto sempre sobre papel.** Rótulo sobre L2 só se for **estático** (não muda no regime parcial).
2. **Cinza é estrutura.** Banda de rótulo, moldura, campo de identidade. Nada que mude de valor.
3. **Fio é L0**, não L2: fio L0 é estável e sobrevive à inversão de uma linha (o fio continua preto).
4. **Inversão só em L0/L3.** Uma linha invertida (fundo L0, texto L3) é 100% tinta e volta a papel
   sem tocar em cinza.
5. **Sem dithering** em texto/UI. A foto é posterizada (§7).

Três armadilhas reais:

1. **`#DDDDDD` vira branco.** `0xDD>>6 = 3`: a barra "cinza" some contra a janela. Use L2 de
   verdade ou um fio L0.
2. **Texto cinza não existe.** L2 sobre L3 tem 2,1:1; a hierarquia é por tamanho, posição e traço.
3. **Nada de Floyd–Steinberg** em texto: vira chuvisco e come a nitidez. A foto usa posterização,
   não dithering.

### 3.2 Espaço e grade

| Token | px lógico | px físico | mm | Uso |
|---|---|---|---|---|
| `s1` | 4 | 8 | 0,86 | gutter da mesa, respiro interno |
| `s2` | 8 | 16 | 1,73 | margem da página, padding de campo |
| `s3` | 12 | 24 | 2,59 | padding de botão, respiro de ficha |
| `s4` | 16 | 32 | 3,46 | banda de rótulo, altura de carimbo |
| `s5` | 24 | 48 | 5,18 | lombada, coluna de número |

- Base **8 px** para posições; **4 px** para paddings e gutter. Nada de layout fluido: cada tela tem
  posições fixas — o custo de recalcular é zero, e a previsibilidade é o produto.
- A grade não aparece no vidro; ela existe para o desenho ser reproduzível.

**As bandas verticais (medidas):**

| Banda | y | Altura | Físico | Conteúdo |
|---|---|---|---|---|
| **régua** | 0–31 | 32 | 64 | pestana, título, relógio, bateria |
| **corpo** | 32–199 | 168 | 336 | a ficha (área útil 384×159) |
| **carimbo** | 200–215 | 16 | 32 | idade + regime + contagem |
| **lombada** | 216–239 | 24 | 48 | voltar, pestanas, marca de mudo |

Total 240. Os fios de 1 px (31, 199, 215) são a última linha da banda de cima; não somam altura.

**As colunas (mesa):** margem 8 · 236 · gutter 4 · 144 · margem 8 = 400. Duas linhas: 92 · 4 · 72.

**A ficha aberta** é full-bleed: 400×168 entre a régua e o carimbo, conteúdo em 384×159 (8 px de
margem). Sem moldura, sem titlebar: a identidade vem da régua e do carimbo.

### 3.3 Raio, canto e sombra

- **Raio: 0.** Canto arredondado de 2–8 px em 4 tons vira escada de 1 px; e "raio grande" é
  vocabulário de Material/iOS, que esta linguagem recusa.
- **Chanfro: 6 px** (12 fís., 1,3 mm) no **canto superior direito** de cada ficha/painel da mesa.
  É um corte de 45°, exato em 1-bit, e a assinatura da ficha ("canto cortado"). Na ficha aberta não
  há chanfro: a página é reta.
- **Sombra: nenhuma.** Profundidade é borda (1 px L0) + banda (L2) + o corte do canto. Não há
  elevação, gradiente, blur ou transparência.
- **Borda:** 1 px normal; **2 px** em foco (botão, campo, painel em foco na mesa). A espinha de foco
  do painel é 4 px dentro do campo.

### 3.4 Tipografia

Só fontes que já estão no FS (custo 0). A escala é a do Inferno, com alturas reais:

| Token | Fonte (`/fonts/...`) | px | Fís. | Linha | Ascent | mm/linha | Uso |
|---|---|---|---|---|---|---|---|
| **Vulto** | lucidasans `latin1.13` (lsr.24) | 26 | 52 | 26 | 21 | 5,6 | o valor único da ficha |
| **Voz** | lucidasans `latin1.10` (lsr.18) | 19 | 38 | **21** | 16 | 4,5 | leitura, corpo de texto |
| **Rótulo** | lucidasans `latin1.8` (lsr.14) | 15 | 30 | 15 | 13 | 3,2 | título, linha, botão |
| **Nota** | lucidasans `latin1.7` (lsr.12) | 13 | 26 | 13 | 11 | 2,8 | rótulo de banda, carimbo |
| **Fio** | misc `latin1.6x13` | 13 | 26 | 13 | 11 | 2,8 | log, números, endereços |

**Regras:**

1. **Sem negrito e sem itálico.** A hierarquia é de tamanho, caixa e posição. (Bold existe no FS, mas
   em 4 tons engorda o traço e come o contraste.)
2. **Título em minúsculas, rótulo em caixa alta.** `log`, `notas`, `sobre` na régua; `AMBIENTE`,
   `SISTEMA` na banda. É a marca do Inferno (tudo minúsculo) com a legibilidade da ficha.
3. **Corpo nunca abaixo de 15 px**; 13 é metadado. No vidro, `Nota` tem 2,8 mm de linha e ~1,9 mm de
   caixa — lê-se a 30 cm, não a 50 cm.
4. **Números em `Fio`** quando precisam alinhar (endereços, colunas, log); valores de instrumento em
   `Vulto`/`Rótulo` com campo fixo.
5. **Campos fixos.** O valor não muda a largura do campo: "23,4°" e "9,8°" ocupam o mesmo retângulo.
   O relógio reserva "88:88". (Os dígitos da Lucida são tabulares; ainda assim, o campo é fixo.)
6. **Sem hifenização, sem justificação.** Quebra à esquerda; 42 caracteres por linha em `Voz` a 384 px;
   53 em `Rótulo`.
7. **Sem caret piscando.** O caret é uma barra 2×14 estática, que só se move quando o texto muda.

### 3.5 Traços e ícones

- **Traço de 1 px**; 2 px só em foco e em setas de 6 px. Nada de ícone preenchido, exceto a
  **pestana** (32×32 L0) e a **árvore** (28×28, branca sobre a pestana).
- **Tamanhos:** 8×8 (selo, ponto), 12×12 (caixa de marca 16×16 com glifo 10×10), 16×16 (marca),
  32×32 (pestana). Setas são chevrons desenhados com 2 linhas de 1 px.
- **Sem família de ícones.** O sistema tem 4 sinais: seta (‹ › ↑ ↓), marca (✗), barra (▮▯) e
  árvore. Tudo o mais é texto. Isso evita o "iconês de app" e mantém a ficha tipográfica.
- **A árvore é o índice.** Na mesa, a pestana mostra a árvore; tocar abre o índice. A árvore é o
  namespace do Inferno, não um logotipo decorativo.

### 3.6 Movimento e som

**Movimento: nenhum.** Duração de transição = 0. Não há fade, slide, escala, ripple, progresso
animado. O único movimento é o waveform, que não é controlável e **é** a confirmação visual.

| Evento | Som | Quando |
|---|---|---|
| commit de toque/botão | 2 kHz, 20 ms | no release válido (não no down) |
| "armando" long-press | 1,5 kHz, 2 × 15 ms | aos 500 ms de pressão |
| ação ignorada (ocupado) | 600 Hz, 12 ms | toque descartado |
| erro / negado | 300 Hz, 120 ms | ao falhar |
| início de limpeza | 800 Hz, 40 ms | no primeiro passe |

O tick sai no release (~150 ms do dedo). Deve haver mute (ficha 06) e o estado **nunca** pode
depender só do som (P3 + acessibilidade). A marca de mudo é um `×` de 7×7 no canto direito da
lombada.

### 3.7 Vocabulário

| Termo | O que é |
|---|---|
| **mesa** | a raiz: mosaico fixo de 4 painéis; a tela quando nenhuma ficha está aberta |
| **ficha** | a unidade de estado e de refresh; tem endereço 01–07 |
| **painel** | uma ficha em miniatura na mesa (236×92, 144×92, 236×72, 144×72) |
| **pestana** | o quadrado preto 32×32 no canto superior esquerdo: árvore (mesa), número (ficha) ou ≡ (índice) |
| **régua** | a banda de 32 px do topo: identidade, título, relógio, bateria |
| **lombada** | a banda de 24 px do rodapé: voltar, pestanas 01–07, mudo |
| **carimbo** | a linha de 16 px do rodapé da ficha: idade + regime + contagem |
| **gaveta** | a faixa de 40 px que cobre carimbo + lombada durante uma operação |
| **campo** | a área branca onde a tinta muda; **banda** é a faixa L2 estática com o rótulo |

---

## 4. Componentes

Anatomia comum: **traço de 1 px**, tinta L0/L3, banda L2 só estática, medidas em px lógicos (físico
= 2×). Todo componente declara o comportamento **2 tons × 4 tons**.

### 4.1 Ficha e painel

```
painel na mesa (236×92)                    ficha aberta (400×168)
┌─────────────────────────────╮            régua ─────────────────────────
│ AMBIENTE                01  │ 16 px      (título na régua; sem banda)
├─────────────────────────────┤            ┌──────────────────────────────┐
│                             │            │  conteúdo 384×159            │
│  campo (L3)                 │ 76 px      │                              │
│                             │            └──────────────────────────────┘
└─────────────────────────────┘            carimbo ───────────────────────
```

| Peça | Lógico | Físico | Nota |
|---|---|---|---|
| Painel (4 combinações) | 236×92 · 144×92 · 236×72 · 144×72 | 472×184 · 288×184 · 472×144 · 288×144 | mosaico fixo |
| Borda | 1 | 2 | 2 px em foco (mesa) |
| Banda de rótulo | 16 | 32 | L2, texto 13 caps + número `Fio` |
| Chanfro | 6 | 12 | canto superior direito |
| Espinha de foco | 4×h | 8 | dentro do campo, à esquerda |
| Carimbo (ficha aberta) | 16 | 32 | fio L0 + texto 13 |
| Área útil da ficha | 384×159 | 768×318 | margem 8 |

**Estados:** normal · **foco** (na mesa: borda 2 px + espinha 4 px) · **sem valor** (`—` + motivo em
`Nota`) · **desatualizada** (valor antigo + carimbo com a idade). **Não tem** pressionado, marcado ou
desabilitado: painel não é botão.

**2 tons × 4 tons:** o painel na mesa é 4 tons (banda L2); a ficha aberta é 2 tons, exceto Sobre
(campo L1) e Foto (moldura L1). A banda nunca muda com o valor: é isso que permite o parcial.

### 4.2 Régua

```
┌────┬──────────────────────────────────────────────┬──────────────┐
│ 02 │ log                                    14:32 │ ▮▮▮▯        │
└────┴──────────────────────────────────────────────┴──────────────┘
 32   8    título 15 px                    relógio    bateria 22×10
```

| Peça | Lógico | Físico |
|---|---|---|
| Régua | 400×32 | 800×64 |
| Pestana | 32×32 | 64×64 |
| Título | x=40, 15 px, máx. 248 px | — |
| Relógio | direita em x=344, 15 px | — |
| Fio vertical | x=354, y=9–23 | — |
| Bateria | 22×10 em x=364 | 44×20 |
| Fio inferior | y=31 | 2 |

**Estados:** a régua não tem foco nem estado. O relógio muda 1×/min (parcial); a bateria, raro. O
título e a pestana só mudam com a ficha (full). O mudo não mora aqui: é o `×` da lombada (§4.3).

**2 tons × 4 tons:** sempre 2 tons — é a condição para o relógio atualizar em parcial. Nada de cinza
na régua, nunca.

### 4.3 Lombada e pestanas

```
┌────────────────────────────────────────────────────────────────────┐
│ ‹ mesa    │ 01 │ 02 │ 03 │ 04 │ 05 │ 06 │ 07 │                ×   │
└────────────────────────────────────────────────────────────────────┘
  88 px         7 × 40 px (40×24 cada)                       7×7
```

| Peça | Lógico | Físico | Nota |
|---|---|---|---|
| Lombada | 400×24 | 800×48 | fio L0 em y=215 |
| Voltar | 88×24 | 176×48 | "‹ destino" 13 px; o destino é nomeado |
| Pestana numerada | 40×24 | 80×48 | 7 alvos; número `Fio` 13 |
| Corrente | 39×18 | 78×36 | fundo L0, número L3 |
| Mudo | 7×7 | 14×14 | só quando mudo |

**Estados:** a corrente (ficha aberta) é L0/L3; as outras são papel. **A pestana não tem foco por
↑↓** — trocar de ficha com ↑↓ custaria 1,42 s por passo; a pestana é toque. A gaveta (§4.9) cobre a
lombada inteira durante uma operação. **Mudo:** `×` 7×7 no canto direito, e só quando mudo.

**2 tons × 4 tons:** sempre 2 tons (o fio e a corrente são L0; o resto, papel).

### 4.4 Lista (índice)

```
01 │ ambiente               23,4° · 48 %
02 │ log                    12 novas
04 │ leitor                 p. 12/90     ← linha em foco (invertida)
```

| Peça | Lógico | Físico |
|---|---|---|
| Linha | 384×23 (+1 fio L0) | 768×46 |
| Coluna do número | 24 | 48 |
| Nome | x=42, 15 px | — |
| Meta | direita em 391, 13 px | — |
| Fio | L0, 1 px | 2 |

**Estados:** normal · **foco** (linha invertida L0/L3; o fio L0 permanece) · **indisponível não
aparece** (nada de item cinza). 7 linhas por página; acima disso, pagina.
**Sem** pressionado, hover ou seleção múltipla.

**2 tons × 4 tons:** 2 tons. A inversão é segura porque o fio é L0 e não há cinza na linha.

### 4.5 Botão

```
┌───────────────┐        ┌───────────────┐
│   descartar   │        │    voltar     │   ← 2 px = ação segura
└───────────────┘        └───────────────┘
```

| Peça | Lógico | Físico | Nota |
|---|---|---|---|
| Altura | 32 | 64 | alvo primário 6,9 mm |
| Padding | 12 | 24 | rótulo 15 centrado |
| Borda | 1 (2 em foco) | 2 (4) | — |
| Largura | 88–104 | 176–208 | mínimo 64 |

**Estados:** normal (borda 1) · **foco** (borda 2) · **armado** (long-press: não pinta; 2 ticks aos
500 ms) · **desabilitado** (borda L2, texto L0, sem tick) · **pressionado: não existe** (o release
é o commit). A **ação segura** é a de traço grosso (2 px): "voltar" numa decisão destrutiva.

**2 tons × 4 tons:** 2 tons. Um botão nunca tem fundo cinza.

### 4.6 Caixa de marca (toggle)

```
som                          ligado  ┌───┐
                                     │ ✗ │   16×16
                                     └───┘
```

| Peça | Lógico | Físico |
|---|---|---|
| Caixa | 16×16 | 32×32 |
| Glifo | 10×10 (✗) | 20×20 |
| Alvo (linha) | 384×32 | 768×64 |

**Estados:** desligada (caixa vazia) · ligada (✗) · **foco** (borda 2) · desabilitada (caixa L2, sem
✗) · **pressionada: não existe**. **Toggle não é um switch deslizante** — é a caixa de marca do
Inferno, que é 1-bit e não precisa de animação. Regra de toque: a linha inteira alterna, não só a
caixa.

**2 tons × 4 tons:** 2 tons; o ✗ é tinta que aparece/apaga (parcial seguro).

### 4.7 Campo de texto e teclado

```
┌──────────────────────────────────────────────┐
│ ligar para o pedro▏                          │  32 px, borda 1/2
└──────────────────────────────────────────────┘
```

| Peça | Lógico | Físico |
|---|---|---|
| Campo | 384×32 | 768×64 |
| Caret | 2×14 (estático) | 4×28 |
| Placeholder | 13 px + fio pontilhado | — |
| Tecla | 38×28 | 76×56 |
| Grade | 10 colunas × 3 linhas | 380×84 |
| Teclas especiais | modo 2 · espaço 5 · del 1 · retorno 2 | — |

**Estados do campo:** vazio (placeholder 13 + fio de 1 px pontilhado) · preenchido · **foco** (borda
2 + caret) · desabilitado (borda L2) · **pressionado: não existe** (o caret não pisca e o campo não
afunda).
**Estados da tecla:** normal · **última tecla** (marca de 10×2 na base, movediça) · modo (`abc`/
`ABC`/`123`) · desabilitada (borda L2). **Não existe tecla "pressionada"**: a marca fica depois do
commit. O teclado é uma **grade** (linhas de 1 px compartilhadas), não uma coleção de botões.

**2 tons × 4 tons:** 2 tons. Cada tecla custa **~1,1 s de ação** (0,93 s de painel + desenho e
silêncio); 18 teclas ≈ **20 s** — não os 12,8 s do `ux-design.md`, que usava 0,6 s. É o que faz de
Notas uma captura curta, não um editor.

### 4.8 Indicador de progresso

```
▮▮▯   2 de 3        ▮▯   1 de 2        ···   (sem estimativa)
```

| Peça | Lógico | Físico |
|---|---|---|
| Segmento | 12×5 | 24×10 |
| Gap | 2 | 4 |
| Passos | 2–4 | — |

**Progresso é contagem de passos, não de tempo.** Um passo = um refresh. Não há barra contínua nem
percentual inventado. Sem estimativa: `···` (três pontos estáticos) e o tempo em texto. Concluído:
some no commit (não fica "100%").

**2 tons × 4 tons:** 2 tons; vive na gaveta.

### 4.9 Gaveta

```
┌──────────────────────────────────────────────────────────────────┐
│ abrindo /lib/viagem.txt                           [ cancelar ]   │
│ ▮▮▯ 2 de 3 · ~1,8 s                                              │
└──────────────────────────────────────────────────────────────────┘
  40 px = carimbo 16 + lombada 24
```

| Peça | Lógico | Físico | Nota |
|---|---|---|---|
| Gaveta | 400×40 | 800×80 | cobre carimbo + lombada, **nunca o corpo** |
| Verbo + objeto | 15 px, x=8, y=217 | — | "abrindo /lib/viagem.txt" |
| Passos | 3×12×5 + "2 de 3" | — | 13 px |
| Estimativa | 13 px | — | "~1,8 s" |
| Cancelar | 81×24 | 162×48 | alvo de 17,5×5,2 mm |

**Estados:** ausente · **ocupada** (cancelável) · **limpando** (não cancelável: "sem cancelar") ·
**erro** (vira aviso, §4.10). A gaveta **não** é um overlay livre: ela ocupa exatamente o carimbo e a
lombada, então nunca esconde conteúdo. É a única coisa que pode cobrir uma ficha.

**2 tons × 4 tons:** 2 tons. A ficha por baixo continua impressa (retida) — é isso que o mockup
`vl-ocupado` mostra.

### 4.10 Vazio e aviso

```
Nenhuma nota.                         ← Voz 19
Toque em escrever para começar.       ← Nota 13
──────────────────────────────────    ← fio L2
┌────────────┐
│  escrever  │                        ← 2 px, alvo 96×32
└────────────┘
sem acentos na v1 · até 80 caracteres ← Nota 13
```

| Peça | Lógico | Físico |
|---|---|---|
| Título | 19 px, x=8, y=76 | — |
| Explicação | 13 px, y=98 | — |
| Ação | 96×32, borda 2 | 192×64 |
| Rodapé | 13 px, y=190 | — |

**Regra do vazio:** uma linha grande, uma linha pequena, **uma** ação. Sem ilustração, sem bloco
centralizado, sem "ops!". O vazio diz o que falta e qual é o próximo toque.

**Aviso:** faixa de 32 px no topo do corpo, L2, uma linha 15 + uma 13 + um alvo ("ver Log"). Aparece
e some com a composição (full); o texto é estático enquanto visível. Erro nunca é um diálogo.

### 4.11 Decisão (substitui o diálogo)

```
comprar cafe, pao e leite            ← a nota continua no vidro
levar guarda-chuva
ligar para o pedro
────────────────────────────────────
Descartar a nota?                    ← Voz 19
o texto não foi salvo.               ← Rótulo 15
┌──────────────┐  ┌───────────────┐
│  descartar   │  │    voltar     │  ← "voltar" com 2 px (ação segura)
└──────────────┘  └───────────────┘
nada foi apagado ainda · Power cancela
```

| Peça | Lógico | Físico |
|---|---|---|
| Corpo da decisão | y=112–198 | — |
| Pergunta | 19 px, y=136 | — |
| Consequência | 15 px, y=156 | — |
| Botões | 32 h, y=164 | 64 |
| Seguro | 2 px de borda | 4 |

**A decisão é um estado da ficha, não uma camada.** O conteúdo anterior fica visível acima do fio;
nada flutua. `Power` e `↑` cancelam; a ação segura tem o traço grosso. Destrutivo nunca é long-press.

**2 tons × 4 tons:** 2 tons.

### 4.12 Índice (o mapa)

```
01 │ ambiente              23,4° · 48 %
02 │ log                   12 novas
03 │ notas                 3
04 │ leitor                p. 12/90
05 │ calculadora           —
06 │ sistema               78 %
07 │ sobre                 4e
4 fixas na mesa · 7 fichas              Power abre
```

| Peça | Lógico | Físico |
|---|---|---|
| Linha | 384×23 + fio | 768×46 |
| Número | 24 px | 48 |
| Resumo | 13 px | — |
| Rodapé | 16 | 32 |

**O índice não é uma ficha**: é o mapa do maço, aberto pela pestana, por `Power` curto numa ficha ou
por `Power` longo a partir da mesa. Cada linha mostra o **estado retido** da ficha (o resumo é o mesmo do painel). Foco invertido;
`Power` abre; toque abre; `↑` na primeira linha volta à mesa.

**2 tons × 4 tons:** 2 tons.

---

## 5. Navegação

### 5.1 O modelo

- A **mesa** é a raiz. Quatro painéis vivos; um deles tem o foco (borda 2 + espinha).
- A **ficha** aberta ocupa o palco (400×168) e tem endereço, título, carimbo e lombada.
- O **índice** é o mapa (7 linhas). Não é um nível de pilha: ao abrir uma ficha a partir dele, o
  índice sai de cena e a ficha é o nível 1. Voltar é sempre "mesa".
- As **pestanas** 01–07 são atalhos de toque, sem histórico.
- **Profundidade máxima 1** (2 se um app futuro tiver drill-down; a lombada nomeia o destino).

### 5.2 Os três botões

| Contexto | ↑ | ↓ | Power curto | Power longo |
|---|---|---|---|---|
| **mesa** | painel anterior | painel seguinte | **abre o painel em foco** | **índice** |
| **índice** | linha anterior | linha seguinte | **abre a ficha em foco** | **mesa** |
| **ficha com páginas** (log, leitor, notas) | página/nota anterior; na 1ª, **volta** | próxima; na última, nada | **índice** | **mesa** |
| **ficha sem páginas** (sistema, sobre, foto, vazio) | **volta** | nada | **índice** | **mesa** |
| **decisão** | cancela | — | **cancela** | mesa |
| **gaveta** | — | — | **cancela** (se cancelável) | — |

Regras:

- **↑ é sempre subir**: sobe no conteúdo; se não há conteúdo acima, sobe para a mesa. O "volta" no
  topo só dispara em **pressão nova** (não no auto-repeat) — segurar ↑ não sai da ficha.
- **↑/↓ longos** = primeira/última página, nota ou linha (topo/fim).
- **Power = "abrir o que está em foco"** nas duas telas de escolha (mesa, índice). Numa ficha não há
  foco de cartão: Power abre o **índice** — o mapa do maço.
- **Power longo = a outra raiz**: da mesa vai ao índice; do índice e das fichas volta à mesa.
- **Não há "OK" físico.** Confirmação é toque (ou Power, no índice/mesa). O caminho sem toque é
  mesa → Power → índice → ↑↓ → Power.
- As pestanas **não** entram no caminho de ↑↓: trocar de ficha a cada passo custaria 1,42 s por
  passo. ↑↓ percorrem *representações* de fichas (painéis da mesa, linhas do índice), não as abrem.

### 5.3 Toque

| Gesto | Definição | Feedback | Custo |
|---|---|---|---|
| **tap** | down/up < 450 ms, < 12 px | tick no release | 1 refresh |
| **long-press** | ≥ 700 ms parado | 2 ticks aos 500 ms | 1 refresh |
| **swipe vertical** | ≥ 24 px, eixo dominante | tick | 1 refresh (página) |
| **swipe horizontal** | ≥ 24 px | tick | 1 refresh (página) |

Alvos: **32 px** (6,9 mm) para o que importa; **24** (5,2 mm) para voltar e cancelar; **linha plena**
de 23 px vale como alvo por causa da largura (384 px). Pestana 40×24 (8,6×5,2 mm). Tecla 38×28
(8,2×6,0 mm). Alvos isolados guardam 8 px entre si; as pestanas são a exceção: uma fita contígua
com 1 px de fio, de propósito — são um índice, não botões separados.

Zonas do leitor: esquerda 30% anterior · direita 30% seguinte · centro 40% densidade (alterna
`Voz` 42×7 ↔ `Rótulo` 53×10). O centro não é "menu": o menu é a pestana/Power.

### 5.4 Como se volta

1. **↑** no topo (ou numa ficha sem páginas) — pressão nova.
2. **‹ mesa** na lombada — o alvo nomeia o destino (nunca um "back" anônimo).
3. **Power longo** — de qualquer lugar.

Três caminhos, um destino. Não há "swipe back", não há "X", não há "fechar" que destrua estado.

### 5.5 O que fica fixo

- **Régua** (32) e **lombada** (24): sempre. Elas não pertencem à ficha; são o frame do sistema.
- **Pestana** e **carimbo**: a identidade e a data da ficha. O carimbo é o único lugar que diz
  "quando isto foi impresso".
- **Posição dos alvos**: abrir, voltar, pestanas, cancelar. O layout não muda entre estados (P4).

### 5.6 Transições: nenhuma — e as cinco marcas de mudança

Não há animação. A mudança é indicada por:

1. **O flash**: full = a folha inteira; parcial = só a área alterada. O waveform é a impressão.
2. **A pestana**: o número muda no mesmo lugar (você está em outra ficha).
3. **A corrente da lombada**: a pestana acesa acompanha.
4. **O carimbo**: `há 0 s · 2 tons` — prova de que aquilo acabou de ser impresso.
5. **O tick** (≤120 ms): confirmação fora do vidro.

O título da régua muda junto (é a mesma informação da pestana, em palavras). Nada desliza.

---

## 6. Telas-âncora

Todas em `out/`: `vl-*.png` (800×480) e `vl-*@2x.png` (1600×960). Medidas em px lógicos.

| Arquivo | O que olhar | Medidas-chave |
|---|---|---|
| `vl-mesa.png` | a raiz: 4 painéis, foco no ambiente, pestanas 01–07 apagadas | painéis 236×92 / 144×92 / 236×72 / 144×72; gutter 4 |
| `vl-indice.png` | o mapa: 7 linhas, foco invertido no leitor | linha 23 + fio; coluna 24; resumo 13 |
| `vl-log.png` | a ficha de campo: 12 linhas de 6×13, sem cinza | corpo 384×159; 54 col. no mockup (64 no vidro) |
| `vl-notas.png` | editor curto + teclado-grade; marca da última tecla | teclas 38×28; 10 col.; caret 2×14 |
| `vl-vazio.png` | o vazio: 19 + 13 + uma ação | botão 96×32; fio L2 |
| `vl-sistema.png` | ajustes: bateria, caixa de marca, botão, chevron | linhas 32; caixa 16×16; botão 81×24 |
| `vl-about.png` | a identidade: campo L1, árvore, palavra, versão | campo 384×64; árvore 32 |
| `vl-leitor.png` | leitura em `Voz` 19/21: 7 linhas de 42 caracteres | 384×159; 7×21 = 147 |
| `vl-foto.png` | conteúdo rico: moldura L1 + imagem posterizada | foto 372×112; moldura 6 |
| `vl-ocupado.png` | a gaveta sobre o carimbo/lombada; a ficha de baixo retida | gaveta 400×40; cancelar 81×24 |
| `vl-limpeza.png` | a limpeza sinalizada: 2 passes, "sem cancelar" | passos 12×5 |
| `vl-decisao.png` | decisão como estado: a nota continua acima | seguro = 2 px; botões 32 |
| `vl-anatomia.png` | a prancha de medidas: 32/168/16/24, largura, níveis | barras proporcionais |

### A mesa

![Mesa](../out/vl-mesa.png)

Quatro instrumentos: hora/temperatura, sistema, log, notas. O foco é borda 2 px + espinha 4 px —
tinta, não preenchimento. O cinza aparece só nas bandas de rótulo (estáticas) e o resto é papel.

### O índice

![Índice](../out/vl-indice.png)

O mapa do maço. A linha em foco é invertida (L0/L3); o resumo é o mesmo do painel, então o índice
mostra o **estado retido** de cada ficha sem abrir nenhuma.

### O log

![Log](../out/vl-log.png)

A ficha de campo: 12 linhas de 6×13, 2 tons, sem banda. O carimbo diz a idade e o regime. O mockup
usa Menlo 11 (54 colunas); no vidro, 6×13 dá 64 colunas.

### Notas e o teclado

![Notas](../out/vl-notas.png)

Três linhas de 19/21 e uma grade de 30 teclas. A marca de 10×2 sob a última tecla ("o") é a
confirmação retida — não há tecla pressionada. O caret é estático.

### O vazio

![Vazio](../out/vl-vazio.png)

Uma linha grande, uma pequena, uma ação. O fio L2 é a "pauta" da página em branco.

### Sistema

![Sistema](../out/vl-sistema.png)

Cinco ajustes em linhas de 32. A caixa de marca (✗) substitui o switch; "limpar" é um botão de
81×24; "sobre" é navegação (›).

### Sobre

![Sobre](../out/vl-about.png)

O único campo L1 (meia-tinta) do sistema, com a árvore, a palavra e a versão. É 4 tons e sempre full.
A frase de identidade: "a tela é um estado."

### Leitor

![Leitor](../out/vl-leitor.png)

`Voz` 19/21, 42 caracteres, 7 linhas. Página de texto = parcial (0,93 s); página com imagem = full.

### Foto

![Foto](../out/vl-foto.png)

Conteúdo rico: moldura L1 de 6 px + imagem posterizada em 4 tons, sem dithering. O chrome em volta
continua 2 tons.

### Ocupado

![Ocupado](../out/vl-ocupado.png)

A gaveta cobre **só** o carimbo e a lombada; o log continua impresso por baixo. O rail mantém o
título da ficha — a identidade não pisca junto com a operação.

### Limpeza

![Limpeza](../out/vl-limpeza.png)

A limpeza é anunciada como qualquer operação: verbo, passos (2 passes), estimativa e "sem cancelar".
O som de 800 Hz/40 ms marca o início.

### Decisão

![Decisão](../out/vl-decisao.png)

A nota continua no vidro; a pergunta ocupa a metade de baixo. "voltar" tem o traço grosso (2 px) e
`Power` cancela: a ação segura é a mais visível.

### Anatomia

![Anatomia](../out/vl-anatomia.png)

A prancha de medidas: o orçamento vertical (32/168/16/24), a largura (8/384/8), o mosaico
(236/4/144) e os 4 níveis. O rodapé condensa as regras (traço 1 · foco 2 · chanfro 6 · alvo 32).

---

## 7. Modo híbrido

### 7.1 As três classes de mudança

| Classe | O que muda | Exemplos | Regime |
|---|---|---|---|
| **tinta** | pixels de L0↔L3 dentro de uma composição fixa | relógio, valor de sensor, tecla, página de texto, linha de log, passo | **parcial mono** (~0,93 s) |
| **papel** | a composição (geometria, ficha, foco de painel, banda) | abrir/trocar ficha, voltar, mesa → índice | **grey full** (1,42 s) |
| **rico** | pixels de cinza no destino | página de foto, campo L1 do Sobre | **grey full** (1,42 s) |

A inversão de uma linha é **tinta** (L0↔L3), não papel — por isso o foco do índice é parcial. Trocar
de ficha é **papel** — a folha inteira muda e o grey é obrigatório.

### 7.2 Como o kernel decide

O `epd` monta os dois planos a cada refresh; o que falta é **guardar o frame anterior** e comparar.
O `EPDPARTIAL` de hoje é um knob **global** (mono em tudo), sem teste por pixel — é a "próxima
fronteira" do §61.8.6. A política que a linguagem pede é uma comparação:

```
mudou = (novo != velho)
se ∀ p ∈ mudou: novo[p] ∈ {L0, L3}:
    parcial (0x22 = 0xFC)     # softinit + planos + wave ~600 ms + power-off
senão:
    grey full (0x22 = 0xD7)   # 1,42 s
```

- **A flag `rich` não força o full.** Ela só avisa que a ficha *pode* ter cinza no conteúdo; quem
  decide é o diff. Se `rich` forçasse o full, o relógio da régua (2 tons) obrigaria a foto inteira a
  piscar a cada minuto — o oposto do retido. `rich` é fallback quando não há diff.
- **O parcial não apaga cinza**: se o destino de um pixel que muda é L2 (ex.: fechar uma banda),
  o teste falha e o grey é escolhido. É isso que torna o híbrido seguro.
- **O carimbo declara o regime da ficha** (`2 tons`/`4 tons`), não o do último refresh: uma foto pode
  receber um parcial no relógio e continuar sendo uma ficha de 4 tons.
- **Fallback**: sem `EPDPARTIAL`, tudo é grey (o desenho degrada, não quebra). Sem o teste por
  diferença, a ficha declara `ink`/`paper` e o `wm` confia — mais frágil, mas funciona.

### 7.3 O que a UI faz para não "posterizar"

1. **Cinza só onde nada muda**: banda de rótulo, moldura de foto, campo de identidade. Nunca atrás
   de um valor que atualiza.
2. **Texto sempre sobre papel**: o relógio, o valor do sensor, a linha do log, a tecla e o caret
   vivem em L3. Se estiverem sobre L2, o parcial não pode apagá-los.
3. **Sem antialias e sem dithering** na UI: o texto é 1-bit; a foto é posterizada (4 tons chapados).
4. **Traço de 1 px** e formas fechadas: nada de gradiente, sombra ou transparência (que viram
   padrões e comem o parcial).
5. **Campos fixos**: o valor não reflui o layout; a geometria do frame não muda com o dado.
6. **Chrome 2 tons**: régua e lombada nunca têm cinza — é o que permite o relógio e a atividade
   atualizarem sem tocar no resto.
7. **Fios L0**: separadores pretos sobrevivem à inversão de linha e não exigem grey.

### 7.4 Orçamento de parciais e limpeza

O parcial não pisca a área não alterada — e é justamente por isso que ele **não limpa** o fantasma
da área alterada. Regras:

- **Orçamento**: no máximo **10 parciais consecutivos**. O 11º é uma **limpeza**: 2 passes de grey
  (branco → frame), ~2,9 s, anunciada na gaveta (`limpando a tela · 1 de 2 · ~2,9 s · sem cancelar`).
- **Gatilho**: a limpeza pega carona na próxima mudança de **papel** (abrir ficha, voltar à mesa) ou
  no comando explícito "limpar" (ficha 06). Ela nunca interrompe uma leitura em parcial; se o usuário
  ficar 5 min digitando, a limpeza espera a próxima composição.
- **Boot**: 3 passes (branco → preto → frame, ~4,3 s) antes do primeiro frame.
- **Sinalização**: a gaveta (verbo, 2 passos, estimativa, "sem cancelar"), o som de 800 Hz/40 ms e
  uma linha no Log (`epd: limpeza 2 passes · 2,9 s`). Depois, o carimbo volta a correr normalmente.
- **Não se limpa "por tempo"**: um timer que dispara um flash enquanto o usuário lê é pior que o
  fantasma.

### 7.5 Matriz por tela

| Tela | Regime normal | Zonas de tinta | Zonas de papel/rico |
|---|---|---|---|
| mesa | 4 tons (full) | — | bandas L2; foco em tinta |
| índice | 2 tons | linha em foco | — |
| log | 2 tons | 12 linhas | — |
| notas | 2 tons | texto, caret, tecla | — |
| sistema | 2 tons | caixa, botão | — |
| sobre | 4 tons (full) | — | campo L1 |
| leitor | 2 tons | página | — |
| foto | 4 tons (rich) | chrome | moldura L1 + imagem |
| gaveta | 2 tons | verbo, passos | — |

### 7.6 O que o parcial não resolve

- **O flash continua**: o partial aciona ~600 ms de waveform na área alterada. Não é "sem piscar"; é
  "pisca menos".
- **O custo fixo é ~330 ms** (init + planos + power-off): para uma atualização isolada, o parcial
  economiza ~0,5 s, não 5×.
- **O ganho principal é visual**: a folha em volta não pisca. É isso que faz o "retido" parecer
  retido.
- **0,93 s é estimativa**: o waveform parcial não foi medido no silício (§61.8.6). A primeira coisa a
  medir antes de prometer o híbrido é o `wave=` do parcial.

---

## 8. Identidade

### 8.1 O que fica do Inferno clássico

| Elemento | Como sobrevive |
|---|---|
| **A árvore** | o mark de 28×28 na pestana da mesa; a árvore abre o índice (o namespace) |
| **A palavra "inferno"** | só no Sobre, em 26 px, no campo L1; com "vita nuova · NEW EDITION" |
| **Lucida bitmap** | a escala 26/19/15/13 é a do FS; sem webfont, sem negrito |
| **6×13** | o log, os endereços, as colunas — o texto "de máquina" |
| **Fios de 1 px e preto** | toda a estrutura; nenhuma sombra, nenhum gradiente |
| **Sobriedade** | fundo branco, tinta preta, cinza só onde não muda |
| **Minúsculas** | os títulos (`log`, `notas`, `sobre`); o Inferno é minúsculo |
| **O `;`** | não aparece na UI, mas o Log e o shell continuam sendo a saída |

### 8.2 O que muda

| Antes (janela) | Agora (ficha) |
|---|---|
| titlebar 24 por janela | régua 32 global |
| X e □ | não existem; sair é voltar, fechar não destrói |
| desktop cinza (L1) | mesa branca; cinza só na estrutura |
| sobreposição | uma ficha por vez |
| diálogo flutuante | decisão como estado |
| barra de tarefas | pestanas numeradas 01–07 |
| logo com a face dithered | árvore 1-bit; a face sai (dithering é proibido) |
| sem numeração | endereço fixo em cada ficha |

A face do banner clássico só sobrevive com dithering — e dithering na UI é chuvisco. A linguagem fica
com a **árvore**, que é legível em 1-bit a 28 px, e com a palavra no Sobre.

### 8.3 O que nunca entra

Nada de Material, nada de iOS: sem raio de 8 px, sem elevação/sombra, sem ripple, sem spinner, sem
skeleton, sem FAB, sem hamburger, sem dock de ícones, sem cor de acento, sem transição de 200 ms,
sem blur, sem gradiente, sem ilustração centralizada, sem "card" com sombra. O que parece "moderno"
aqui é o que **não** precisa de refresh para existir.

### 8.4 Os quatro sinais da marca

1. **A pestana preta numerada** (32×32): o endereço da ficha, como etiqueta de fichário.
2. **O canto cortado** (chanfro 6): a ficha é um objeto cortado, não uma caixa arredondada.
3. **O carimbo**: `há 2 min · 2 tons` — a data e o regime de impressão, como um colofão.
4. **A árvore**: o índice do sistema, não um enfeite.

---

## 9. Os três botões (especificação)

### 9.1 Mapa

| Botão | Curto | Longo |
|---|---|---|
| **Power/AI** (GPIO4) | abre o que está em foco (mesa, índice) ou o índice (ficha) | a outra raiz: mesa ↔ índice |
| **↑** (GPIO5) | anterior; no topo, volta | primeira página/linha/nota |
| **↓** (GPIO6) | próximo; no fim, nada | última página/linha/nota |

### 9.2 Regras

- **Sem "OK".** Confirmação é toque; no índice, `Power` confirma a linha em foco.
- **↑ não sai no auto-repeat**: o "volta" no topo exige pressão nova. Segurar ↑ para ir ao topo não
  fecha a ficha.
- **Nada de destrutivo em long-press.** Longo é sempre reversível (primeira/última, índice/mesa).
- **Power é tecla do PMIC**: o firmware só deve reagir até ~2 s; acima disso o corte é do hardware.
- **Sem driver, nada depende deles.** Hoje os três botões não fazem nada; enquanto não houver
  driver, nenhuma ação é exclusiva de botão (o toque cobre tudo).

### 9.3 Driver (requisito)

GPIO4/5/6, pull-up, ativo em nível baixo, debounce 25 ms, repetição de 400 ms para ↑/↓ segurados,
evento de "long" aos 700 ms, e um evento de "release" com duração (para distinguir tap de long).
O Power precisa de um caminho separado: se o PMIC cortar em 2 s, o software não pode prometer
"segurar para desligar".

### 9.4 Caminho sem toque

`Power longo` (índice) → `↑/↓` (linha) → `Power` (abre). Da mesa é mais curto: `↑/↓` escolhem o
painel e `Power` abre. Dentro da ficha: `↑/↓` paginam/rolam por página; `↑` no topo volta. É o
caminho para quem está com luva, para quem não quer sujar o vidro e para acessibilidade motora.
**Não cobre digitação** (não há teclado físico) nem os controles da ficha 06 (toque).

---

## 10. Contrato com o firmware

Requisitos numerados. Nenhum muda a API 9P nem o modelo do Inferno; são política de desenho e
metadados.

| # | Requisito | Por quê | Fallback |
|---|---|---|---|
| **R1** | **Regime por diferença**: o `epd` guarda o frame anterior, compara velho/novo e escolhe parcial se **todo** pixel que muda tem destino L0/L3; senão grey. Hoje o knob `EPDPARTIAL` é global e sem teste. | é o motor do híbrido; sem ele, "2 tons por região" é frágil | ficha declara `ink`/`paper`; o `wm` confia |
| **R2** | **Transação por gesto**: um commit = um refresh; nada de mapear + levantar em dois. | mata os 2,9 s (D1) | aceitar 2 refreshes e documentar |
| **R3** | **Metadados por ficha**: `id` 01–07, nome, resumo, retângulos `ink`/`paper`, flag `rich` (dica, não ordem), revisão, carimbo. | zonas de refresh, fallback do R1 e o índice | `wm` mantém uma tabela fixa |
| **R4** | **Foco por vista**: a vista expõe o cursor (painel/linha/página) para ↑↓; o desenho do foco é da ficha. | o `wm` não precisa conhecer o visual | foco só por toque |
| **R5** | **Retenção**: esconder uma ficha não a destrói; página, caret, nota, rolagem e último dado+carimbo sobrevivem. | é o "retido" do produto | recarregar (quebra a promessa) |
| **R6** | **Carimbo**: o `wm` passa hora do commit + regime **da ficha** (`2 tons`/`4 tons`) para o rodapé. | P3/P4 e a honestidade do dado | a ficha conta sozinha |
| **R7** | **Contador de parciais**: o `epd` expõe quantos parciais desde a última limpeza; a política limpa no 11º. | fantasma (§7.4) | limpar só no boot |
| **R8** | **Zonas de refresh**: o `screen`/`epd` recebe retângulos sujos por ficha (união) e mantém o frame velho para R1. | parcial e futuro LUT por zona | diff de tela inteira |
| **R9** | **Chrome fixo**: régua e lombada são do sistema; o app recebe 400×168 e não desenha nelas. | consistência e alvos | app desenha o próprio chrome (não) |
| **R10** | **Sem sobreposição**: o palco compõe **uma** ficha; não há camadas nem z-order. | P1 e o custo de composição | manter camadas e pagar 2 refreshes |
| **R11** | **Sons**: 5 cues (20/15/12/120/40 ms) no buzzer, com mute persistente. | ack ≤120 ms (P6) | sem som; ack só no frame |
| **R12** | **Botões**: GPIO4/5/6, debounce 25 ms, repetição 400 ms, long 700 ms, release com duração. | §9 | nenhuma ação exclusiva de botão |
| **R13** | **Teclado compartilhado**: um teclado de sistema injeta no campo focado; 80 caracteres; sem acentos na v1. | notas e futuros campos | cada app desenha o seu |
| **R14** | **Registro/endereços**: 01–07 fixos; apps ≥10; índice pagina de 7 em 7; pestanas só 01–07. | identidade e previsibilidade | índice sem números |

**Ordem de implementação sugerida:** R2 (transação) → R1 (regime) → R6/R7 (carimbo/limpeza) →
R3/R4/R5 (metadados/foco/retenção) → R9/R10 (chrome/palco) → R11–R14.

**O que não muda:** o protocolo 9P, o `wm` como servidor de janelas, o `draw`, o `memdraw`. O `epd`
ganha uma **política** e **metadados**; não ganha um novo protocolo.

---

## 11. Checklist (para toda ficha nova)

1. A ficha tem **régua + lombada** e um **endereço** visível na pestana?
2. Todo texto é **26/19/15/13** de lucidasans, ou **6×13**, e cabe na linha?
3. O **carimbo** existe e diz **idade + regime**?
4. Nenhum texto/valor que muda está sobre **L2/L1**? (regra do papel)
5. O cinza aparece só em **estrutura estática**?
6. Zero **sombra, raio, transparência**; o único corte é o **chanfro 6**?
7. Alvos **≥32 px** (ou 23–24 em linha plena, justificado)? Alvos isolados guardam 8 px?
8. A volta **nomeia o destino** (`‹ mesa`) e existe em três caminhos?
9. Nenhum **spinner, esqueleto ou placeholder**; o vazio diz o que falta e qual é o toque?
10. O **layout não reflui** quando o dado muda (campos fixos)?
11. Toda espera >1 s tem **gaveta** com verbo, passos e estimativa?
12. A decisão destrutiva tem a **ação segura com o traço grosso** e `Power` cancela?
13. A ficha declara **`ink`/`paper`/`rich`** e quantos refreshes por ação?
14. Trocar de ficha = **1 refresh**? Streaming ≤ **1×/1,5 s** com contador de pendências?
15. O texto tem **≥13 px** (2,8 mm) e o corpo **≥15 px**? Nenhum itálico/negrito?

---

## 12. Riscos e questões abertas

- **Parcial não medido no silício**: 0,93 s é estimativa (o waveform de ~600 ms é o único trecho não
  medido). Medir `wave=` antes de prometer o híbrido; se der 1,1 s, o ganho sobre o full cai para
  0,3 s e a limpeza fica mais cara.
- **Fantasma do parcial**: o parcial não reescreve a área não alterada; a limpeza de 10 parciais é
  uma política, não uma medição. Validar com 30 ações e fotografia do painel.
- **Chanfro de 6 px**: em 1-bit a diagonal é uma escada de 6 passos; no vidro de 235 ppi ela pode
  parecer serrilhada. Se parecer, o corte vira 8 px ou some (o resto da linguagem não depende dele).
- **Linha de 23 px**: 5,2 mm é o alvo "padrão" do `ux-design`, não o primário de 6,9 mm. A largura
  de 384 px compensa, mas medir a precisão com 20 toques por linha.
- **Teclado de 38×28**: 8,2×6,0 mm; a altura fica abaixo dos 6,9 mm do alvo primário. É o preço de
  30 teclas em 240 px. Se a precisão falhar, o plano B é 3 linhas de 30 px (o texto perde 6 px).
- **Foto sem dithering**: a posterização é honesta, mas uma foto real pode ficar "cartaz". Testar com
  uma imagem de verdade no vidro; se ficar dura, avaliar um Bayer 8×8 **só na foto** (nunca no texto).
- **7 endereços fixos**: apps futuros (≥10) não cabem nas pestanas; o índice pagina. Se o produto
  crescer, a pestana vira "⋯" e o índice passa a ser a única porta.
- **FS de 12 MB**: há espaço para a árvore, a palavra e as fotos, mas **não** para mais RAM nem para
  mais refresh. Assets são baratos; pixels não.
- **Botões sem driver**: o produto não pode depender deles (regra herdada do `ux-design`). O Power é
  tecla do PMIC; validar o long-press antes de prometer.
- **Fonte do mockup**: os PNGs usam Lucida Grande (TTF) e Menlo 11; o vidro usa lsr.24/18/14/12 e
  6×13. As alturas de linha e as caixas batem; os glifos não são idênticos.
- **A mesa é leitura**: se o usuário esperar um "launcher" de ícones, a mesa parece vazia. O índice
  (Power longo ou a pestana) é a porta; o desenho aposta que o valor está em ver o estado, não em
  escolher um app.

---

## 12.6 "O painel mostra o presente" (round 83)

A **barra de carimbo saiu** (`há 96 s · 2 tons`).  Ela media a *idade* do dado e gastava uma faixa de
16 px (e um refresh) para dizer o que ninguém quer saber: o que se quer é o dado **de agora**.

- A faixa voltou para o conteúdo: palco de 168 → **184 px** (régua 32, palco 32..215, lombada 24).
- Cada superfície se repinta **quando o dado muda**, não quando o tempo passa: o relógio da régua
  (parcial de 1 linha, no minuto), a ficha 01 ambiente (10 s, só visível), o log (por linha,
  coalescido), o terminal (por saída) e a energia (60 s, só visível).
- **Um refresh por janela** (500 ms de piso no parcial mono), com o conteúdo mais novo: o que chega
  na janela entra no próximo.  Toque do usuário tem prioridade (commit imediato).
- **Ficha não visível = zero leitura e zero refresh** (contrato `visible(bool)`; ver port-plan §83.5).

Regra de uma linha, para o resto da língua: **o painel mostra o presente, não a idade do passado.**
Se um dia for preciso o carimbo para diagnóstico, ele volta como knob (linha de status), nunca como
faixa fixa.

---

## 13. Mockups

Arquivos em `out/`: `vl-*.png` (800×480) e `vl-*@2x.png` (1600×960, 4× do lógico). Desenhados em
400×240 com uma **paleta de exatamente 4 níveis** (0/110/176/250) e **texto 1-bit**; ampliados com
NEAREST. Cada tela usa 2, 3 ou 4 deles (o Log é 2 tons; o Sobre é 4) — nunca um quinto valor. Não é
uma idealização: é o que o vidro mostra (com o contraste real menor, `out/panel-toolbar.jpg`).

- **Como foram feitos**: Pillow, fora do repositório (a sessão de design não altera código). Texto
  racionalizado por limiar (sem antialias), mono em Menlo 11 (54 colunas; o vidro tem 64 em 6×13),
  prosa em Lucida Grande (26/18/15/13 px de TTF para simular as caixas das bitmap fonts).
- **A árvore** vem de `rootimg/icons/tk/vitasmall.bit` (m8 31×32), posterizada para 1-bit.
- **A foto** é sintética (paisagem posterizada), não uma imagem de câmera: o objetivo é mostrar o
  orçamento de 4 tons e a moldura L1, não a qualidade fotográfica.
- **O que os mockups não provam**: tempo (0,93 s do parcial), fantasma, precisão de toque e o
  contraste real do painel. Isso é bancada, não PNG.

---

## 14. Resumo — as cinco decisões estruturais

1. **Ficha, não janela.** Uma ficha por vez num palco de 400×168, endereços 01–07, mesa em mosaico
   fixo, profundidade 1, sem z-order, sem sobreposição, sem arrasto.
2. **Papel × tinta.** O cinza é estrutura imutável; tudo o que muda é L0/L3. O regime é escolhido
   **por diferença de pixels** (parcial ~0,93 s / grey 1,42 s): o híbrido é automático, não um "modo".
3. **Duas réguas, zero overlays.** Régua 32 (identidade/estado) + lombada 24 (voltar/pestanas), a
   gaveta de 40 px cobre só carimbo+lombada, e a ficha aberta é full-bleed.
4. **O layout não responde ao dado.** Campos fixos, carimbo com idade e regime, nada esvazia, nada
   reflui: a tela é um estado impresso, não uma animação.
5. **Estado é traço, não preenchimento.** Borda 2 px, espinha 4 px, linha invertida; sem sombra,
   raio ou transparência; o único corte é o chanfro de 6 px. Tipografia 26/19/15/13 + 6×13, rótulos
   em caixa alta, títulos em minúsculas, pestana numerada e árvore.

---

## 12.7 "O relógio é de parede, a bateria é do ícone" (round 85)

Três correções de superfície, todas vindas do uso no silício.

**1. O relógio da régua é hora de parede, não uptime.**  O `/dev/time` do kernel nascia em zero; a
régua mostrava `00:00` e a data vinha do RTC — dois relógios que não conversavam.  Agora o kernel
acerta o relógio de parede pelo **PCF8563** no boot (`rtcsetclock`) e a régua lê `/dev/time`:

- `HH:MM` de verdade, **atualizado no minuto**: um parcial da faixa de 100×31 (relógio + nível da
  bateria), um refresh por minuto;
- sem hora válida (RTC ausente ou `VL` = perdeu tensão) a régua mostra **`--:--`**.  Um relógio que
  diz a hora errada é pior que um travessão — a honestidade continua sendo a regra (§12.6);
- a **data** dos painéis sai do mesmo epoch, não de um segundo barramento.  O relógio vivo é da
  régua; os painéis mostram o dado, não os minutos (o painel 01 usa a data + temperatura/umidade;
  repetir `HH:MM` na mesa seria um segundo refresh pelo mesmo número).

**2. A ficha energia é do ícone.**  O número reservado (`09`) na lombada saiu: a lombada tem 8
pestanas de 38 px e a energia abre pelo ícone da bateria.  Quando aberta, o canto da régua mostra o
**símbolo de bateria com o nível real** — o mesmo desenho do ícone, em papel sobre tinta.  Endereço
não é número: é o objeto que ele representa.

**3. O painel mostra dado real.**  Nenhum número do mockup sobreviveu na mesa: o painel 01 mostra
SHT40 + data + uptime, o 02 as últimas linhas do `/dev/log`, o 03 a última nota de `/data/notas` e o
06 o pool (`/dev/memory`) + uptime.  O YAML continua dono da **forma** (tipos, spans, nomes); o
**valor** é do runtime (`livesrc`).  E quem lê sensores/FS é o kproc de conteúdo, nunca o laço que
compõe: o toque não paga I2C.

**4. Fantasma de texto tem limpeza própria.**  O parcial mono deixa resíduo; numa **troca de ficha**
ele se espalha e desaparece no desenho novo, mas em **texto** (digitar, rolar) ele se acumula na
mesma faixa — o "esvaecer" do relato.  A contagem de limpeza passou a ser por tipo de mudança:
**5 parciais de texto** (≤ 6.000 px mudados) contra 10 de troca de ficha, e o grey full de limpeza
sai no log (`epd: limpando o vidro (N parciais de texto, nchg=M)`).

Regra de uma linha: **a régua conta o tempo; a lombada conta as fichas; o ícone abre o que ele
desenha.**
