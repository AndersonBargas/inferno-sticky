# O wm do Sticky na tela do computador (`cpu`)

O `cpu` do Inferno roda um programa em outra máquina usando a tela, o
mouse e o teclado de quem chamou. Com ele o `wm` roda no Sticky (CPU,
memória, arquivos e sensores do Sticky) e desenha na tela do computador,
na resolução dela, por exemplo um Mac em tela cheia.

```
Mac (emu)                                Sticky
  cpu tcp!sticky.local!6668 wm/wmstart ──► listen (porta 6668, rstyx)
  exporta / : /dev/draw, pointer,             autentica (certificados)
  keyboard, cons                              auxi/rstyxd
                                              monta o Mac em /n/client
                                              bind /n/client/dev antes de /dev
                                              wm/wmstart  → desenha no /dev/draw do Mac
```

A autenticação é a clássica do Inferno (`Keyring`, certificados de um
mesmo signer), a mesma de [`auth.md`](auth.md). Sem certificado do mesmo
signer o `listen` recusa a conexão.

## Jeito fácil: `scripts/sticky-wm`

Um script faz todo o lado do Mac (ou Linux): na primeira vez baixa e
compila o inferno64sdl em `~/.sticky-wm`, cria o signer e os dois
certificados e serve o do Sticky; ele mostra uma linha para colar no
console do Sticky, que guarda a chave no `/data` e liga o `cpu`. Nas
vezes seguintes só abre o wm do Sticky em tela cheia.

```sh
curl -fsSL https://raw.githubusercontent.com/AndersonBargas/inferno-sticky/master/scripts/sticky-wm -o ~/sticky-wm
chmod +x ~/sticky-wm
~/sticky-wm 192.168.1.128        # o IP do Sticky (este é o padrão)
```

Precisa do Homebrew e das ferramentas de linha de comando do Xcode (o
`build.sh --deps` do inferno64sdl instala SDL3, pkg-config e bison).
`--janela` abre numa janela 1600x1000; `--chaves-novas` refaz os
certificados. Depois de um reboot do Sticky, rode `sh /lib/cpusrv &` no
console dele (o script avisa e espera). As seções abaixo são o mesmo
processo à mão.

## O que está na imagem

| peça | onde |
|---|---|
| `auxi/rstyxd` | `/dis/auxi/rstyxd.dis`: recebe o comando, monta o cliente em `/n/client` e põe o `/dev` dele na frente |
| `auxi/cpuslave` | `/dis/auxi/cpuslave.dis`: carrega o comando pedido |
| `cpu` | `/dis/cpu.dis`: o lado cliente (o Sticky também pode chamar outra máquina) |
| `/lib/cpusrv` | script que liga o serviço: `bind` de `/usr` no `/data` e `listen -k default 'tcp!*!6668' {auxi/rstyxd&}` |

`wm/sh` nasce com metade da tela quando a tela é maior que 800x480 (no
painel continua 396x196).

## Passo a passo no Mac (Apple Silicon)

