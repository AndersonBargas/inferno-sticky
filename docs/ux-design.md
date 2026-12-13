# UX/UI — Inferno OS no hardware portátil

> **English summary — the body of this document is in Portuguese.** It is the
> UX specification as written before Mesa existed; this summary is the
> reference, and [`design-language.md`](design-language.md) supersedes its visual
> numbers where the two differ.
>
> **What it is.** The interaction specification for Inferno on the Sticky: how a
> person uses the device without fighting e-ink. It starts from measured costs
> (1.22 s gray waveform, 1.42 s full refresh, 163 ms plane transfer) and derives
> the latency budget, the state model, layout zones, touch targets, physical
> buttons, `wm` chrome, toolbar, and the anchor applications.
>
> **What it decides.** One gesture = one refresh (D1); sound confirms, the glass
> records (D2); an activity drawer for waits over 250 ms (D3); a fixed chrome
> with 32 px toolbar/titlebar and ≥32 px targets (D4); gray as background and
> interaction in two tones (D5). The seven principles — predictability over
> apparent speed, no hover/pressed/animation states, never leave the user in the
> dark — still guide the current UI.
>
> **What remains open.** At the time of writing the partial refresh had not been
> measured (it is now ~0.93 s, and the pixel-level rule in
> `design-language.md` replaces the "two tones per region" rule); ghosting,
> touch accuracy, the Power button's long-press behaviour, and the Tab5
> proportions are still unverified on hardware. The document is useful as the
> origin of the interaction rules, not as a current measurement table.

**Escopo.** Como uma pessoa usa o Inferno no reTerminal Sticky (e-ink 800×480, 4 tons, touch) sem
brigar com o vidro: o que aparece, quando aparece, o que se toca, o que se ouve e por quê.
Não é documento de kernel. As decisões partem das medidas reais do port (port-plan §56, §57, §59,
§61) e dos mockups `out/ux-*.png`.

**Status.** Proposta de design sobre o que já roda no silício (`wm`, toolbar, touch, painel,
sensores). O que existe hoje está marcado como **hoje**; o resto é **proposto** e, quando depende
de firmware, está listado em §10.4.

**Regra de leitura.** Todo número em ms é medido no Sticky, salvo indicação "(est.)" (estimado, não
medido). Nada aqui supõe 60 fps: o piso é o waveform do vidro, 1,22 s, e o modo rápido proposto é
~0,6 s.

---

## 0. O que está medido

| Item | Número | Fonte |
|---|---|---|
| Waveform grey (piso do vidro) | **1.220 ms** | §61.8, medido no BUSY |
| Refresh completo (4 tons) | **1.424 ms** | §61.8 |
| Init do painel (reset + SW reset + regs) | 30–42 ms | §61.8 |
| Planos (build + SPI) | **163 ms** (envio 102 + build 61) | §61.8, média de 4 refreshes |
| Silêncio antes do refresh | 100 ms | §61.7 (`EPDQUIET`) |
| Desenho do `wm` | 36 ms (ação simples) – 485 ms (cliente inteiro) | §61.8 |
| Toque → evento no `wm` | ~10–30 ms (est.) | poll do GT911 ~10 ms (§57) |
| Framebuffer | 400×240 GREY8 → 2×2 no painel | §56 |
| Painel | 3,97", 800×480, **235 ppi**, 4 níveis | [Seeed](https://www.seeedstudio.com/sticky/docs/en/device-guide/hardware-overview/) |
| 4 níveis | `v>>6`: 0x00 / 0x40 / 0x80 / 0xC0 | §56.1 |
| Aparelho | 106 × 65,5 × 7,3 mm, 70 g, 750 mAh | Seeed |
| Botões | 3: **Power/AI GPIO4, ↑ GPIO5, ↓ GPIO6** | Seeed (sem driver) |
| Buzzer | passivo, GPIO48 (`#S`) | §60 |
| Fontes no FS | lucidasans latin1.6/.7/.8/.10/.13 + misc 6x13 | `rootimg/fonts` |
| Espaço livre no FS | ~27 KB de 262.144 B | §61.10 |

**Consequências que este documento assume:**

1. Nenhuma ação que mude um pixel de/para cinza custa menos de **1,42 s**; ações que o `wm` parte
   em duas etapas custam **~2,9 s**.
2. O custo é do **waveform**, não da área: otimizar retângulo sujo não reduz latência.
3. O único canal abaixo de ~50 ms é o **som** (buzzer). O vidro não consegue confirmar um toque
   antes de ~1,5 s.
4. Durante 1,22 s o vidro **pisca** (waveform). Texto nesse intervalo não é lido: não se projeta
   nada para ser lido ali.
5. A tela lógica é 400×240: cada pixel lógico tem **0,216 mm**; a grade de projeto é de 8 px.

### Decisões (resumo)

| # | Decisão | Efeito |
|---|---|---|
| D1 | **Um gesto = um refresh** (transação no `wm`) | mata os 2,9 s; teto de 2,0 s por ação |
| D2 | **Som confirma, vidro registra** | ack em ≤120 ms; o vidro mostra o resultado, não "carregando" |
| D3 | **Gaveta de atividade** em mono para esperas >250 ms | o usuário sabe o quê, quanto e como cancelar |
| D4 | **Chrome fixo**: barra 32, titlebar 24, menu 156×194, alvos ≥32 px | previsibilidade e 6,9 mm de alvo |
| D5 | **Cinza é fundo, interação é 2-tons** → regime parcial de ~0,6 s | o app responde na metade do tempo, sem apagar cinza |

---

## 1. Princípios

### 1.1 A tese

E-ink não é um display lento; é um **display de estado**. A interface não deve tentar parecer
rápida — deve ser **previsível** e **nunca ambígua**. O usuário aceita 1,5 s se souber que são
1,5 s e se tiver certeza de que o toque valeu. O que ele não aceita é tocar e não saber.

### 1.2 Os sete princípios

| # | Princípio | Consequência prática | Como testar |
|---|---|---|---|
| P1 | **Um gesto, um estado** | o `wm` abre uma transação por gesto e publica um frame; nada de mapa + `raise` em dois refreshes | `gap=` do log `epd`: 1 refresh por ação |
| P2 | **O som é o ack; o vidro é o registro** | todo commit soa em ≤120 ms; o vidro mostra o resultado | 100% das ações com tick |
| P3 | **Nada de estados que não chegam a tempo** | sem hover, sem "pressionado", sem caret piscando, sem animação | revisão: nenhum draw depende de tempo <1 s |
| P4 | **Otimista no chrome, conservador nos dados** | menu, foco e botões de tarefa mudam no mesmo frame; conteúdo só quando o app confirma | nenhum dado inventado no vidro |
| P5 | **Hierarquia por contraste e tamanho, não por cor** | 4 níveis; a mancha preta é o foco; cinza nunca em texto de corpo | checklist §10.3 |
| P6 | **Nunca deixar no escuro** | espera >250 ms → gaveta com nome, tempo e cancelar; toda ação termina em frame legível | toda op >250 ms tem gaveta |
| P7 | **O vidro não mente** | nenhum estado intermediário é publicado; o frame final é o commit | um frame por gesto, sempre completo |

