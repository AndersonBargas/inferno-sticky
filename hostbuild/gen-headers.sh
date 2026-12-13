#!/bin/sh
# Gera os headers do interpretador Dis (runt.h e *mod.h) a partir dos .m.
set -e
R=/Users/anderson/repos/esp32/inferno-os
L=/Users/anderson/repos/esp32/hostbuild/limbo
cd $R/libinterp

$L -a -I../module ../module/runt.m > runt.h
$L -t Sys -I../module ../module/runt.m > sysmod.h
$L -t Draw -I../module ../module/runt.m > drawmod.h
$L -t Prefab -I../module ../module/runt.m > prefabmod.h
$L -t Tk -I../module ../module/runt.m > tkmod.h
$L -t Math -I../module ../module/runt.m > mathmod.h
$L -t Loader -I../module ../module/runt.m > loadermod.h
$L -t Freetype -I../module ../module/runt.m > freetypemod.h
$L -t Crypt -I../module ../module/runt.m > cryptmod.h
$L -t IPints -I../module ../module/runt.m > ipintsmod.h
$L -t Keyring -I../module keyringif.m > keyring.h
echo "ok: $(ls -la runt.h sysmod.h | wc -l) headers"