O Inferno original (`inferno-os`) só compila em 32 bits e não roda no Mac
ARM. Use o [inferno64sdl](https://github.com/pkreyenhop/inferno64sdl), um
fork 64 bits do Inferno clássico com SDL3 (Metal) e tela cheia. Ele usa a
mesma autenticação clássica (`appl/lib/auth.b` igual ao do Inferno 4e).
Os `.dis` dele são de 64 bits, mas isso não importa: entre as duas
máquinas só passam 9P e o protocolo do `/dev/draw`.

### 1. Compilar o emu (uma vez)

```sh
git clone https://github.com/pkreyenhop/inferno64sdl
cd inferno64sdl
./build.sh --deps          # brew install sdl3 pkg-config bison + build
```

### 2. Criar o signer e os certificados (uma vez)

No Terminal, na pasta do `inferno64sdl`, crie as pastas das chaves (o
emu une o `/usr` da árvore com a sua pasta de usuário do macOS e não deixa
criar diretório novo no `/usr` lá de dentro):

```sh
mkdir -p usr/$USER/keyring keydb tmp/share
./start-inferno.sh --shell
```

No shell do emu:

```
u=`{cat /dev/user}
auth/createsignerkey macsigner
auth/mkauthinfo -k 'key=/keydb/signerkey' $u > /usr/$u/keyring/default
auth/mkauthinfo -k 'key=/keydb/signerkey' inferno > /tmp/share/sticky.key
styxlisten -A 'tcp!*!5640' export /tmp/share
```

O primeiro `mkauthinfo` é o certificado do Mac (o usuário do emu é o seu
login do macOS), o segundo o do Sticky (usuário `inferno`). O `styxlisten
-A` serve `/tmp/share` sem autenticação só para o Sticky buscar o
certificado dele; feche o emu (`exit` ou Ctrl-C no Terminal) depois do
passo 3. Se o macOS perguntar sobre conexões de entrada para o `emu`,
permita.

### 3. Entregar o certificado ao Sticky (uma vez, no console do Sticky)

Troque `IP-DO-MAC` pelo IP do Mac na rede (Ajustes do Sistema > Wi-Fi >
Detalhes):

```
mkdir -p /data/usr/inferno/keyring
bind -c /data/usr /usr
rm /usr/inferno/keyring/default
mount -A tcp!IP-DO-MAC!5640 /n/remote
cat /n/remote/sticky.key > /usr/inferno/keyring/default
unmount /n/remote
```

(O `rm` antes evita sobrar o fim de um arquivo antigo maior no `/data`; se
não houver arquivo, o erro dele não importa.) O certificado fica no
`/data` e sobrevive ao reboot.

### 4. Ligar o serviço no Sticky (a cada boot)

```
sh /lib/cpusrv &
```

Deixa um `listen` na porta 6668. Cada conexão autenticada aparece no
console como `listen: authenticated on tcp!*!6668 as <usuário>`.

### 5. Rodar o wm do Sticky em tela cheia (no Mac)

Na pasta do `inferno64sdl`, crie uma vez o script (ele aparece como
`/sticky.sh` dentro do emu):

```sh
cat > sticky.sh <<'EOF'
bind -a '#i' /dev
cpu tcp!sticky.local!6668 wm/wmstart
echo halt > /dev/sysctl
EOF
```

e rode, sempre que quiser a tela:

```sh
INFERNO_FULLSCREEN=1 MacOSX/arm64/bin/emu -pimage=256m -r "$PWD" sh /sticky.sh
```

(O script evita as aspas e o `!` na linha do Terminal, que o zsh
interpretaria.) `wm/wmstart` sobe o wm do Sticky com a barra (o About fica no menu). O `bind -a '#i'
/dev` é necessário: o emu só põe o `/dev/draw` no `/dev` quando um
programa local abre a tela, e sem ele o `wm` do Sticky não acha o
`/dev/draw` do Mac e desenha no e-ink. Se `sticky.local` não resolver,
use o IP do Sticky (`tcp!192.168.x.y!6668`).

Para uma janela em vez de tela cheia, tire o `INFERNO_FULLSCREEN=1` e
passe o tamanho: `emu -g1600x1000 ...`. Para criptografar o canal,
`cpu -C rc4_256 ...` (o `aes_256_gcm` do Sticky não existe no emu).

## Testado

No QEMU (`QEMUETH=1`, rede slirp) com um `emu` clássico de 32 bits
(`inferno-os` do GitHub, Linux) numa tela X de 1920x1080: certificados
feitos pelo emu, `mount -A` para entregar o do Sticky, `sh /lib/cpusrv`,
`cpu tcp!127.0.0.1!6668 wm/wmstart`. O `listen` autenticou o usuário do
emu, o `wm` do Sticky ocupou os 1920x1080 com a barra embaixo, o menu
abriu com o mouse, `wm/sh` (960x540) recebeu teclado e listou o `/dev`
do Sticky (com `/dev/th` etc. por baixo do `/dev` do cliente) e o acme
abriu.

Depois, o mesmo roteiro com o `inferno64sdl` (commit `f0e534e`,
compilado no Linux amd64 com SDL3 3.2 sobre X11, `INFERNO_FULLSCREEN=1`
numa tela de 1920x1080): o signer e os certificados feitos por ele (64
bits) foram aceitos pelo Sticky, o `cpu` autenticou, e o wm do Sticky
ocupou a tela cheia do emu com mouse e teclado funcionando. Para o teste
o emu foi compilado com `ipif-posix` (o container não tem IPv6) e sem
áudio; no Mac o `./build.sh` normal serve.

## Limites conhecidos

- Se o emu do Mac fechar sem sair do wm, o wm do Sticky fica tentando
  desenhar e o console enche de `flushimage fail: ... Hangup`. Saia pelo
  menu da barra (Exit) antes de fechar o emu; se acontecer, `kill` o wm
  pelo `ps` no console do Sticky.
- O acme tenta mover o ponteiro (`cannot move pointer`): inofensivo.
- Os programas rodam como `inferno` no Sticky, qualquer que seja o
  usuário autenticado (não há `runas`).
