# Inferno no iPhone

O `emu` do Inferno como app de iPhone/iPad. A base é o
[inferno64sdl](https://github.com/pkreyenhop/inferno64sdl) (Inferno 4e em 64 bits com
SDL3), o mesmo emu que o [`scripts/sticky-wm`](../scripts/sticky-wm) usa no Mac. Ele
roda o `wm` no próprio iPhone, faz `mount` de 9P e `cpu` para o Sticky (o wm do
Sticky na tela do iPhone, como em [`docs/cpu.md`](../docs/cpu.md)).

## O que muda em relação ao emu do Mac

| | |
|---|---|
| `app/main-ios.c` | `main` do app (via `SDL_main`): copia a árvore do Inferno do app para `Documentos/inferno` (na primeira vez e a cada build novo), lê `/lib/ios/config` e chama o `main` do emu com `-r Documentos/inferno -c0 sh /lib/ios/init` |
| `emu/win-sdl3.c` | o `win-sdl3.c` do inferno64sdl com uma parte de toque (`INFERNO_TOUCH_UI`, ligada no iOS): tela cheia dentro da área segura (fora do notch/ilha), dedo = botão 1, dedo parado 0,5 s = botão 3 (menus), toque com dois dedos abre/fecha o teclado, e o teclado empurra a tela para o ponto tocado ficar visível |
| `emu/emu` | os dispositivos do emu do Mac sem `cmd` (o iOS não deixa criar processos) e sem `eia` (serial via IOKit) |
| `emu/mkfile` | o mesmo build do `emu/MacOSX`, mas gera `libemu.a` para o Xcode; o `main` do emu vira `emu_main` |
| `patches/alloc-mmap.patch` | as arenas de memória vêm de `mmap` sem `PROT_EXEC`: o iOS não dá páginas executáveis, e o Dis roda interpretado (`-c0`, sem JIT) |
| `root/lib/ios/` | `init` (programa inicial) e `config.example` |
| `app/CMakeLists.txt` | gera o projeto Xcode: o app, o SDL3 compilado da fonte e a árvore do Inferno em `Inferno.app/root` |

A tela é travada em paisagem, como o Sticky.

## Construir (no Mac)

Precisa do Xcode, do Homebrew e do cmake 3.28 ou mais novo (`brew install cmake`).

```sh
ios/build.sh --sim          # libs para iPhone e simulador, projeto Xcode e o app do simulador
ios/build.sh --open         # o mesmo e abre o projeto no Xcode
```

Na primeira vez ele baixa e compila o inferno64sdl para o Mac (usa o `limbo` e os `.dis`
dele) e baixa o SDL3. Tudo fica em `ios/work/` (fora do git).

## Instalar no iPhone

1. No iPhone: Ajustes > Privacidade e Segurança > **Modo de Desenvolvedor** ligado
   (o iPhone reinicia). Ligue o iPhone no Mac pelo cabo e confie no computador.
2. No Xcode: Settings > Accounts > adicione o seu Apple ID (o grátis serve).
3. `ios/build.sh --open`. No projeto, alvo **Inferno** > Signing & Capabilities: escolha o
   seu time em *Team*. Se o Xcode reclamar do *Bundle Identifier*, troque por um seu
   (por exemplo `com.seunome.inferno`), ou passe `--team TEAMID --bundle-id ID` ao
   `build.sh`.
4. Escolha o iPhone como destino e Run (⌘R). Na primeira vez o iPhone pede para confiar
   no desenvolvedor: Ajustes > Geral > VPN e Gerenciamento de Dispositivos.

Com Apple ID grátis o app vale 7 dias: depois é só dar Run de novo no Xcode. Com conta
paga de desenvolvedor vale um ano.

## Usar

- Toque = clique (botão 1). Segure o dedo parado meio segundo = botão 3 (o menu do wm,
  do acme). Toque com dois dedos = abre ou fecha o teclado.
- Os arquivos ficam em **Arquivos > No Meu iPhone > Inferno > inferno** (é a raiz do
  Inferno; dá para pôr e tirar arquivos por ali ou por AirDrop).
- Na primeira conexão o iOS pergunta se o app pode acessar a rede local: permita, senão
  `mount` e `cpu` para o Sticky não passam.

### O wm do Sticky no iPhone

1. O certificado: use o mesmo signer do Mac. Copie o certificado do Mac
   (`~/.sticky-wm/inferno64sdl/usr/$USER/keyring/default`, feito pelo `sticky-wm`) para
   **Arquivos > Inferno > inferno > usr > mobile > keyring > default** (o usuário do Inferno
   no iPhone é `mobile`).
2. Crie a configuração, num `wm/sh` do Inferno no iPhone:

   ```
   cp /lib/ios/config.example /lib/ios/config
   ```

   e edite `/lib/ios/config` (no acme, por exemplo): `start=sticky` e
   `sticky=tcp!IP-DO-STICKY!6668`.
3. No Sticky, `sh /lib/cpusrv &` (como no Mac). Feche o app de vez e abra de novo.

Se o `cpu` falhar ou você sair do wm do Sticky (Exit no menu), o app abre o wm local.

`scale` no config muda o tamanho: 1 dá a tela do iPhone em pontos (uns 750x390 num
iPhone 15 em paisagem, tirando o notch), 1.25 fica perto dos 800x480 do Sticky.

## Limites

- Sem JIT: o Dis é interpretado. Para o `cpu` isso pesa pouco (quem roda os programas é o
  Sticky; o iPhone só desenha).
- Sem `os`/`cmd` (o iOS não cria processos) e sem serial.
- Com o app em segundo plano o iOS congela o emu; conexões abertas (o `cpu`) podem cair.
- Mudar o tamanho da tela com o app aberto não redimensiona o wm.
