# Ponto flutuante no kernel

**English summary.** Dis `real` is an IEEE double and the ESP32-S3 has only a
single-precision FPU, so every real operation is a libgcc soft-float call. The
toolchain's libgcc is windowed-ABI only, and the kernel (call0) had stubs that
panicked. The kernel now assembles libgcc's own hand-written Xtensa routines
(`ieee754-df.S`, `ieee754-sf.S`) with `-mabi=call0` into `libsoftfp.a`, and
links the Limbo `Math` module with fdlibm and dtoa (`MATH=1`, the default). The
FPU stays off. Cost: +55 KB of flash, no DRAM (the constant tables go to the
DROM page). On the way, a limbo bug was found and fixed: on 64-bit hosts every
real constant in a `.dis` had its two words swapped. awk, seq, calc, units, fc
and iostats are now in the rootfs; `floattest` checks and times it all.

## O que estava faltando

O `real` do Limbo é um `double` IEEE 754. O ESP32-S3 tem FPU só de precisão
simples, então o GCC transforma cada `a+b` em `double` numa chamada da libgcc
(`__adddf3`, `__muldf3`, `__ltdf2`, `__fixdfsi`...). A libgcc do toolchain da
Espressif só existe na ABI windowed e não liga com o kernel, que é `-mabi=call0`.
Até aqui o `stubs.c` tinha essas funções dando `panic`, e o `time` derrubava o
Sticky (`panic: soft-float __floatsidf`). O módulo `Math` também não estava no
kernel, então `%g` no `print`, `sqrt`, `pow` etc. não existiam.

## A rota escolhida

| opção | por que sim / por que não |
|---|---|
| **libgcc do Xtensa, montada em call0** (escolhida) | `libgcc/config/xtensa/ieee754-df.S` e `ieee754-sf.S` são assembly escrito à mão para o Xtensa, com suporte às duas ABIs (`__XTENSA_CALL0_ABI__`). São as mesmas rotinas que o resto do mundo ESP32 usa, rápidas e pequenas (~2,9 KB das que o kernel usa). Licença GPL com a GCC Runtime Library Exception. |
| compiler-rt / SoftFloat em C | funcionaria, mas é maior e mais lento que o assembly da libgcc. |
| rotinas da ROM do S3 | a ROM tem a libgcc, mas windowed: cada operação passaria pela ponte call0→windowed. |
| ligar a FPU de precisão simples | não ajuda: o Dis usa `double`. E ligar o coprocessador exige salvar os registradores de FP na troca de contexto. |

Os fontes estão em `inferno-os/os/esp32s3/softfp/`, sem mudança, da tag
`esp-14.2.0_20260121` do GCC da Espressif (o toolchain do build). O
`esp32s3.mk` monta um objeto por rotina (`-DL_addsubdf3`, `-DL_muldf3`...) em
`libsoftfp.a`, e o linker só pega o que o kernel chama. O
`xtensa-config-builtin.h` é nosso: tira as opções do core dos `__XCHAL_*` do
compilador e desliga a FPU, porque o kernel nunca liga o coprocessador
(CPENABLE 0, sem troca de contexto de FP). Assim até o `__divsf3` usa só
registradores inteiros. Conferi o disassembly: nenhum objeto do kernel usa
instrução de FP.

## O que entrou no kernel

- **Instruções `real` do Dis** (`addf`, `mulf`, `divf`, `cvtfw`, `beqf`...): o
  interpretador já tinha tudo em C; agora as chamadas da libgcc existem. O JIT
  manda essas instruções para o interpretador (`punt`), então funcionam nos dois.
- **Módulo `Math`** (`MATH=1`, o padrão; `MATH=0` tira): `libinterp/math.c`,
  fdlibm e dtoa da `libmath`. O `mathmodinit` instala `%g`, `%e` e `%f` no
  `print`.
- **`fdlibmw.c`**: `sqrt`, `pow`, `exp`, `log`, `log10` e `fmod` pelos
  `__ieee754_*` do fdlibm. As versões da libkern (séries, `frexp` + Newton)
  não arredondam certo e saíram do build com `MATH=1`, junto com `floor`,
  `sin` e o `strtod` (o da `dtoa.c` é o correto).
- **`fpcontrol.c`**: `Math->FPcontrol` e `FPstatus`. O soft-float sempre
  arredonda para o mais próximo e não tem trap nem flag: o controle volta
  `RND_NR` sem traps e o status volta 0. Overflow e divisão por zero dão
  `Infinity` e `NaN`, como no IEEE sem trap.
- **libkern `frexp-arm.c` e `nan-arm.c`**: C puro para double little-endian,
  que é o layout do Xtensa também. Substituem o `NaN()` falso do `stubs.c`.
