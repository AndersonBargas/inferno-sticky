# Limbo no host (macOS arm64)

O interpretador Dis precisa de headers gerados pelo compilador Limbo
(`runt.h`, `sysmod.h`, ...). O tree só traz binários do Limbo para
Linux/PowerPC e o build oficial do host é 32-bit (`-arch i386`), que não roda
mais no macOS atual. A receita abaixo compila o Limbo nativo em arm64.

## Build

Fontes em `inferno-os/limbo`, libs em `inferno-os/lib9|libbio|libmath|libmp`.
Compiladas com `clang -std=gnu89 -fcommon -w -I MacOSX/386/include -I include`.

Três correções foram necessárias:

1. **`dtoa`** (`libmath/dtoa.c`) acessa as palavras do `double` com
   `unsigned long*`; em LP64 isso lê 8 bytes e corrompe tudo. No build do host
   usamos uma cópia com `unsigned int*` (e `-D__LITTLE_ENDIAN`).
2. **`strtod` do dtoa** segfaultava no arm64; o binário do host usa o `strtod`
   da libc (`-Dstrtod=limbo_strtod` na cópia do dtoa).
3. Faltam funções que neste tree vêm do libc do Inferno: `mallocz`,
   `runebsearch`/`_runebsearch`, `runevsmprint`, `runevsnprint`,
   `getcallerpc`, `NaN`, `__readflm`, `__setflm`, `FPcontrol`, `FPinit`, `md5`
   — implementadas em `hostbuild/compat.c`.

O resultado é `hostbuild/limbo` (arm64, ~400 KB).

## Gerar os headers

```sh
./hostbuild/gen-headers.sh
```

Ele escreve em `inferno-os/libinterp/`: `runt.h` (interfaces de todos os
módulos, 74 KB), `sysmod.h`, `drawmod.h`, `prefabmod.h`, `tkmod.h`,
`mathmod.h`, `loadermod.h`, `freetypemod.h`, `cryptmod.h`, `ipintsmod.h`,
`keyring.h` e `keyringif.h`.

Nota: `-a` gera o header de *interfaces*; as tabelas `Runtab` de módulos
nativos vêm do `-t <Mod>` (stubs), que é o que a `mkfile` usa.

## Compilar o libinterp para o ESP32-S3

```sh
xtensa-esp32s3-elf-gcc -mabi=call0 -mlongcalls -mtext-section-literals \
  -Os -ffreestanding -std=gnu89 -fplan9-extensions -fcommon -w -nostdinc \
  -I../include -I../Inferno/xtensa/include -I. -I../os/port -I../os/esp32s3 \
  -c runt.c
```

Estado: 27 dos 28 arquivos do núcleo compilam (só `keyring` precisava do
`ipintsmod.h`, já gerado). `os/port/dis.c` (o device Dis do kernel) também
compila.

Ajuste necessário no tree: `include/mathi.h` declarava
`strtod(const char *, char **)`, conflitando com o `lib9.h` do kernel
(`char *`); a declaração foi alinhada.