P2 e P6 são o coração do documento: como o vidro é lento, a confirmação sai por outro canal e a
espera é explicitada. P7 impede o atalho oposto (publicar meia tela para "parecer rápido"), que
no e-ink custa 1,4 s para desfazer.

---

## 2. Feedback em e-ink

### 2.1 Orçamento de latência (medido)

| Etapa | Duração | O que o usuário percebe |
|---|---|---|
| dedo → evento no `wm` | 10–30 ms | nada |
| commit → som | ≤120 ms (inclui o poll) | **tick** |
| desenho do `wm` | 36–485 ms | frame antigo |
| silêncio (`EPDQUIET`) | 100 ms | frame antigo |
| init do painel | 30–42 ms | início do flash |
| planos (163 ms) + waveform (1.220 ms) | ~1,38 s | **flash** de 1,22 s |
| **total, 1 refresh** | **~1,55 s** (ação simples) a **~2,0 s** (cliente novo) | frame novo |
| **total, 2 refreshes** | **~2,9 s** | frame novo (hoje, em algumas ações) |
| **total, atualização 2-tons** (parcial mono) | **~0,7 s** (est.) | frame novo |

Metas de projeto: p50 **1,6 s**, p95 **2,0 s**, máximo **2,9 s** (só onde o `wm` ainda partir a
ação; D1 elimina isso). O piso é **1,42 s** e nenhum firmware o reduz — só um LUT customizado
(§61.9), que está fora do escopo. A linha de 0,7 s é **estimativa** a partir do LUT parcial de
~600 ms (§61.4); o parcial ainda não foi medido no silício — é o item F2 de §10.4.

**O que não dá para fazer:** barrar o flash. Ele é o waveform. A tentação de colocar um spinner
na tela durante o flash é inútil — o spinner também pisca e não é lido. O flash **é** o indicador
de progresso: 1,22 s de "estou atualizando".

### 2.2 Estratégias concretas

**(a) Som primeiro (spec do tick).**
Buzzer passivo no GPIO48; o device aceita frequência e duração (ex.: `echo 440 200 > /dev/buzzer`, §60):

| Evento | Som | Quando |
|---|---|---|
| commit de toque/botão | 2 kHz, 20 ms | no release válido (não no down) |
| "armando" long-press | 1,5 kHz, 2 × 15 ms | aos 500 ms de pressão |
| ação ignorada (ocupado) | 600 Hz, 12 ms | quando um toque é descartado |
| erro / negado | 300 Hz, 120 ms | ao falhar |
| limpar tela / ciclo | 800 Hz, 40 ms | no início |

O tick sai no *release*, não no *down*: um toque dura ~80–150 ms, então o ack chega em ~150 ms —
ainda é "imediato" para o dedo, e evita buzinar em toques de arrasto. O som é o único canal
que o vidro não pode dar; por isso ele não é decoração, é contrato. Deve haver mute (gaveta do
Power, §4.3) e o estado **nunca** pode depender só do som (P7 + acessibilidade).

**(b) Sem estado "pressionado".**
Um realce de pressão exigiria refresh (1,42 s) e chegaria depois do dedo. O botão não afunda. O
que existe no lugar é a **marca de resultado**: o item de menu fica invertido, o botão de tarefa
do app aberto fica preto, o número da página muda. É verificação, não antecipação.

**(c) UI otimista no chrome, conservadora nos dados.**
Abrir o menu, mudar o foco, inverter o botão de tarefa: o `wm` sabe o resultado antes de desenhar
e pinta o estado final **no mesmo frame**. Já um dado (temperatura, arquivo, resultado de cálculo)
só aparece quando o app respondeu. Barato e sem mentira.

**(d) A gaveta de atividade (o "ocupado" que não exige refresh caro).**
Para qualquer operação prevista acima de **250 ms**, em vez de tela parada ou card modal, sobe uma
gaveta de **400×64 px** encostada na barra (y=144), **2-tons** (preto/branco):

```
+--------------------------------------------------------------+
| Abrindo o Log                    [####][    ][    ]  1 de 3  |
| toque para cancelar · ~2 s                                     |
+--------------------------------------------------------------+
```
- Uma **única janela** de refresh parcial mono (400×96, incluindo a barra) → um update, não dois.
- Conteúdo: verbo + objeto ("Abrindo o Log"), estimativa ("~2 s"), progresso em 3 segmentos
  (avança a cada ~0,6 s, o ritmo do LUT parcial) e a saída ("toque para cancelar").
- Contígua à barra: a região parcial cobre gaveta + barra e é toda L0/L3.
- Fecha no frame final (o resultado chega no mesmo refresh completo que a remove).
- **Fallback**: sem partial implementado, a gaveta custa 1,42 s e ainda vale (informa e permite
  cancelar); a meta de 0,6 s é otimização, não requisito de design.

**(e) Coalescência e throttle.**
- Um gesto = um frame (D1). O `wm` deve agrupar mapa + `raise` + foco numa transação.
- Streaming (Log, sensor) nunca redesenha mais de **1× a cada 1,5 s**; entre refreshes, acumula e
  mostra um contador ("↓ 12") em vez de piscar a cada linha.
- Toques durante `updating` são **enfileirados (máx. 1)**; os demais são descartados com o som de
  "ocupado". Não se aceita entrada que o vidro não vai mostrar.

**(f) O custo é do waveform, não da área.**
Um retângulo de 20×10 px custa o mesmo que a tela inteira em refresh grey. Portanto: **não existe
"atualizar só o relógio" no modo grey**; para atualização frequente e pequena, o caminho é o
2-tons com janela (partial), e por isso o chrome e os apps interativos são desenhados 2-tons.

### 2.3 Modelo de estados

Estados da *interação* (não do app). Um gesto atravessa no máximo um ciclo por frame.

| Estado | Entra quando | Vidro | Som | Duração típica | Entrada aceita |
|---|---|---|---|---|---|
| **idle** | frame publicado | frame estável, foco visível | — | ∞ | sim |
| **touching** | dedo desce | **nada muda** (frame anterior) | — | 80–450 ms | é o input |
| **arming** | 500 ms de pressão | nada muda | 2 × 15 ms | 500–700 ms | é o input |
| **processing** | release com commit | nada; se previsto >250 ms → gaveta (parcial 0,6 s) | tick 20 ms | 36–500 ms | fila (1) |
| **updating** | `epdrefresh` começa | **flash 1,22 s** (ilegível) | — | 1,42 s | fila (1); extra = "ocupado" |
| **settled** | fim do waveform | frame novo + marca de resultado | — | 0–100 ms | sim |