- **linker.ld**: as constantes do fdlibm e da dtoa, a tabela de funções do
  `Math` (`Mathmodtab`, só lida pelo `builtinmod`) e os nomes vão para a página
  de DROM (flash). Com o WiFi (`WIFI=3`) a página fica com 42,5 de 64 KB.
- `dtoa.c`: só a assinatura do `strtod` sem `const`, igual ao `kern.h`.

## O bug do limbo de 64 bits

Com o kernel certo, os testes ainda davam lixo: `1.5+0.25` imprimia `0` e
`1.0/3.0` saía `1.19e+103`. As duas palavras do double estavam trocadas. O
`dtocanon` do limbo separa o double num `union { double d; ulong ul[2]; }`, e
no host de 64 bits (Linux x86-64 e Mac arm64) `ulong` tem 64 bits: `ul[0]` era
o double inteiro e `ul[1]` ficava fora dele. Toda constante `real` dentro de um
`.dis` saía com as palavras na ordem errada. Agora o `dtocanon` usa
`unsigned int`. Dos `.dis` versionados só o `lib/string.dis` tinha constante
real. O `hostbuild/limbo` versionado (Mac arm64) ainda tem o bug; o build
reprodutível recompila o limbo do fonte e não usa ele.

## Custo

Build padrão do Sticky (`reterminal-sticky`, sem WiFi), antes e depois:

| | antes | depois | diferença |
|---|---|---|---|
| `kernel.bin` | 789.600 | 850.592 | +61 KB (flash) |
| `.irom` (código na flash) | 566.438 | 622.240 | +55,8 KB |
| `.dramro` | 116.336 | 116.104 | −232 B |
| `.data` | 61.409 | 61.433 | +24 B |
| `.bss` | 115.148 | 115.220 | +72 B |

DRAM total: −136 B. O soft-float em si é ~2,9 KB; o resto é o `Math`: dtoa
8,7 KB, `math.c` 4 KB, e o fdlibm inteiro (lgamma, erf, Bessel j0/j1/jn somam
~15 KB; dá para tirar se um dia o flash apertar). A partição do kernel tem
3 MB.

Rootfs: awk 41 KB, calc 33 KB, units 12 KB + `/lib/units` 10 KB, iostats
10 KB, fc 9 KB, seq 1 KB, floattest 5 KB.

## Desempenho

`floattest -b` no QEMU com `ICOUNT=2` (relógio virtual, uma instrução Xtensa =
4 ns, perto do S3 a 240 MHz sem contar cache e PSRAM). Nanossegundos por volta
do laço, laço incluído:

| operação | ns |
|---|---|
| laço com soma inteira | 100 |
| `addf` | 500 |
| `mulf` | 800 |
| `divf` | 3.100 |
| `bltf` (comparação) | 400 |
| `cvtwf` + `cvtfw` | 1.100 |
| `Math->sin` | 13.000 |

Uma soma de double custa umas 100 instruções a mais que uma soma inteira
(chamada do C pelo JIT + rotina). Dá uns 2 milhões de somas por segundo. No
aparelho os números saem com `floattest -b`. Se um dia pesar, o próximo passo
é o JIT chamar `__adddf3` direto em vez do `punt`, e copiar `movf`/`negf` sem
chamada.

## Utilitários que entraram

| comando | origem | teste no QEMU |
|---|---|---|
| awk | InferNode (MIT) | `echo 3 4 \| awk '{print sqrt($1*$1+$2*$2), $1/$2}'` → `5 0.75`; `printf "%.6f"`, `exp`, `length`, `-F:` |
| seq | InferNode (MIT) | `seq 1 0.5 3` |
| calc | Inferno | `echo 'sqrt(2)' \| calc` → `1.4142135623730951` |
| units | Inferno (+ `/lib/units`) | milha em metros |
| fc | Inferno | `fc 1 3 /` → `.3333333333333333` |
| iostats | Inferno | compila; não testado |
| time | (já estava, com inteiros, PR 66) | `time sleep 1` → `0.020l 1.000r 1.020t` |
| floattest | novo | 35 verificações: aritmética, comparação, conversões, `%g/%e/%f`, `real "..."`, `Math` |

O `%g` do Inferno imprime o número mais curto que volta ao mesmo double e sem
zero antes do ponto: `.375`, `4503599627370496`, `Infinity`. É o mesmo formato
do emu.

## Como testar

```sh
./scripts/docker-build.sh
(sleep 10; echo floattest; sleep 10) | ./scripts/runqemu.sh out/esp32s3-devkitc/flash.bin 25
```

Tem que terminar com `35 checks, 0 failed`. No aparelho, `floattest -b` dá os
tempos.