| t | evento |
|---|---|
| 0 ms | dedo desce — **nada muda no vidro** |
| ~120 ms | release; commit no `wm` |
| ~150 ms | tick (som de confirmação) |
| 0,15–0,25 s | desenho do `wm` + silêncio de 100 ms |
| ~0,25 s | começa o **flash** do waveform (1,22 s); se a operação passar de 250 ms, é aqui que a **gaveta** sobe (parcial, ~0,6 s) |
| ~1,6 s | frame novo (resultado) |
| ~1,7 s | `settled`: foco e marca de resultado |

Regras derivadas:
- **Tocar não pinta nada.** Quem pinta é o commit. (P3)
- **A gaveta nunca cobre a barra.** Ela nasce acima dela; a barra continua mostrando relógio e o
  slot de atividade.
- **`updating` é sagrado**: nenhum desenho novo entra no meio do waveform (o `wm` espera; a fila
  garante que o toque não se perde).
- **Cancelar** só existe enquanto a gaveta está aberta (processing); depois do `0x20`, não há
  cancelamento — e a UI não promete.

### 2.4 Full × partial × mono

| Situação | Modo | Custo | Por quê |
|---|---|---|---|
| Conteúdo com cinza (About, logo, desktop) | **full grey** (`0x22=0xD7`) | 1,42 s | único modo que escreve 4 níveis |
| **1ª moldura** de app maximizado | full grey | 1,42 s | limpa a área e escreve cinza→branco com segurança |
| **Regime 2-tons**: barra, menu, gaveta, teclado, app maximizado | **partial mono** (`0x22=0xFC`) | ~0,6 s (est.) | LUT rápido; região toda L0/L3 |
| Primeiro frame / limpeza de fantasma | full grey ×2–3 | 2,9–4,3 s | reescreve todos os pixels |
| Nada mudou | nenhum | 0 | hash do framebuffer já evita |

**A regra dos 2 tons.** O partial mono **apaga os cinzas** que estiverem na janela atualizada.
Logo, toda superfície que se atualiza com frequência é desenhada só em L0/L3: barra, menu, gaveta,
titlebar, teclado e apps maximizados. Não é minimalismo — é o que permite pagar 0,6 s em vez de
1,42 s. O cinza fica para o que **não** se atualiza: o desktop (L1) e o logo (L1/L2). A primeira
moldura de um app é sempre grey (limpa a área); as seguintes podem ser parciais. Qualquer pixel de
cinza na região visível desqualifica o parcial — a regra é por região, não por tela (§3.6). App
inativo não atualiza por parcial (a titlebar fica L2): espera o foco ou paga full.

### 2.5 Ghosting

O fantasma visto no painel (`out/panel-ghost.jpg`) é conteúdo da sessão anterior que o waveform
não apagou por completo. Regras:

1. **Boot**: limpeza completa = **3 refreshes** (branco → preto → frame, ~4,3 s), antes do
   primeiro frame, enquanto o usuário ainda não interage.
2. **Troca de app**: não limpa (caro demais). A janela maximizada cobre a área; o resíduo fica nas
   bordas.
3. **Limpeza sob demanda**: Power longo → "Limpar tela" (versão curta, **2 refreshes**: preto →
   frame, ~2,9 s). É o remédio quando o usuário reclama de fantasma.
4. **Não abusar de preto cheio**: barras pretas largas são as que mais deixam resíduo. O design usa
   preto em faixas finas (titlebar 24 px) e em texto; o corpo é branco.
5. **Fundo branco é a regra**: menos tinta = menos fantasma e mais contraste percebido.

### 2.6 Três cenários (com tempos)

| Cenário | Sequência | Tempo até o resultado |
|---|---|---|
| **Ver o clima** | toque no menu → Clima | menu 0,6 s (parcial) + app 1,42 s (1ª moldura) = ~2,0 s |
| **Anotar um lembrete** | abre Notas → 18 teclas → Enter | 1,42 s + 18×0,6 s + 0,6 s ≈ **12,8 s** |
| **Virar a página do leitor** | swipe ou botão ↓ | 1ª página 1,5 s; seguintes **~0,7 s** |

O cenário de digitação é o pior caso do produto e está tratado em §7.3: **Notas é captura curta,
não editor de texto**.

---

## 3. Layout

### 3.1 Do framebuffer ao vidro

```
framebuffer 400×240 (GREY8) --2×2--> painel 800×480 (4 níveis)
1 px lógico = 2×2 px físicos = 0,216 mm
1 mm = 4,63 px lógicos = 9,25 px físicos
área ativa: 86,5 × 51,9 mm (3,97", 235 ppi)
```

Todas as medidas deste documento são em **px lógicos** (a menos que diga "físico"). O mockup é
exportado a 800×480 (2×) e 1600×960 (4×) exatamente para mostrar o que o vidro mostra.

### 3.2 Zonas

| Zona | Retângulo (x,y,w,h) | mm | Conteúdo |
|---|---|---|---|
| **Barra** | 0, 208, 400, 32 | 86,5 × 6,9 | start, tarefas, status |
| **Área de janelas** | 0, 0, 400, 208 | 86,5 × 45,0 | desktop + janelas |
| **Gaveta** | 0, 144, 400, 64 | 86,5 × 13,8 | atividade (sobre a área de janelas) |
| **Janela restaurada** | 8, 8, 384, 192 | 83,0 × 41,5 | margem 8 em volta |
| **Janela maximizada** | 0, 0, 400, 208 | 86,5 × 45,0 | apps abrem assim |
| **Titlebar** | dentro da janela, 24 | 5,2 | título + botões |
| **Menu** | 2, 12, 156, 194 | 33,7 × 41,9 | 6 itens de 32 |

Não há barra de status separada: o status mora **dentro** da barra (relógio, temperatura,
atividade). Em 240 px de altura, uma faixa a mais custaria 5–13% da tela e um refresh a mais.

### 3.3 Grade

- Base **8 px** (1,73 mm) para posições; meio-passo **4 px** para ícones e paddings.
- Margem externa **8 px** (janela restaurada; a maximizada vai de 0 a 400); padding interno de
  janela **12 px** horizontal, **8 px** vertical.
- Botões e itens de menu ocupam múltiplos de 8 em altura (24, 32), exceto as teclas (28).
- Nada de layout fluido: cada tela tem posições fixas — o custo de recalcular é zero, e a
  previsibilidade é maior.

### 3.4 Alvos de toque

| Alvo | Lógico | Físico | mm | Uso |
|---|---|---|---|---|
| Primário | **32** | 64 | **6,9** | start, botão de tarefa, item de menu, tecla espaço |
| Padrão | **24** | 48 | 5,2 | fechar (X), max, teclas especiais |
| Mínimo | **20** | 40 | 4,3 | nunca para ação destrutiva |
| Tecla de texto | 32×28 | 64×56 | 6,9 × 6,0 | teclado |
| Proibido | 16 | 32 | 3,5 | só decoração/ícone |

Regras:
- **A área de toque é maior que o glifo.** O X tem glifo 7×7, desenhado a 6 px da borda, mas a área
  sensível é 24×24 (o canto direito inteiro da titlebar).
- **Bordas também contam**: um alvo não pode encostar em outro; mínimo 8 px entre alvos.
- A precisão do dedo (não medida, ~±2 mm) e o ruído do GT911 justificam 6,9 mm para o que importa.
- Alvos na borda inferior (barra) são alcançáveis com o polegar; a barra fica embaixo de propósito.

### 3.5 Tipografia

Só fontes que já estão no FS (custo 0). A escala é a do Inferno, com alturas reais:

| Token | Fonte (`/fonts/...`) | Linha | Ascent | mm/linha | Uso |
|---|---|---|---|---|---|
| `HERO` | lucidasans `latin1.13` (lsr.24) | 26 | 21 | 5,6 | hora, número grande |
| `BODY` | lucidasans `latin1.10` (lsr.18) | 19 | 16 | 4,1 | leitura, corpo de app |
| `CHROME` | lucidasans `latin1.8` (lsr.14) | 15 | 13 | 3,2 | título de janela, menu, botões |
| `MICRO` | lucidasans `latin1.7` (lsr.12) | 13 | 11 | 2,8 | metadados, hints |
| `MONO` | misc `latin1.6x13` | 13 | 11 | 2,8 | Log, cálculo, console |

Regras:
- **Corpo nunca abaixo de 15 px**; 13 px é metadado. No vidro, `MICRO` tem 2,8 mm de linha e
  ~1,9 mm de altura de caixa — lê-se a 30 cm, não a 50 cm.
- **Sem negrito sintético**: a escala é de tamanho, não de peso. (Bold existe no FS, mas não é
  necessário e custaria legibilidade em 4 tons.)
- **Sem texto cinza**: hierarquia por tamanho e posição. Cinza (`MID`) só em linhas de 1 px e na
  titlebar inativa.
- **Sem hifenização e sem justificação**: 42–53 caracteres por linha em `BODY`/`CHROME`; quebrar
  à esquerda.
- Console: `6 px` de avanço → **64 colunas** em 384 px; 12 linhas + prompt no Log.
- Nada de itálico (o `lsi` existe, mas em 4 tons vira borrão).

### 3.6 Os quatro tons

| Nível | Byte no FB | Aparência | Papel | Nunca |
|---|---|---|---|---|
| L0 | 0x00 | tinta | texto, bordas 1 px, titlebar ativa, botão ativo | fundos grandes (fantasma) |
| L1 | 0x60 | cinza escuro | **desktop** | texto sobre branco |
| L2 | 0xB0 | cinza claro | titlebar inativa, réguas, logo | texto de corpo |
| L3 | 0xFF | papel | fundo de janela, barra, menu, gaveta | — |

O byte exato dentro da faixa é indiferente: o driver faz `v>>6` (0x00–0x3F / 0x40–0x7F /
0x80–0xBF / 0xC0–0xFF). Nos mockups os níveis aparecem como 0 / 110 / 176 / 250 (mesmo desenho, sem
dithering); no vidro o contraste real é menor — comparar com `out/panel-toolbar.jpg`.

Três armadilhas reais:
1. **`#DDDDDD` vira branco.** O `v>>6` joga 0xDD no nível 3: a barra atual (`#dddddd`, §59.3)
   some contra a janela no vidro. Use L2 quando quiser separação real, ou 2-tons quando quiser
   partial.
2. **Cinza médio em texto não existe.** L2 sobre L3 tem contraste baixo; sobre L0, idem. Texto é
   sempre L0/L3.
3. **Dithering não.** Nada de Floyd–Steinberg: em e-ink vira chuvisco e o texto perde nitidez.

A paleta de foco: **preto = foco** (titlebar ativa, aba ativa, item selecionado). Não há cor para
codificar estado — em 4 tons, cor seria um nível de cinza a mais, e o contraste já está no limite.

**Cinza é fundo e identidade; interação é L0/L3.** Barra, menu, gaveta, titlebar, teclado e apps
são 2-tons (podem usar parcial). O L1 só aparece no desktop; o L2, na titlebar inativa e no logo.
Isso mantém o caminho rápido aberto sem abrir mão do visual do Inferno.

### 3.7 Densidade

| Tela | Colunas | Linhas | Observação |
|---|---|---|---|
| Log (mono 6 px) | 64 | 12 + prompt | ~770 caracteres por tela |
| Leitor `BODY` | 42 | 8 | ~336 caracteres/página |
| Leitor `CHROME` (denso) | 53 | 11 | ~580 caracteres/página |
| Notas (com teclado) | 42 | 3 | captura curta |
| Menu | 1 coluna | 6 itens | 32 px cada |

---

## 4. Interação

### 4.1 Vocabulário

| Gesto | Definição | Feedback | Custo | Quando |
|---|---|---|---|---|
| **tap** | down/up < 450 ms, < 12 px | tick no release | 1 refresh | tudo |
| **long-press** | ≥ 700 ms parado | 2 ticks aos 500 ms | 1 refresh | menu de contexto, limpar, mover (v2) |
| **swipe vertical** | ≥ 24 px, eixo dominante | tick | 1 refresh | página (leitor, log, listas) |
| **swipe horizontal** | ≥ 24 px | tick | 1 refresh | página do leitor |
| **drag de janela** | — | — | — | **não existe em v1** |

O limiar de 24 px (5,2 mm) evita página acidental; o de 12 px para tap evita que um tremor vire
swipe. Não há velocity, nem inércia, nem animação: o gesto termina no frame.

### 4.2 O que não existe (e por quê)

| Proibido | Motivo |
|---|---|
| Pinch/zoom | em e-ink, zoom é reflow; o texto já é paginado |
| Double-tap | ambíguo com tap e caro (2 refreshes) |
| Hover / focus por mouse | não há mouse; e não há tempo hábil |
| Scroll por pixel | 1,42 s por quadro; paginação é a única rolagem honesta |
| Drag contínuo | sem feedback durante o arrasto; mover é por toque (v2) |
| Animação/transição | o flash já é a transição |
| Caret piscando | piscar = refresh infinito |

### 4.3 Os três botões físicos

O hardware **não** tem start/back/menu: tem **Power/AI (GPIO4), ↑ (GPIO5), ↓ (GPIO6)** — três
teclas, duas delas de navegação. O mapeamento respeita o rótulo impresso (Power/AI, ↑, ↓) e o uso
real, não um teclado de desktop. A posição física dos três botões não está documentada no repo; o
desenho assume Power à esquerda e ↑/↓ à direita, a confirmar no gabarito.

| Botão | Toque curto | Toque longo (700 ms) | Racional |
|---|---|---|---|
| **Power/AI** (GPIO4) | **Menu do sistema** (abre/fecha o start) | **Gaveta do sistema**: bateria, temperatura, RTC, som on/off, "Limpar tela" | é a tecla "de sistema"; o rótulo AI/Power já sugere nível global. Longo = coisas que não se usam no fluxo |
| **↑** (GPIO5) | **Anterior**: página/linha/item anterior; no menu, sobe o foco | **Início**: iconifica a janela atual e mostra o desktop | navegação é o uso mais frequente; longo = sair do contexto |
| **↓** (GPIO6) | **Próximo**: página/linha/item seguinte; no menu, desce o foco | **Tarefas**: cicla entre janelas abertas | espelha o ↑; longo = trocar de contexto sem tocar no vidro |

Por contexto:

| Contexto | Power curto | Power longo | ↑ | ↓ |
|---|---|---|---|---|
| idle / desktop | abre o menu | gaveta do sistema | — | — |
| menu aberto | fecha o menu | gaveta | foco anterior | foco seguinte |
| app aberto | abre o menu (overlay) | gaveta | página anterior | página seguinte |
| diálogo | **cancela** (= X) | gaveta | — | — |
| gaveta de atividade | **cancela** a operação | — | — | — |
| leitor | menu | gaveta | página anterior | página seguinte |
| calculadora | menu | gaveta | — | — |

- **Não há "OK" físico.** Confirmação é sempre um toque no alvo; o caminho sem toque é
  Power → ↑/↓ → Power (o Power confirma o item focado quando o menu está aberto). Isso evita
  duplicar o "confirmar" em dois lugares e mantém o botão de sistema como navegação.
- **Nada de destrutivo em long-press**: fechar janela é o X, com alvo de 24 px. Long-press é
  sempre reversível (abrir gaveta, ir para o início).
- **Driver (requisito)**: GPIO4/5/6, pull-up, ativo em nível baixo, debounce 25 ms, repetição
  de 400 ms para ↑/↓ segurados, e um evento de "long" aos 700 ms. O Power é também tecla do PMIC:
  o firmware só deve reagir até ~2 s e ignorar pressões maiores (o corte é do hardware).
- **Sem driver ainda**: hoje os três botões não fazem nada. Enquanto não houver, o produto não
  pode depender deles (nenhuma ação exclusiva de botão).

### 4.4 Caminho sem toque

Existe um fluxo completo só com botões: **Power** (menu) → **↑/↓** (item) → **Power** (abre).
Dentro do app: **↑/↓** paginam. É o caminho para quem está com luva, para quem não quer sujar o
vidro e para acessibilidade motora. Ele não cobre digitação (não há teclado físico).

### 4.5 Atalhos

Hoje só no shell (UART): `Ctrl-P` despeja o framebuffer, `Ctrl-C` interrompe. Não há teclado no
vidro. Quando houver BLE/USB-HID, os atalhos serão os do `wm` (`Esc` = cancelar, setas = foco,
`Enter` = ativar) — mas isso é fase 3 e não muda este desenho.

---

## 5. Chrome do `wm`

### 5.1 Geometria

| Elemento | Medida | Notas |
|---|---|---|
| Borda da janela | 1 px L0 | sem sombra (custa contraste e não há tons) |
| Titlebar | 24 px | 5,2 mm; hoje são 22 px no `wm` (44 físicos) — 24 é a grade de 8 |
| Título | `CHROME` a 8 px da esquerda | truncar com "…" em 1 linha |
| Fechar (X) | glifo 7×7, área 24×24, 6 px da borda | sempre presente |
| Maximizar | glifo 9×9, área 24×24 | só em janelas de app (`About` não tem) |
| Canto | reto | raio de canto não sobrevive a 4 tons |

### 5.2 Estados

| Estado | Titlebar | Título | Botões |
|---|---|---|---|
| **ativa** | L0 (preto) | L3 | L3 |
| **inativa** | L2 | L0 | L0 |
| **diálogo** | L0 | L3 | só X |

A janela ativa é a única com titlebar preta. É o sinal mais forte possível em 4 tons e não depende
de cor. (O Tk hoje pinta a titlebar de **azul no foco**, que em e-ink vira preto — o efeito é o
certo por acidente; o certo é preto explícito, e o inativo em L2 com texto preto, não branco.)

### 5.3 Foco e ordem Z

- **Um foco por vez.** Foco é da janela; não há foco por widget.
- **Tocar numa janela a traz para frente e a foca no mesmo frame** — nunca um refresh só para
  levantar (P1). Se o toque também acerta um controle, os dois efeitos saem no mesmo commit.
- Sobreposição é permitida, mas o padrão é **maximizado**. Duas janelas lado a lado em 400×240
  dão 190 px cada — inútil.
- Diálogos ficam centrados a 320×184 e são a única sobreposição cotidiana. Um diálogo por vez.
- **`About` do `wm` hoje é desenhado no root, não em camada** (§59.4). Consequência: qualquer
  janela por cima dele deixa lixo. Requisito: `About` deve ser uma camada como as outras, ou ser
  tratado como tela de boot (sem sobreposição).

### 5.4 Janelas: tamanhos e comportamento

| Tipo | Tamanho | Redimensiona | Move |
|---|---|---|---|
| App | **400×208** maximizado; 384×192 restaurado | só maximizar/restaurar | não (v1) |
| Diálogo | 320×184, centrado | não | não |
| Gaveta | 400×64 | não | não |
| Menu | 156×194 | não | não |

- **Maximizar/restaurar**: o glifo □ na titlebar; restaurado, o app volta ao tamanho anterior
  (padrão 384×192, com margem 8). Sem redimensionamento por arrasto: alça de 8 px em 4,3 mm é
  erro garantido.
- **Mover (v2)**: long-press na titlebar → "toque para posicionar" (o próximo toque define o canto
  superior esquerdo). Um refresh por movimento, sem arrasto.
- **Fechar**: X. Se o app tem estado não salvo, o X abre um diálogo de 2 botões — e o Power
  cancela. Nunca fechar por long-press (destrutivo não pode ser gesto de memória).

### 5.5 A regra de transação

Hoje o `wm` desenha em duas etapas (mapear e depois `raise`/recompor) e isso custa 2 refreshes
(~2,9 s) em algumas ações (§61.8). O design exige:

```
begin → desenha tudo → commit → um epdrefresh
```

- O kproc do painel só deve acordar no **commit**, não a cada `flush`.
- Ações compostas (abrir app: mapear + focar + atualizar barra) são **uma** transação.
- O `EPDQUIET` de 100 ms já junta rajadas; a transação é a garantia semântica (não depende de
  timing).

### 5.6 O que o chrome nunca faz

- Não mostra ícone de "carregando" (a gaveta é o único lugar).
- Não muda de cor por estado (só L0/L2).
- Não tem sombra, gradiente, canto arredondado ou transparência.
- Não tem barra de título com dois andares: título e botões na mesma linha de 24 px.

---

## 6. Toolbar e menu start

### 6.1 Anatomia (400×32)

```
+--------+----------------------------+--------------------------+
| start  | tarefas (até 3)            | status 104 px            |
| 32×32  | botões de 48–96 × 24       | 14:32  23°  [·]          |
+--------+----------------------------+--------------------------+
 x=0      x=32                          x=296                 x=400
```

| Peça | x | w | Estado |
|---|---|---|---|
| start | 0 | 32 | normal (L0) / menu aberto (invertido: L3 com ícone L0) |
| tarefa | 32+ | 48–96 | normal / **ativa** (invertida) |
| relógio | 306–342 | ~36 | HH:MM, `CHROME` |
| temperatura | 350–372 | ~22 | `MICRO`, "23°" |
| atividade | 380–394 | 14 | ocioso (ponto 2×2) / ocupado (bloco com 3 pontos) |

- A barra é **branca com borda superior de 1 px preto**. Hoje ela é `#dddddd`, que no vidro vira
  branco: a borda é o que a separa da janela.
- O ícone do start é o rosto do Inferno (`vitasmall.bit`), **2-tons** — assim a barra inteira é
  candidata a partial mono. Hoje ele tem cinzas; a versão 2-tons é requisito.
- Máximo 3 tarefas visíveis; a quarta entra em "mais" (não implementado; improvável em 240 px).

### 6.2 Estados dos botões

| Botão | Normal | Ativo |
|---|---|---|
| start | L0 com ícone L3 | **L3 com ícone L0** (menu aberto) |
| tarefa | L3, borda L0, texto L0 | **L0, texto L3** |
| atividade | ponto L0 2×2 | bloco L0 14×14 com 3 pontos L3 |

Não há estado "pressionado" (§2.2b). O botão ativo é o resultado.

### 6.3 O menu

- **156×194**, ancorado em (2,12), acima do start.
- **6 itens de 32 px** (6,9 mm): About Inferno, Log, Notas, Relógio, Leitor, Calculadora.
- Ícone 16×16 **1-bit** à esquerda (x+8), rótulo `CHROME` em x+30.
- **Um nível, sem submenu.** Item indisponível **não aparece** (nada de item cinza: quebraria o 2-tons do menu).
- Foco: só aparece depois de ↑/↓ (o menu abre **sem** item focado, para o Power não disparar o
  primeiro por acidente). Foco = linha invertida.
- Sem atalhos exibidos, sem setas de submenu, sem separadores.
- `Log` é o primeiro app da lista: é a saída de emergência do sistema.

### 6.4 Abrir e fechar (custos)

| Ação | Modo | Custo | Nota |
|---|---|---|---|
| abrir o menu | parcial mono (janela 156×194) | ~0,6 s | a área do menu é toda L0/L3 |
| escolher um item | full grey (frame do app) | 1,42 s | o menu fecha **no mesmo frame** |
| tocar fora para fechar | full grey | 1,42 s | fecha "vazio": caro, mas previsível |
| Power para fechar | full grey | 1,42 s | idem |

Regra: **o fechamento do menu nunca é um refresh separado da ação**. Escolher um item = 1 refresh
total. Fechar sem escolher é o único caso de refresh "vazio" — e é aceitável porque o usuário vê o
flash como resposta ao seu cancelamento.

---

## 7. Aplicações-âncora

### 7.1 Visão geral

| App | 1ª moldura | Regime (2-tons) | Papel |
|---|---|---|---|
| **Log** | 1,42 s | 0,6 s, no máx. 1×/1,5 s | console, diagnóstico, saída |
| **Notas** | 1,42 s | 0,6 s/tecla | captura curta |
| **Relógio/Agenda** | 1,42 s | 0,6 s/minuto | hora, próximo evento |
| **Clima (SHT40)** | 1,42 s | 0,6 s/5 min ou toque | temperatura/umidade |
| **Leitor** | 1,42 s | 0,6 s/página | leitura paginada |
| **Calculadora** | 1,42 s | 0,6 s/tecla | aritmética curta |
| **About** | 1,42 s | — (tem cinza) | identidade/versão |

Todos os apps, menos o About, são **2-tons e maximizados**: é isso que os habilita ao regime de
0,6 s (estimado; §10.5). O About usa o logo em cinza e por isso é uma tela estática.

### 7.2 Log (console) e Shell (janela)

- **Log**: janela 400×204 (a área acima da barra); `MONO`; ~66 colunas × 11 linhas; quebra de
  linha pelo widget.  Mostra o **console do kernel** (`/dev/log`, anel de 16 KB): o boot desde a
  PSRAM/CPU até o `wm: join`, e depois o que o kernel imprimir.  Auto-tail
  (`.cons.t see end`).  Scrollbar à esquerda do texto (como no `wm/sh` do 4e).
- **Throttle**: o design pedia 1 refresh a cada 1,5 s com contador "↓ 12"; sem interrupção de
  timer no port não dá para contar tempo no cliente (§63.9 do `port-plan.md`).  Quem coalesce é a
  janela de silêncio do `epd` (100 ms): rajada de linhas = 1 refresh; linhas espalhadas = 1 cada.
  Para o log não se realimentar, `epd: r#`, `epd: framebuffer identico`, `flush#`, `beat:` e
  `vmachine: startup` **não entram no anel** (o UART vê tudo).
- **Shell**: janela separada (`wm/sh`, 396×196 em (2,2)), título "Shell".  É o `WmSh` clássico:
  texto, menu (noscroll/cut/paste/snarf/send), barra de botões.  O prompt `;` e o eco das
  mensagens do shell vivem **nesta** janela, não no Log.
- **Entrada**: não há teclado físico; digitar no console (UART) é digitar na janela com foco
  (`/dev/keyboard` → `wmlib kbdproc` → wm → cliente).  O eco local sai no console
  (`uart.c: consoleecho`), então o operador vê o que digita.  O teclado virtual futuro entra no
  mesmo caminho: injetar caracteres no cliente com foco.
- **Foco**: abrir o Log pelo botão da barra leva o foco para ele; tocar na janela do Shell
  devolve.  Cursor do texto: estático, **não pisca**.
- **2-tons de propósito**: titlebar preta + corpo branco + barra de rolagem preta. É o que permite
  o streaming a 0,6 s sem apagar cinza; a primeira moldura paga 1,42 s.
- Erros entram no Log do kernel (print) ou na janela do shell (stderr); a UI de erro mostra uma
  linha e "ver Log".

### 7.3 Notas (captura)

- Lista (5 itens de 32 px) ou editor com teclado; ambos 2-tons.
- Editor: 3 linhas `BODY`, caret **estático** (barra 2×15) que só se move quando o texto muda.
- Teclado: 4 linhas de 28 px (6,0 mm), teclas de 32 px, `123`/`espaço`/`retorno`; `⇧`, `del` e
  `ç` (pt-BR). Sem acentos mortos (´ ` ^ ~) na v1: o português digitado fica sem acento — decisão
  consciente para caber em 240 px (documentada no rodapé do app: "sem acentos na v1").
- **Limite de 80 caracteres por nota**, auto-save ao sair do editor. Acima disso, o caminho é o
  host (9P/UART), não o vidro.
- Custo: 0,6 s por tecla (parcial mono). 18 teclas ≈ 11 s + abertura. É o porquê de "captura
  curta", não editor.
- Vazio: "Nenhuma nota. Toque em + para começar." (uma linha `BODY`, sem ilustração).

### 7.4 Relógio e agenda (RTC PCF8563)

- Hora `HERO` 26 px (5,6 mm), data `CHROME`, próximo evento `BODY` (até 2 linhas).
- Atualiza **1× por minuto**, só quando visível; sem segundos.
- 2-tons → 0,6 s por minuto (parcial). Se o partial não existir, atualizar a cada 5 min (1,42 s).
- Agenda: lista de 4 itens de 32 px; toque abre o item; sem edição de texto no vidro (usa Notas).
- Sem RTC válido: "RTC sem hora — ajuste pelo shell" em `MICRO`.

### 7.5 Clima (SHT40)

- Temperatura `HERO` 26 px + unidade; umidade `BODY`; "atualizado 14:30" `MICRO`.
- Leitura a cada 5 min ou por toque; só redesenha se mudar ≥0,1 °C / 1% UR (hash do frame).
- 2-tons; sem gráfico, sem previsão (não há rede). Se o sensor falhar: "—" e o motivo em `MICRO`.
- **Sem WiFi, sem "carregando"**: o dado é local e chega em <100 ms; o custo é só o refresh.

### 7.6 Leitor

- Texto paginado em `BODY` (42×8) ou `CHROME` denso (53×11), alternável no menu do app.
- Página = 1 atualização: 1,42 s na primeira, **~0,6 s nas seguintes** (2-tons). **Sem rolagem.**
  Barra: título curto + "12/90".
- Zonas de toque: esquerda 30% anterior, direita 30% próxima, centro 40% = menu do app
  (densidade, marcador). ↑/↓ também paginam.
- Marcador: long-press no centro grava a página; o app reabre nela.
- Arquivos: `/lib/…` e `/usr/…`; sem EPUB na v1 (texto puro). Um livro de 30 KB ≈ 90 páginas.
- Vazio: "Nenhum texto em /lib. Copie por 9P ou pelo SD."

### 7.7 Calculadora

- 2-tons; display `HERO` + fita de 4 linhas `MONO`; teclado 4×5 de 88×30 (19×6,5 mm).
- Cada tecla = 1 parcial (0,6 s) + tick. 12 teclas ≈ 7 s para uma conta de 3 números.
- Só `+ − × ÷ % ± C`; sem científico, sem memória, sem histórico persistente.
- Erro (divisão por zero): display "erro" e a fita mostra a expressão; sem diálogo.
- **Por que existe**: é o app que melhor usa o modo 2-tons e o único em que 0,6 s por tecla é
  aceitável (a entrada é curta por natureza).

### 7.8 About

- Duas variantes: **boot** (320×184, texto) e **menu** (360×200, com o banner clássico).
- Uma tela, sem rolagem; versão/build/FS/waveform; "OK" fecha.
- É o único lugar com o logo; não repetir o logo em outros apps.

---

## 8. Adaptação por dispositivo

| Dimensão | Sticky (hoje) | Tab5 (futuro) | Invariante |
|---|---|---|---|
| Tela | 3,97" 800×480, 235 ppi | [5" 1280×720](https://docs.m5stack.com/en/core/Tab5), ~294 ppi | mm, não px |
| Lógico | 400×240 (2×2, 0,216 mm) | 640×360 (2×2, 0,173 mm) | grade de 8 px lógicos |
| Cores | 4 níveis | 16,7 M | papéis L0–L3 + 1 acento |
| Refresh | 1,42 s (grey) / 0,6 s (mono, est.) | 60 Hz | 1 gesto = 1 estado |
| Alvo primário | 32 px = 6,9 mm | **40 px** = 6,9 mm | ≥6,9 mm |
| Barra | 32 px | **40 px** | 6,9 mm |
| Titlebar | 24 px | **30 px** | 5,2 mm |
| Corpo | 19 px = 4,1 mm | **24 px** = 4,1 mm | 4,1 mm |
| Entrada | toque + 3 botões | toque multi (+ botões, se houver) | botões = navegação |
| Som | buzzer | alto-falante | ack ≤120 ms |
| Bateria | 750 mAh, sempre ligado | recarregável, uso ativo | — |

**O que muda no Tab5:**
- **Cor com papel fixo**: L0 `#141414` (tinta), L1 `#6E6E6E` (desktop), L2 `#B0B0B0` (moldura),
  L3 `#FFFFFF` (papel) e **um** acento, o azul do Inferno `#0000CC`, só para foco e atividade.
  Nada de Material: sem elevação, sem ripple, sem cantos de 8 px.
- **Movimento opcional**: transições de 120–160 ms em menu/janela; o modelo de estados colapsa
  (`processing` e `updating` viram um frame). Mas o fluxo mental continua o mesmo.
- **Mais densidade**: 640×360 permite 2 colunas no menu (12 itens) e o Log de 100 colunas; a
  hierarquia e os alvos em mm não mudam.
- **Botões**: o Tab5 não tem os três do Sticky; mapear Power/↑/↓ para gestos equivalentes ou
  manter só o power + toque. O desenho não pode depender deles.

**O que não muda:** o modelo de estados, a regra de um gesto por refresh, a gaveta, o conteúdo do
menu, os papéis dos 4 tons (mesmo com cor), os alvos em mm, o som como ack, a proibição de hover e
de caret piscando, e a regra "o vidro não mente".

---

## 9. Mockups

Arquivos em `out/`: `ux-*.png` (800×480, 2× do lógico) e `ux-*@2x.png` (1600×960). Os mockups são
desenhados em 400×240 com texto 1-bit (sem antialias) e exatamente 4 níveis — é o que o vidro
mostra, não uma idealização.

| Arquivo | O que olhar |
|---|---|
| `ux-home.png` | tela inicial: About + barra; titlebar preta = foco; status completo |
| `ux-menu.png` | menu aberto (6 itens, foco em Notas), start invertido, janela inativa |
| `ux-log.png` | Log maximizado, 12 linhas + prompt, barra de rolagem, tarefa ativa |
| `ux-about.png` | About clássico com banner, 3 linhas de versão, OK |
| `ux-notes.png` | Notas com teclado 2-tons, caret estático, `ç`, `del`, retorno |
| `ux-busy.png` | gaveta de atividade (`Abrindo o Log`, progresso 1 de 3, cancelar) |
| `ux-grid.png` | zonas, titlebar 24, margem 8, alvos 32/24/16, toolbar/status |

![Tela inicial](../out/ux-home.png)
![Menu start](../out/ux-menu.png)
![Log](../out/ux-log.png)
![About](../out/ux-about.png)
![Notas](../out/ux-notes.png)
![Ocupado](../out/ux-busy.png)
![Grade](../out/ux-grid.png)

Observações de leitura dos mockups:
- O cinza do desktop (L1) parece claro na tela do computador; no vidro ele é mais escuro
  (`out/panel-toolbar.jpg` mostra o real).
- A barra é branca de propósito: o `#dddddd` atual vira branco no painel e some contra a janela.
- O Log mostra 12 linhas de log + prompt (13 linhas de 13 px); a fonte real (6x13) dá 64 colunas,
  o mockup usa Menlo 11 (58 colunas) — a diferença é do mockup, não do desenho.

---

## 10. Métricas e checklist

### 10.1 Métricas de sucesso

| Métrica | Alvo | Como medir |
|---|---|---|
| **Ack** (commit → som) | ≤120 ms | timestamp do som + log do `wm` |
| **Refreshes por ação** | p50 = 1; ≥95% das ações em 1; máx = 2 | `epd: r#` + `gap=` (`scripts/epdstats.py`) |
| **Tempo até o frame novo** (1ª moldura) | p50 ≤1,6 s; p95 ≤2,0 s; máx 2,9 s | `draw + wait + total` do log |
| **Tempo em regime 2-tons** | p50 ≤0,8 s (est.) | idem, com partial; validar a medição |
| **Ações em 2 refreshes** | <5% | contagem de `gap` pequeno (<2 s) |
| **Espera sem sinal** | 0 ações >250 ms sem gaveta | revisão + log |
| **Precisão de toque** | ≥95% no alvo na 1ª tentativa | log de `touch down/up` × alvo desenhado |
| **Toques descartados** | <2% | som "ocupado" + log |
| **Fantasma** | nota ≥4/5 após 30 ações | inspeção visual padronizada |
| **Legibilidade** | 100% do texto ≥13 px (2,8 mm) | checklist |
| **Densidade do leitor** | ≥40 colunas em `BODY` | medição no app |
| **Refreshes/dia** | ≤300 em uso típico | contador do `epd` |

### 10.2 Como medir no silício

- **Refresh**: `out/boot-prof3-hardware.log` e `python3 scripts/epdstats.py <log>` — as colunas
  `draw`, `wait`, `wave`, `total` e `gap` dão tudo. O alvo é `wave=1219–1222 ms`, `total=1421–1434`.
- **2 refreshes**: `gap` entre refreshes < 2 s indica ação partida; `gap` grande é ação nova.
- **Toque**: `wm: touch down x=.. y=..` no UART; cruzar com a posição do alvo no layout.
- **Fantasma**: fotografar o painel (mesma luz) antes/depois de 30 ações e comparar com
  `out/panel-ghost.jpg`.
- **Som**: cronômetro no áudio (ou gravar o buzzer) para conferir ≤120 ms.

### 10.3 Checklist de revisão (para toda tela nova)

1. Cabe em **384×192** com margem 8, com a barra visível?
2. Todo texto é **13/15/19/26** e de uma fonte que já está no FS?
3. Alvos ≥ **32 px** (6,9 mm); exceções ≥24 px estão justificadas?
4. Nenhum estado depende de hover, press, animação ou caret piscando?
5. A tela declara **quantos refreshes por ação** (alvo: 1)?
6. Se alguma ação passa de 250 ms, existe **gaveta** com nome, tempo e cancelar?
7. Todo diálogo fecha com **X** e com **Power** (cancelar)?
8. Nenhuma ação destrutiva é exclusiva de long-press?
9. Só os 4 níveis; **nenhum texto cinza**; nenhum dithering?
10. Regiões que usam partial são **2-tons e opacas** (L0/L3)?
11. Rolagem é **por página**, nunca por pixel?
12. O usuário sempre sabe **onde está** (título/estado) e **como voltar**?
13. Erros: 1 linha, o que fazer; stack só no Log?
14. Nada é truncado em silêncio ("…" explícito; Log quebra linha)?
15. Streaming tem **throttle ≥1,5 s** e contador de pendências?
16. Sensor/rede ausente → estado "—" explícito, sem spinner?
17. O layout não muda entre estados (nada de reflow surpresa)?
18. Testado com dedo seco, úmido e na borda; fantasma conferido após 20 ações?

### 10.4 Contrato com o firmware (o que o design precisa)

| # | Requisito | Por quê | Fallback se não houver |
|---|---|---|---|
| F1 | Transação no `wm` (1 frame por gesto) | mata os 2,9 s (D1) | aceitar 2 refreshes e documentar |
| F2 | Partial mono com janela (0xFC) | gaveta, menu, teclado e apps 2-tons em ~0,6 s | tudo em 1,42 s (design degrada, não quebra) |
| F3 | Buzzer com `hz`/`ms` curtos | ack ≤120 ms (D2) | sem som; ack fica só no frame |
| F4 | Driver dos 3 botões | navegação sem toque (§4.3) | nenhuma ação exclusiva de botão |
| F5 | Throttle/coalescência de refresh | streaming e "ocupado" (§2.2e) | desenho em rajada; evitar apps de streaming |
| F6 | Limpeza de tela (2 refreshes) | fantasma (§2.5) | reboot |
| F7 | `About` como camada | §5.3 | manter `About` como tela de boot sem sobreposição |
| F8 | Ícone do start 2-tons | barra parcial mono | manter cinzas e abrir mão do partial na barra |

Nada disso muda a API 9P nem o modelo do Inferno; são ajustes de desenho e de driver.

### 10.5 Riscos e questões abertas

- **Partial não medido**: o regime de 0,6 s vem do LUT rápido do controlador (~600 ms, §61.4) e
  ainda não foi medido neste port. É a primeira medição a fazer (F2) antes de prometer tempos.
- **Partial destrói cinzas**: qualquer app que use parcial precisa ser 2-tons; um app "cinza" que
  peça parcial vai manchar. A regra é de design, mas precisa de validação no vidro, inclusive na
  transição cinza→branco da primeira moldura.
- **Fantasma acumulado**: o painel já mostrou resíduo; o passe de limpeza no boot é a mitigação
  mais barata, mas não foi implementado.
- **2 refreshes do `wm`**: enquanto F1 não existir, algumas ações custam 2,9 s — o pior caso do
  produto. É o item de maior impacto.
- **Teclado**: 0,6 s/tecla é o limite do aceitável; sem partial, a digitação fica inviável e
  Notas deve ser só leitura até F2.
- **Precisão do toque**: não medida; os 6,9 mm são uma aposta conservadora. Medir com 20 toques
  por alvo no silício.
- **Botões**: o Power é tecla do PMIC; o comportamento de long-press precisa ser validado com o
  hardware antes de prometer "gaveta do sistema".
- **Tab5**: as proporções em mm estão calculadas, mas o hardware não foi testado; a matriz §8 é
  uma diretriz, não uma medida.
