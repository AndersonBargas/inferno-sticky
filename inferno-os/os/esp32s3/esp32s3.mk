# Build do kernel do Inferno para o ESP32-S3 com o GCC Xtensa: a parte do
# SoC, incluida pelo Makefile de cada placa (os/<placa>/Makefile), no
# estilo Inferno (cada placa e' um diretorio em os/ que usa ../esp32s3).
# O make roda NO diretorio da placa: os objetos, kernel.elf/kernel.bin, as
# tabelas do root FS e o rootfs.img ficam la'.  Um .c ou .h da placa com o
# mesmo nome de um do SoC tem precedencia (vpath / -I.).
#
#   cd os/reterminal-sticky
#   make            -> kernel.elf
#   make image      -> kernel.bin (imagem de app da IDF)
#
# Precisa de ESP-IDF instalado (toolchain + bootloader); ver ../../README.md.

ROOT      := $(abspath ../..)
SOC       := $(ROOT)/os/esp32s3
WS        := $(abspath $(ROOT)/..)
# IDF_TOOLS_PATH (scripts/env.sh, or /opt/esp in the espressif/idf image)
# wins over the workspace copy.
IDF_TOOLS ?= $(if $(IDF_TOOLS_PATH),$(IDF_TOOLS_PATH),$(abspath $(ROOT)/../.espressif))
XTENSA    ?= $(firstword $(wildcard $(IDF_TOOLS)/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin))/
CC         = $(XTENSA)xtensa-esp32s3-elf-gcc
OBJCOPY    = $(XTENSA)xtensa-esp32s3-elf-objcopy
AR         = $(XTENSA)xtensa-esp32s3-elf-ar
PYTHON    ?= $(firstword $(wildcard $(IDF_TOOLS)/python_env/*/bin/python))
ESPTOOL    = $(PYTHON) -m esptool

# Board: the directory make runs in.  Pins, buses and panel geometry come
# from its board.h, the device table from its conf.c.
BOARD    ?= $(notdir $(CURDIR))
BOARDDIR := $(CURDIR)
ifeq ($(wildcard $(BOARDDIR)/board.h),)
$(error $(BOARDDIR) nao e' uma placa (falta board.h); rode o make em os/<placa>)
endif

# Flash size in the image header; a board with a smaller module sets it
# (and ships its own partitions.csv, used by scripts/mkflash.sh).
FLASHSIZE ?= 16MB

vpath %.c $(SOC)
vpath %.S $(SOC)
vpath %.s $(SOC)
vpath %.h $(SOC)

INCLUDES = -nostdinc -I$(ROOT)/include -I$(ROOT)/Inferno/xtensa/include \
	   -I. -I$(SOC) -I$(ROOT)/os/port -I$(ROOT)/libinterp

CFLAGS = -DNDEBUG -mabi=call0 -mlongcalls -mtext-section-literals -Os -g -ffunction-sections -fdata-sections -ffreestanding \
	 -std=gnu89 -fplan9-extensions -fcommon -w -MMD -MP -D'USED(...)=((void)0)' -D'SET(...)=((void)0)' $(INCLUDES)

# Modulo Dis inicial (ver main.c): o shell por padrao no bring-up.
# O make nao rastreia CFLAGS, entao um .stamp com a configuracao da
# imagem forca o main.o a ser recompilado quando ela muda:
#   make image INITMOD=/dis/wm/wm.dis
#   make image                      # volta ao shell
ifdef INITMOD
CFLAGS += -DINITMOD=\"$(INITMOD)\"
endif
# INITBINDI=1: INITMOD binds #i (draw) itself, after setting the screen
# scale (main.c; scripts/epdbench.sh)
ifdef INITBINDI
CFLAGS += -DINITBINDI=$(INITBINDI)
endif

# Dump automatico do framebuffer N ms apos o boot (0 = so' com Ctrl-P,
# ver main.c).  Sem timer no port, o atraso e' um laco ocupado.
ifdef FBDUMPMS
CFLAGS += -DFBDUMPMS=$(FBDUMPMS)
endif

# Injecao sintetica de ponteiro para validar o caminho ate' o wm no QEMU
# (o QEMU nao emula o GT911): make image INITMOD=/dis/wm/wm.dis TOUCHTEST=1
ifdef TOUCHTEST
CFLAGS += -DTOUCHTEST=$(TOUCHTEST)
endif

# Diagnostico do GT911 no silicio: dump periodico de status/INT/ponto e
# do config (0x8047..), wakeup por INT alto e reset de prova.
#   make image INITMOD=/dis/wm/wm.dis TOUCHDIAG=1
ifdef TOUCHDIAG
CFLAGS += -DTOUCHDIAG=$(TOUCHDIAG)
endif

# Performance do painel e-ink (epd.c, round 63):
#   EPDSPI=1     SPI2 por hardware nos refreshes (0 = bit-bang; o
#                autoteste do SPI2 roda de qualquer jeito)
#   EPDUS=1      esperas pelo SYSTIMER em vez do laco de delay()
#   EPDQUIET=ms  janela de silencio antes de mandar a imagem (100)
#   EPDWIN=1     partial mono manda so' as linhas que mudaram (padrao 0: o quadro inteiro; o 1 deixou texto quebrado no vidro)
#   EPDSKIPFILL=0 mantem FILL_OLD/FILL_NEW em todo refresh (1 = so' no 1o)
# Botoes fisicos (GPIO4/5/6, ver docs/port-plan.md §73 e buttons.c):
#   BUTTONSTEST=1  roteiro sintetico do driver no QEMU (sem botoeira)
ifdef BUTTONSTEST
CFLAGS += -DBUTTONSTEST=$(BUTTONSTEST)
endif

ifdef EPDSPI
CFLAGS += -DEPDSPI=$(EPDSPI)
endif
ifdef EPDUS
CFLAGS += -DEPDUS=$(EPDUS)
endif
ifdef EPDQUIET
CFLAGS += -DEPDQUIET=$(EPDQUIET)
endif
ifdef EPDQUIETMAX
CFLAGS += -DEPDQUIETMAX=$(EPDQUIETMAX)
endif
# EPDMAXWAIT=ms: a client that never stops drawing gets a refresh this
# long after its first drawing not yet shown (500; 0 = when it stops).
ifdef EPDMAXWAIT
CFLAGS += -DEPDMAXWAIT=$(EPDMAXWAIT)
endif
ifdef EPDWIN
CFLAGS += -DEPDWIN=$(EPDWIN)
endif
ifdef EPDPARTIAL
CFLAGS += -DEPDPARTIAL=$(EPDPARTIAL)
endif
# EPDDITHER=0: a change to grey pays the grey full again (epd.c); the
# default draws grey as a dither pattern inside the mono partial.
# EPDAREAPCT: % of changed pixels above which a partial becomes a full.
ifdef EPDDITHER
CFLAGS += -DEPDDITHER=$(EPDDITHER)
endif
ifdef EPDAREAPCT
CFLAGS += -DEPDAREAPCT=$(EPDAREAPCT)
endif
# Panel boot init (epd.c): EPDFAST=1 keeps only the waits the SSD1677
# datasheet asks for (short reset pulses, 20 ms rail, real-ms BUSY window);
# the conservative values stay the default.
ifdef EPDFAST
CFLAGS += -DEPDFAST=$(EPDFAST)
endif
ifdef EPDSKIPFILL
CFLAGS += -DEPDSKIPFILL=$(EPDSKIPFILL)
endif
ifdef EPDNOSKIP
CFLAGS += -DEPDNOSKIP=$(EPDNOSKIP)
endif
# CPU240FORCE=1: accept 240 MHz without checking SYSTEM_PLL_FREQ_SEL.  Only
# for QEMU, which does not model the bit (it reads 0 = PLL at 320 MHz), to
# exercise the 240 MHz path (dbias via the ROM) of the power profiles.
ifdef CPU240FORCE
CFLAGS += -DCPU240FORCE=$(CPU240FORCE)
endif

# Estrategia de arme do latch de energia (power.c, ver docs/port-plan.md
# §72): 0 = D=45/CP=46 (default), 1 = nets trocadas, 2 = borda dupla,
# 3 = +GPIO39=0, 4 = duas bordas, 5 = polaridade invertida (D=45=0).
#   make image POWERMODE=5
ifdef POWERMODE
CFLAGS += -DPOWERMODE=$(POWERMODE)
endif

# Fuel gauge BQ27220 (round 83): BQTEST=1 troca o I2C por valores
# plausiveis (4120 mV, -120 mA, 78%, 1234/1500 mAh) para validar o
# /dev/battery e a ficha 09 no QEMU, onde o gauge nao existe.  NAO vai no
# silicio.
ifdef BQTEST
CFLAGS += -DBQTEST=$(BQTEST)
endif

# Relogio de parede sem o PCF8563 (SO' QEMU): poe a base do /dev/time.
# NAO vai no silicio.
#   make image TODTEST=1796089675
ifdef TODTEST
CFLAGS += -DTODTEST=$(TODTEST)
endif

# Dis interpreter profiling (xec.c/dis.c, see docs/dis-performance.md):
# counts Dis instructions executed, prints the rate per second and the
# opcode mix.  Costs ~1-3%; measurement only, off by default.
#   make image DISPROF=1                 # rate + top-16 opcodes
#   make image DISPROF=1 DISPAIR=1       # + opcode pairs (superinstructions)
#   make image DISPROF=1 DISPROFMS=40000 # histogram dump later
ifdef DISPROF
CFLAGS += -DDISPROF=$(DISPROF)
ifdef DISPROFMS
CFLAGS += -DDISPROFMS=$(DISPROFMS)
endif
ifdef DISPAIR
CFLAGS += -DDISPAIR=$(DISPAIR)
endif
ifdef DISPROFNOEXIT
CFLAGS += -DDISPROFNOEXIT=$(DISPROFNOEXIT)
endif
endif

# Perfil de energia default (profile.c, round 83): eco|equilibrado|desempenho.
#   make image ... PROFILE=eco
# O default e' "equilibrado" (CPU 160 MHz).  PROFILE=eco gera uma imagem
# de 80 MHz sem tocar no codigo, para uma unidade que nao suba a PLL.
ifdef PROFILE
CFLAGS += -DPROFILE=\"$(PROFILE)\"
endif

# Escrita na particao `data' (flashwr.c, ver docs/port-plan.md §77):
#   FLASHWRTEST=1  roda o autoteste no boot (erase + page program +
#                  leitura de volta do setor 0 da `data'); e' o unico
#                  caminho que escreve no flash sem ser por um arquivo
ifdef FLASHWRTEST
CFLAGS += -DFLASHWRTEST=$(FLASHWRTEST)
endif

# DATARO=1 (round 84.12): mount the `data' partition read-only at runtime.
# It is the safe image while the PP/SE write path is not confirmed on
# silicon: the default tree is expected to be pre-programmed in the flash
# image and no SPI1 write/erase command is issued.
ifdef DATARO
CFLAGS += -DDATARO=$(DATARO)
endif

# Instrumentacao do travamento em runtime (beat.c): linha `beat: ...' a
# cada 5 s no console, alerta de inatividade e contadores de touch/refresh.
#   make image BEAT=0     # desliga (so' deixa de imprimir)
ifdef BEAT
CFLAGS += -DBEAT=$(BEAT)
endif

# Draw-path profile: time memdraw against dstflush for every 'd' and 's'
# in os/port/devdraw.c (the `perf: desenho' line).  Off by default.
ifdef PERFDRAW
CFLAGS += -DPERFDRAW=$(PERFDRAW)
endif

# Memory-system performance (docs/reterminal-perf.md).  All three are ON by
# default; =0 restores the previous behaviour for an A/B on the glass.
#   DRAMSTACK=1  kernel stacks come from the internal DRAM (bank 0) while
#                it has room, instead of the PSRAM (proc.c, xallocbank0)
#   CACHEBIG=1   I-cache 32 KB/8 ways/32 B and D-cache 64 KB/8 ways/64 B
#                (l.s); 0 = the old 16 KB / 32 KB with 32 B lines
#   IRAMHOT=1    the Dis interpreter loop, decode, heap/GC, the pool
#                allocator and memdraw run from IRAM (iramhot.ld), not
#                through the flash I-cache
# Flash QIO is not a kernel flag: the IDF bootloader switches the flash to
# QIO (QE bit + SPI0 read mode) when it is built with
# CONFIG_ESPTOOLPY_FLASHMODE_QIO=y, and the image headers stay `dio' (as in
# IDF).  See scripts/mkbootloader.sh and FLASHMODE=qio in mkflash.sh.
DRAMSTACK ?= 1
CACHEBIG ?= 1
IRAMHOT ?= 1
ifneq ($(DRAMSTACK),0)
CFLAGS += -DKSTACKDRAM=1
endif
ifneq ($(CACHEBIG),0)
CFLAGS += -DDCACHELINE=64
CACHE_LD = -Wl,--defsym=_icache_size=0x8000 -Wl,--defsym=_icache_ways=8 -Wl,--defsym=_icache_line=32 \
	   -Wl,--defsym=_dcache_size=0x10000 -Wl,--defsym=_dcache_ways=8 -Wl,--defsym=_dcache_line=64
else
CFLAGS += -DDCACHELINE=32
CACHE_LD = -Wl,--defsym=_icache_size=0x4000 -Wl,--defsym=_icache_ways=8 -Wl,--defsym=_icache_line=32 \
	   -Wl,--defsym=_dcache_size=0x8000 -Wl,--defsym=_dcache_ways=8 -Wl,--defsym=_dcache_line=32
endif
# Timing and idle (docs/reterminal-perf.md).  Both ON by default; =0
# restores the previous behaviour for an A/B on the glass.
#   CCOUNTDELAY=1  delay()/microdelay() wait on the CPU cycle counter
#                  (CCOUNT): 1 ms and 1 us are real whatever runs from IRAM
#                  or the cache size.  0 = the old calibrated busy loops,
#                  whose length depends on where the code runs from.
#   IDLEWAIT=1     the scheduler's idle loop runs `waiti 0' (core stopped
#                  until the next interrupt: the 100 Hz tick at least)
#                  instead of spinning.
CCOUNTDELAY ?= 1
IDLEWAIT ?= 1
ifneq ($(CCOUNTDELAY),0)
CFLAGS += -DCCOUNTDELAY=1
endif
ifneq ($(IDLEWAIT),0)
CFLAGS += -DIDLEWAIT=1
endif
# Init tardio (sessao de performance): touch e sensores DEPOIS do primeiro
# frame (ver docs/port-plan.md §77.10).  Fora do caminho critico do pixel.
ifdef LATEINIT
CFLAGS += -DLATEINIT=$(LATEINIT)
endif

# Sessao de baseline (2026-12-13), todas OFF por default:
#   IDLEGC=1        idle GC only when the heap changed (G3, docs/gc-options.md)
#   HOTDEC=1        specialize the 8 hot decode modes in the xec() loop (P3)
#   BATGUARD=1      low-battery guard: below BATLOW avoid the full grey refresh
#   BATLOW=n        threshold in % (default 15)
#   TOUCHWAKERETRY=n  auto-rearm after n idle wakes (default 24; 1 forces the
#                     suspect path in QEMU for the stall tests)
ifdef IDLEGC
CFLAGS += -DIDLEGC=$(IDLEGC)
endif
ifdef HOTDEC
CFLAGS += -DHOTDEC=$(HOTDEC)
endif
# JIT: compile Dis modules to Xtensa when they load (libinterp/comp-xtensa.c).
# On by default since 2026-12-16 (measured on the Sticky, docs/dis-jit.md);
# JIT=0 boots interpreted, JIT=2 also prints each module.  /dev/jit switches
# it at run time (0 off, 1 on, 2 verbose).
JIT ?= 1
CFLAGS += -DJIT=$(JIT)
# JITPROF=1: print the code size of each compiled module by Dis opcode
# (`jitsz'/`jitop' lines; scripts/jitprof.py sums them)
ifdef JITPROF
CFLAGS += -DJITPROF=$(JITPROF)
endif
# JITTEST=1: boot self-test of executable PSRAM (jitmem.c)
ifdef JITTEST
CFLAGS += -DJITTEST=$(JITTEST)
endif
# FAULTTEST=1: failpoints for the tests of what happens when memory runs
# out, never in a release.  At boot the pools are refused their arenas
# (poolfaulttest, port/alloc.c); `echo fail N > /dev/jit' makes the Nth
# allocation of the next module the JIT compiles fail (jitfault.dis).
# A kproc breaks the scheduler and the stacks on purpose (port/faulttest.c).
# scripts/faulttest-qemu.sh builds with it and runs them all.  It also puts
# /dev/healthtest in (health.c), which hangs and crashes the kernel for
# scripts/healthtest-qemu.py, and /dev/faultctl (devfault.c), which makes
# I2C and the flash fail for scripts/faultio-qemu.py.
ifdef FAULTTEST
CFLAGS += -DFAULTTEST=$(FAULTTEST)
MEMTEST ?= 1
endif
# MEMTEST=1: at boot, memmove, memset and memcmp are checked against byte
# loops and timed beside them, in internal DRAM and in PSRAM (memtest.c).
# FAULTTEST=1 turns it on.
ifdef MEMTEST
CFLAGS += -DMEMTEST=$(MEMTEST)
endif
# DRAWTEST=1: at boot, the cycles memimagedraw takes for letters, fills,
# copies and pictures (drawtest.c).
ifdef DRAWTEST
CFLAGS += -DDRAWTEST=$(DRAWTEST)
endif
ifdef BATGUARD
CFLAGS += -DBATGUARD=$(BATGUARD)
endif
ifdef BATLOW
CFLAGS += -DBATLOW=$(BATLOW)
endif
ifdef TOUCHWAKERETRY
CFLAGS += -DTOUCHWAKERETRY=$(TOUCHWAKERETRY)
endif

# WiFi (rounds 71-77, see docs/port-plan.md §86-§89):
#   WIFI=1   vtable + minimum blob pull and the boot test (Phase A)
#   WIFI=2   also call esp_wifi_init_internal (Phase B init)
#   WIFI=3   also set_mode/start at boot and the Phase C kprocs after the
#            scheduler exists (ppTask, ets_timer, blocktest, scan)
# The blob objects come from wifi/extract.py (ar x + objcopy --redefine-sym
# for the libc symbols that collide with the kernel).
#   WIFIPHY=0    no PHY (QEMU: the analog calibration never finishes)
#   WIFIPHY=1    real register_chipv7_phy (silicon)
#   WIFIPHY=2    fake g_phyFuns table (QEMU: exercises the rest of start)
#   WIFITRACE=1  trace every vtable slot entered (boot, before scheduler)
#   WIFIPROF=1   sample the interrupted PC in the tick during bring-up
#   WIFIKICK=1   clear the MAC-disable bits before start (experiment)
#   WIFIRST1=1   reset only WIFIMAC (like periph_module_reset)
#   WIFIINT=1    unmask interrupts around esp_wifi_start (experiment, see
#                docs/port-plan.md §91: the boot context runs at
#                INTLEVEL=15, so the clock tick -- and the WIFIPROF 5 s
#                dump -- cannot run while the start spins)
ifdef WIFITRACE
CFLAGS += -DWIFITRACE=$(WIFITRACE)
endif
ifdef WIFIPROF
CFLAGS += -DWIFIPROF=$(WIFIPROF)
endif
ifdef WIFIKICK
CFLAGS += -DWIFIKICK=$(WIFIKICK)
endif
ifdef WIFIRST1
CFLAGS += -DWIFIRST1=$(WIFIRST1)
endif
ifdef WIFIINT
CFLAGS += -DWIFIINT=$(WIFIINT)
endif
# WIFISAE=1: WPA3-Personal (SAE) hooks in the supplicant table (wpacb.S)
ifdef WIFISAE
CFLAGS += -DWIFISAE=$(WIFISAE)
endif
ifdef WIFIPHY
CFLAGS += -DWIFIPHY=$(WIFIPHY)
endif
ifdef WIFI
CFLAGS += -DWIFI=$(WIFI)
# libmemdraw's draw buffers: 4 instead of 10 (17 KB of .bss) so the blob's
# data fits under the 16 KB boot stack (linker.ld)
CFLAGS += -DNDBUF=4
-include $(SOC)/wifi/obj.mk
WIFIOBJS := $(addprefix $(SOC)/,$(WIFIOBJS))
ROM_LD = $(SOC)/wifi/rom.ld
WIFI_OBJ = wifi/osi.o wifi/osi_stubs.o wifi/osi_vtable.o wifi/syms.o \
	   wifi/syms_stubs.o wifi/regdata.o wifi/phyinit.o wifi/fakephy.o \
	   wifi/osi_block.o wifi/wblock.o wifi/wpacb.o wifi/wpa.o wifi/sae.o wifi/etherwifi.o wifi/wifiprof.o wifi/blocktest.o wifi/wifi.o
WIFI_EXTRACT = $(SOC)/wifi/.extracted
endif

# Bluetooth LE (docs/ble.md): BLE=1 links the controller blob
# (libbtdm_app.a + libbtbb.a, extracted by ble/extract.py), its OS table
# (ble/gen.py) and #b (/dev/hci, /dev/hcictl).  It shares the WiFi shim
# and the PHY, so it needs WIFI=3.  The controller stays off until
# `echo on >/dev/hcictl`.
ifdef BLE
ifneq ($(WIFI),3)
$(error BLE=1 needs WIFI=3 (the controller shares the WiFi shim and PHY))
endif
CFLAGS += -DBLE=$(BLE)
-include $(SOC)/ble/obj.mk
BLEOBJS := $(addprefix $(SOC)/,$(BLEOBJS))
BLE_OBJ = ble/ble.o ble/btosi_stubs.o ble/btosi_vtable.o ble/btcfg.o ble/vhcicb.o
BLE_EXTRACT = $(SOC)/ble/.extracted
BLE_LD = $(SOC)/ble/romble.ld
endif

# Relogio (round 69, ver docs/port-plan.md §69):
#   IRQTEST=1      imprime `irq: N' no console uma vez por segundo, de
#                  dentro do ISR (sem lock/fmt: so' uartputc)
#   CLOCKPREEMPT=1 preempcao no tick (sched() do ISR; so' com
#                  WINDOWBASE==0 -- ver clock.c)
#   WINTEST=1      teste sintetico de window overflow/underflow: chama
#                  wtest(24) (ABI windowed, 24 call8 aninhados) e confere
#                  os 24 niveis de registradores
ifdef IRQTEST
CFLAGS += -DIRQTEST=$(IRQTEST)
endif
ifdef CLOCKPREEMPT
CFLAGS += -DCLOCKPREEMPT=$(CLOCKPREEMPT)
endif
ifdef WINTEST
CFLAGS += -DWINTEST=$(WINTEST)
endif

# Parte genérica do kernel que já compila com o GCC.
# alarm.c entra no round 69: checkalarms() e' o que acorda o tsleep do
# Sys->sleep quando o tick do SYSTIMER chega (antes era um stub e o sleep
# nunca voltava).  O talarm vem de la'; o stub saiu do stubs.c.
# A board with a display adds devdraw and devpointer through BOARDPORT
# (they need its screen.h).
PORT = alloc xalloc allocb chan dev devXXX devcons devdup devenv devindir devpipe devroot latin1 print qio parse pgrp proc qlock taslock sysfile dis exception inferno dynld devprog devsrv discall alarm devmnt exportfs nocache netif netaux dial $(BOARDPORT)
ifneq ($(KEYRING),0)
PORT += devssl
endif
ifdef FAULTTEST
PORT += faulttest
endif

TK_OBJ = $(patsubst $(ROOT)/libtk/%.c,libtk/%.o,$(wildcard $(ROOT)/libtk/*.c))
ML_OBJ = $(patsubst $(ROOT)/libmemlayer/%.c,libmemlayer/%.o,$(filter-out $(ROOT)/libmemlayer/lalloc-x11.c,$(wildcard $(ROOT)/libmemlayer/*.c)))
DR_OBJ = $(patsubst $(ROOT)/libdraw/%.c,libdraw/%.o,$(filter-out $(ROOT)/libdraw/test.c $(ROOT)/libdraw/freesubfont.c $(ROOT)/libdraw/subfontcache.c $(ROOT)/libdraw/subfontname.c,$(wildcard $(ROOT)/libdraw/*.c))) $(patsubst $(ROOT)/libmemdraw/%.c,libmemdraw/%.o,$(filter-out $(ROOT)/libmemdraw/drawtest.c $(ROOT)/libmemdraw/iprint.c,$(wildcard $(ROOT)/libmemdraw/*.c)))

LI = runt conv string heap gc link load readmod raise sign stack xec alt dec geom draw tk

# The interpreter headers (sysmod.h, ...) are generated by
# hostbuild/gen-headers.sh and are not versioned.  A limbo whose md5 was a
# stub wrote signature 0 for most functions; the .dis in rootimg/ now carry
# the real signatures and would not link against such a kernel.
ifneq ($(wildcard $(ROOT)/libinterp/sysmod.h),)
ifneq ($(shell grep -c '"create",0x0,' $(ROOT)/libinterp/sysmod.h),0)
$(error libinterp/sysmod.h has zero type signatures (old limbo with a stub md5): rebuild hostbuild/limbo and run hostbuild/gen-headers.sh, see docs/limbo-host.md)
endif
endif

# Keyring, IPints and Crypt: Inferno authentication (certificates signed by
# a key server, mutual authentication on mount/listen), the factotum's
# arithmetic and the channel encryption of devssl (#D).  KEYRING=0 builds
# the kernel without them (mount -A only, as before).
KEYRING ?= 1
ifneq ($(KEYRING),0)
LI += keyring ipint crypt
CFLAGS += -DKEYRING=1
endif
LI += comp-xtensa
LI += qmat

# Floating point (docs/float.md).  The core has a single-precision FPU
# that the kernel leaves off (CPENABLE 0, no FP context switch), and Dis
# `real' is a double: every double operation is a call into libgcc's
# soft-float, which the toolchain only ships for the windowed ABI.  The
# same routines (libgcc/config/xtensa/ieee754-{df,sf}.S, hand-written
# Xtensa assembly with CALL0 support) are assembled here with
# -mabi=call0 into libsoftfp.a, one object per routine, so the linker
# takes only what the kernel calls.  MATH=1 adds the Limbo Math module
# (libinterp/math.c), fdlibm and dtoa (libmath): sqrt, pow, exp, sin,
# %g in print, strtod.  MATH=0 leaves the soft-float alone (the Dis
# real instructions still work) and drops Math and libmath.
MATH ?= 1
SOFTFP = negdf2 addsubdf3 muldf3 divdf3 cmpdf2 fixdfsi fixdfdi fixunsdfsi \
	fixunsdfdi floatsidf floatdidf truncdfsf2 extendsfdf2 negsf2 addsubsf3 \
	mulsf3 divsf3 cmpsf2 fixsfsi fixsfdi fixunssfsi fixunssfdi floatsisf \
	floatdisf umulsidi3
SOFTFP_OBJ = $(SOFTFP:%=softfp/%.o)
ifneq ($(MATH),0)
CFLAGS += -DMATH=1
LI += math
MATH_C = blas dtoa fdim gemm g_fmt gfltconv pow10
FDLIBM_C = e_acos e_acosh e_asin e_atan2 e_atanh e_cosh e_exp e_fmod e_hypot \
	e_j0 e_j1 e_jn e_lgamma_r e_log e_log10 e_pow e_rem_pio2 e_remainder \
	e_sinh e_sqrt k_cos k_rem_pio2 k_sin k_tan s_asinh s_atan s_cbrt s_ceil \
	s_copysign s_cos s_erf s_expm1 s_fabs s_finite s_floor s_ilogb s_log1p \
	s_nextafter s_rint s_scalbn s_sin s_tan s_tanh
MATH_OBJ = $(MATH_C:%=libmath/%.o) $(FDLIBM_C:%=libmath/fdlibm/%.o)
MATHLIB = libmath.a
# libmath brings its own strtod (dtoa.c, correctly rounded) and fdlibm's
# floor, ceil, sin, cos, sqrt, exp, log, pow (fdlibmw.c): libkern's
# shorter, less exact ones stay out so the names are not defined twice
LIBKERN_MATHEXCL = $(addprefix $(ROOT)/libkern/,strtod.c charstod.c floor.c sin.c sqrt.c exp.c log.c pow.c)
endif
LI_OBJ = $(LI:%=libinterp/%.o)

# libsec, libmp and libkeyring go in as archives: the linker takes only
# the objects the Keyring, Crypt and devssl code reaches (the test
# programs and decodepem, which needs the Plan 9 libc, are left out).
SEC_EXCL = decodepem egtest primetest rsatest hmactest md4test
SEC_SRC = $(filter-out $(SEC_EXCL:%=$(ROOT)/libsec/port/%.c),$(wildcard $(ROOT)/libsec/port/*.c))
MP_SRC = $(filter-out $(ROOT)/libmp/port/crttest.c,$(wildcard $(ROOT)/libmp/port/*.c))
KR_SRC = $(wildcard $(ROOT)/libkeyring/*.c)
SEC_OBJ = $(patsubst $(ROOT)/%.c,%.o,$(SEC_SRC))
MP_OBJ = $(patsubst $(ROOT)/%.c,%.o,$(MP_SRC))
KR_OBJ = $(patsubst $(ROOT)/%.c,%.o,$(KR_SRC))
# the archives and libkern call each other (libsec needs memset, malloc,
# print), so they are searched as one group
ifneq ($(KEYRING),0)
SECLIBS = libsec.a libmp.a libkeyring.a
endif
SECLINK = -Wl,--start-group $(SECLIBS) $(MATHLIB) libsoftfp.a $(LIBKERN_OBJ) -Wl,--end-group

PORT_OBJ = $(PORT:%=port/%.o)

# The IP stack (os/ip): devip (#I, bound on /net), IPv4/IPv6, TCP, UDP,
# ICMP, ARP and the ether/loopback media.  The protocol table is in the
# board's conf.c (ipprotoinit).
IP = devip ip ipv6 ipaux iproute arp netlog ptclbsum iprouter plan9 \
	nullmedium pktmedium loopbackmedium ethermedium netdevmedium \
	tcp udp ipifc icmp icmp6
IP_OBJ = $(IP:%=ip/%.o)
PORT_OBJ += $(IP_OBJ)

# QEMUETH=1: the open_eth card of Espressif's QEMU as #l0 (etheroe.c).
# QEMU only: the card does not exist on the silicon.
ifdef QEMUETH
CFLAGS += -DQEMUETH=$(QEMUETH)
ETHEROE = etheroe.o
endif
KERN_ARCH = 386 arm mips power sparc spim thumb
LIBKERN_EXCL = $(ROOT)/libkern/netmkaddr.c $(ROOT)/libkern/strtoll.c $(ROOT)/libkern/snprint.c \
  $(foreach a,$(KERN_ARCH),$(ROOT)/libkern/frexp-$(a).c $(ROOT)/libkern/nan-$(a).c $(ROOT)/libkern/vlrt-$(a).c \
    $(ROOT)/libkern/strchr-$(a).c) $(LIBKERN_MATHEXCL)
# frexp/ldexp/modf and NaN/Inf/isNaN/isInf: the ARM versions are plain C
# for a little-endian IEEE double, which is the Xtensa layout too
LIBKERN_SRC = $(filter-out $(LIBKERN_EXCL),$(wildcard $(ROOT)/libkern/*.c)) \
	$(ROOT)/libkern/frexp-arm.c $(ROOT)/libkern/nan-arm.c
LIBKERN_OBJ = $(patsubst $(ROOT)/libkern/%.c,libkern/%.o,$(LIBKERN_SRC))

all: kernel.elf

# --- teste sintetico de janela de registrador (round 69) ----------------
# wtest.c e' compilado na ABI WINDOWED de proposito: cada nivel vira um
# `entry` + `call8`, e com WINTEST=1 o kernel chama wtest(24) por cima do
# psram_romcall.  Sem os handlers de WindowOverflow/Underflow do trap.S o
# primeiro estouro das 8 janelas vira double exception.
WIN_OBJ = $(if $(WINTEST),wtest.o wintest.o,)
wtest.o: wtest.c
	$(CC) $(CFLAGS) -mabi=windowed -mno-longcalls -c $< -o $@

# SoC objects; the board Makefile lists its own in BOARDOBJ (board.o,
# conf.o, the root FS tables and its drivers).
SOCOBJ = boarddef.o jitmem.o devuart.o random.o devether.o $(ETHEROE) i2c.o klog.o beat.o health.o perf.o profile.o sleep.o psram.o flash.o flashwr.o ota.o ramfs.o l.o main.o uart.o clock.o intr.o stubs.o rootsel.o modtab.o $(if $(MEMTEST),memtest.o,) $(if $(DRAWTEST),drawtest.o,) $(if $(FAULTTEST),devfault.o,) trap.o trap_asm.o
AOBJ = $(BOARDOBJ) $(SOCOBJ) $(WIN_OBJ)

# iramhot.ld is INCLUDEd by linker.ld inside .iram.hot: the list of hot
# objects with IRAMHOT=1, a comment otherwise.
iramhot.ld: .imgconf
	@if [ "$(IRAMHOT)" != "0" ]; then cp $(SOC)/iramhot.in $@; else echo '/* IRAMHOT=0 */' > $@; fi

kernel.elf: $(AOBJ) $(WIFI_OBJ) $(WIFIOBJS) $(BLE_OBJ) $(BLEOBJS) $(BLE_LD) $(PORT_OBJ) $(DR_OBJ) $(ML_OBJ) $(TK_OBJ) $(LI_OBJ) $(SECLIBS) $(MATHLIB) libsoftfp.a $(LIBKERN_OBJ) $(SOC)/linker.ld iramhot.ld $(SOC)/iramhot.in $(ROM_LD) .imgconf | $(WIFI_EXTRACT) $(BLE_EXTRACT)
	$(CC) $(CFLAGS) $(CACHE_LD) -T $(SOC)/linker.ld $(if $(BLE_LD),-T $(BLE_LD)) $(if $(ROM_LD),-T $(ROM_LD)) -Wl,--gc-sections -Wl,-Map=kernel.map -nostdlib -o $@ \
		$(AOBJ) $(WIFI_OBJ) $(WIFIOBJS) $(BLE_OBJ) $(BLEOBJS) $(PORT_OBJ) $(DR_OBJ) $(ML_OBJ) $(TK_OBJ) $(LI_OBJ) \
		$(SECLINK) \

# --- WiFi: shim e objetos dos blobs ------------------------------------
wifi/%.o: $(SOC)/wifi/%.S
	@mkdir -p wifi
	$(CC) $(CFLAGS) -c $< -o $@

wifi/%.o: $(SOC)/wifi/%.c
	@mkdir -p wifi
	$(CC) $(CFLAGS) -c $< -o $@

# wifi/blocktest.o is WINDOWED on purpose (like wtest.o): wbt_run must get
# a real entry/retw so the switching happens in window 4 (0 -> 2 -> 4, the
# same depth as the ppTask inside _queue_recv).  -mabi=windowed after the
# call0 ABI in CFLAGS applies to this object only.
wifi/blocktest.o: $(SOC)/wifi/blocktest.c
	@mkdir -p wifi
	$(CC) $(CFLAGS) -mabi=windowed -c $< -o $@

$(SOC)/wifi/.extracted: $(SOC)/wifi/extract.py
	python3 $(SOC)/wifi/extract.py
	touch $@

# os objetos extraidos sao gerados pelo extract.py.  A receita vazia (`;')
# e' necessaria: sem ela o make procura uma regra implicita para cada .o,
# cai no `%.o: %.c' (o .c nao existe) e falha num checkout limpo, onde
# wifi/obj/ ainda nao existe.
$(WIFIOBJS): | $(WIFI_EXTRACT) ;

# --- BLE: controller shim and blob objects (docs/ble.md) ---------------
ble/%.o: $(SOC)/ble/%.S
	@mkdir -p ble
	$(CC) $(CFLAGS) -c $< -o $@

ble/%.o: $(SOC)/ble/%.c
	@mkdir -p ble
	$(CC) $(CFLAGS) -I$(SOC)/ble -c $< -o $@

$(SOC)/ble/.extracted: $(SOC)/ble/extract.py
	python3 $(SOC)/ble/extract.py
	touch $@

$(BLEOBJS): | $(BLE_EXTRACT) ;

ble-gen:
	python3 $(SOC)/ble/gen.py
	python3 $(SOC)/ble/gencfg.py
	python3 $(SOC)/ble/genrom.py
	python3 $(SOC)/ble/extract.py
	rm -f $(BLE_EXTRACT)

wifi-gen:
	python3 $(SOC)/wifi/gen.py
	python3 $(SOC)/wifi/gensyms.py
	python3 $(SOC)/wifi/genrom.py
	python3 $(SOC)/wifi/gen_reg.py
	python3 $(SOC)/wifi/gen_phyinit.py
	python3 $(SOC)/wifi/extract.py
	rm -f $(WIFI_EXTRACT)
	@touch $(SOC)/wifi/.generated

l.o: l.s
	$(CC) $(CFLAGS) -c $< -o $@

trap_asm.o: trap.S trap.h
	$(CC) $(CFLAGS) -c $< -o $@

trap.o: trap.c trap.h
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

# O seletor do root FS usa o numero de qids das duas imagens (o mkroot.py
# gera os .h junto com os .c); sem esta regra o make nao veria o .h mudar.
rootsel.o: rootsel.c rootfs-console.h rootfs-full.h
	$(CC) $(CFLAGS) -c $< -o $@

# INITMOD/FBDUMPMS/TRACE/TOUCHTEST/TOUCHDIAG entram no CFLAGS: guarda o valor usado no
# main.o para trocar de imagem sem precisar de `touch main.c`.
IMGCONF = $(BOARD)|$(INITMOD)|$(INITBINDI)|$(FBDUMPMS)|$(TOUCHTEST)|$(TOUCHDIAG)|$(EPDSPI)|$(EPDUS)|$(EPDQUIET)|$(EPDQUIETMAX)|$(EPDMAXWAIT)|$(EPDWIN)|$(EPDPARTIAL)|$(EPDDITHER)|$(EPDAREAPCT)|$(EPDSKIPFILL)|$(EPDNOSKIP)|$(EPDFAST)|$(CPU240FORCE)|$(BEAT)|$(LATEINIT)|$(IRQTEST)|$(CLOCKPREEMPT)|$(WINTEST)|$(BUTTONSTEST)|$(WIFI)|$(WIFIPHY)|$(WIFITRACE)|$(WIFIPROF)|$(WIFIKICK)|$(WIFIRST1)|$(WIFIINT)|$(WIFISAE)|$(BLE)|$(POWERMODE)|$(FLASHWRTEST)|$(DATARO)|$(BQTEST)|$(PROFILE)|$(TODTEST)|$(DISPROF)|$(DISPROFMS)|$(DISPAIR)|$(DISPROFNOEXIT)|$(IDLEGC)|$(HOTDEC)|$(BATGUARD)|$(BATLOW)|$(TOUCHWAKERETRY)|$(DRAMSTACK)|$(CACHEBIG)|$(IRAMHOT)|$(CCOUNTDELAY)|$(IDLEWAIT)|$(PERFDRAW)|$(QEMUETH)|$(KEYRING)|$(JITTEST)|$(FAULTTEST)|$(MEMTEST)|$(DRAWTEST)|$(JIT)|$(JITPROF)|$(MATH)
IMGSTAMP = .imgconf
# O `sleep 1; touch` e' de proposito: o make compara mtime com resolucao
# de 1 segundo e um `make image` rapido logo depois de outro cai no mesmo
# segundo -- o .imgconf "novo" ficava com o mesmo mtime dos objetos e o
# make reusava os .o com as flags antigas (aconteceu: uma imagem saiu com
# os traces do FONTDBG ligados).  Um segundo de pausa so' quando a
# configuracao muda.
$(IMGSTAMP): FORCE
	@echo '$(IMGCONF)' | cmp -s - $@ 2>/dev/null || { echo '$(IMGCONF)' > $@; sleep 1; touch $@; }
FORCE:
# Every object depends on the image configuration.  The build flags above
# become -D options, and the flags reach far beyond the files that were
# listed here by hand (the old TRACE and FONTDBG changed libdraw,
# libmemdraw, libmemlayer, libinterp and libtk; WIFI changes
# ../port/proc.o), and a
# missing entry produced an image mixing objects built with different
# flags.  Rebuilding everything when the configuration changes is slower,
# but the image is always built from one configuration.
ALLOBJ = $(AOBJ) $(WIFI_OBJ) $(BLE_OBJ) $(PORT_OBJ) $(DR_OBJ) $(ML_OBJ) $(TK_OBJ) $(LI_OBJ) $(LIBKERN_OBJ) $(SEC_OBJ) $(MP_OBJ) $(KR_OBJ) $(MATH_OBJ) fpcontrol.o fdlibmw.o $(SOFTFP_OBJ)
$(ALLOBJ) wtest.o wintest.o wifi/blocktest.o: $(IMGSTAMP)

# The git commit the kernel was built from goes into esp_app_desc_t's
# version ("inferno 52ef8c68"), which /dev/ota shows on its first line
# (neofetch reads it).  Only main.o depends on it, through its own stamp,
# so a new commit does not rebuild every object.  Outside a git tree the
# version stays "inferno-esp32s3".
KERNREV := $(shell git -c safe.directory='*' -C $(WS) rev-parse --short=8 HEAD 2>/dev/null)
ifneq ($(KERNREV),)
CFLAGS_MAIN = -DKERNREV=\"$(KERNREV)\"
endif
REVSTAMP = .kernrev
$(REVSTAMP): FORCE
	@echo '$(KERNREV)' | cmp -s - $@ 2>/dev/null || echo '$(KERNREV)' > $@
main.o: main.c $(REVSTAMP)
	$(CC) $(CFLAGS) $(CFLAGS_MAIN) -c $< -o $@

# Header dependencies (-MMD -MP in CFLAGS): a change to dat.h, fns.h,
# portdat.h, interp.h and the rest now rebuilds the objects that include it.
-include $(wildcard $(ALLOBJ:.o=.d) wtest.d wintest.d wifi/blocktest.d)

# Regenera as tabelas do devroot e a imagem do FS a partir dos diretorios:
#   make rootfs && make image [INITMOD=...]
#
# The rootfs partition size (rootfs0 in the board's partitions.csv, or the
# top-level one): mkroot fails when rootfs.img does not fit.  ROOTEXCLUDE
# (set by the board) lists paths of rootimg/ that it leaves out.
# ROOTDIR is another tree to build the image from: a copy of rootimg/ with
# more in it (scripts/mksoakimage.sh).  The kernel only mounts the image
# it was built with, so `make image' goes with it.
ROOTDIR ?= $(WS)/rootimg
ROOTPARTS = $(firstword $(wildcard partitions.csv) $(WS)/partitions.csv)
ROOTFSMAX = $(shell awk -F, '$$1 ~ /^rootfs0/ {gsub(/ /,"",$$5); print $$5}' $(ROOTPARTS))

# O FS completo (rootimg/) NAO vai mais no app: vira a imagem binaria
# rootfs.img, que o scripts/mkflash.sh grava na particao `rootfs' (offset
# e tamanho em ../../partitions.csv).  O kernel so' leva as TABELAS
# (nomes/qids/offsets) em .iromdata (DRAM) e le' os bytes da flash pela
# janela da MMU -- ver flash.c e rootsel.c.
#
# O FS de console (rootimg-console/) continua embutido na DRAM
# (.iromdata), como fallback.
rootfs:
	# The mount points under rootimg are empty directories, and git does
	# not track those: after a fresh clone `make rootfs' would build a root
	# FS with no /dev, /prog, /chan, /env, /mnt, /tmp or /data, the
	# boot binds would fail and the terminal would come up with no
	# /dev/draw.  Recreate them here, before mkroot.py walks the tree.
	mkdir -p $(WS)/rootimg/dev $(WS)/rootimg/prog $(WS)/rootimg/chan \
		$(WS)/rootimg/env $(WS)/rootimg/mnt $(WS)/rootimg/tmp \
		$(WS)/rootimg/data $(WS)/rootimg/net $(WS)/rootimg/n
	# mount points for authentication (docs/auth.md): factotum and keyfs
	# serve on /mnt/factotum and /mnt/keys, keys live under /usr and
	# /keydb (bound to /data or /tmp at run time), /n for mounts
	# (and /mnt/registry for ndb/registry, which ndb/mdns -r feeds: docs/mdns.md)
	# (/n/temp: pipefile binds its pipe there; /n/sd: the microSD card, module/sdcard.m)
	# (/n/ble: blefs, docs/ble.md)
	mkdir -p $(WS)/rootimg/mnt/factotum $(WS)/rootimg/mnt/keys $(WS)/rootimg/mnt/registry \
		$(WS)/rootimg/n/remote $(WS)/rootimg/n/client $(WS)/rootimg/n/temp $(WS)/rootimg/n/sd $(WS)/rootimg/n/ble $(WS)/rootimg/usr \
		$(WS)/rootimg/keydb $(WS)/rootimg/fd
	python3 $(WS)/hostbuild/mkroot.py $(WS)/rootimg-console \
		rootfs-console.c --prefix console --section .iromdata
	python3 $(WS)/hostbuild/mkroot.py $(ROOTDIR) \
		--prefix full --image rootfs.img --c rootfs-full.c \
		--max $(ROOTFSMAX) $(foreach e,$(ROOTEXCLUDE),--exclude $(e))

port/%.o: $(ROOT)/os/port/%.c
	@mkdir -p port
	$(CC) $(CFLAGS) -c $< -o $@

ip/%.o: $(ROOT)/os/ip/%.c
	@mkdir -p ip
	$(CC) $(CFLAGS) -c $< -o $@

libdraw/%.o: $(ROOT)/libdraw/%.c
	@mkdir -p libdraw
	$(CC) $(CFLAGS) -c $< -o $@

libtk/%.o: $(ROOT)/libtk/%.c
	@mkdir -p libtk
	$(CC) $(CFLAGS) -c $< -o $@

libmemlayer/%.o: $(ROOT)/libmemlayer/%.c
	@mkdir -p libmemlayer
	$(CC) $(CFLAGS) -c $< -o $@

libmemdraw/%.o: $(ROOT)/libmemdraw/%.c
	@mkdir -p libmemdraw
	$(CC) $(CFLAGS) -c $< -o $@

libinterp/%.o: $(ROOT)/libinterp/%.c
	@mkdir -p libinterp
	$(CC) $(CFLAGS) -I$(ROOT)/libinterp -c $< -o $@

# SMALLPRIMES1K: smallprimetest.c keeps 1000 primes for the trial division
# before Miller-Rabin instead of 10000 (36 KB less .rodata in DRAM).
libsec/port/%.o: $(ROOT)/libsec/port/%.c
	@mkdir -p libsec/port
	$(CC) $(CFLAGS) -DSMALLPRIMES1K -I$(ROOT)/libmp/port -c $< -o $@

libmp/port/%.o: $(ROOT)/libmp/port/%.c
	@mkdir -p libmp/port
	$(CC) $(CFLAGS) -I$(ROOT)/libmp/port -c $< -o $@

libkeyring/%.o: $(ROOT)/libkeyring/%.c
	@mkdir -p libkeyring
	$(CC) $(CFLAGS) -c $< -o $@

libsec.a: $(SEC_OBJ)
	rm -f $@ && $(AR) rcs $@ $^
libmp.a: $(MP_OBJ)
	rm -f $@ && $(AR) rcs $@ $^
libkeyring.a: $(KR_OBJ)
	rm -f $@ && $(AR) rcs $@ $^

libkern/%.o: $(ROOT)/libkern/%.c
	@mkdir -p libkern
	$(CC) $(CFLAGS) -c $< -o $@

# libgcc's soft-float routines, one object per L_<name> (see SOFTFP)
softfp/%.o: $(SOC)/softfp/lib1funcs.S $(SOC)/softfp/ieee754-df.S $(SOC)/softfp/ieee754-sf.S $(SOC)/softfp/xtensa-config-builtin.h
	@mkdir -p softfp
	$(CC) $(CFLAGS) -I$(SOC)/softfp -DL_$* -c $< -o $@
libsoftfp.a: $(SOFTFP_OBJ)
	rm -f $@ && $(AR) rcs $@ $^

# fdlibm and dtoa read the halves of a double through int pointers: no
# strict aliasing for them (nor for math.c, which does the same)
libmath/%.o: $(ROOT)/libmath/%.c
	@mkdir -p libmath
	$(CC) $(CFLAGS) -fno-strict-aliasing -c $< -o $@
libmath/fdlibm/%.o: $(ROOT)/libmath/fdlibm/%.c
	@mkdir -p libmath/fdlibm
	$(CC) $(CFLAGS) -fno-strict-aliasing -I$(ROOT)/libmath/fdlibm -c $< -o $@
libmath.a: $(MATH_OBJ) fpcontrol.o fdlibmw.o
	rm -f $@ && $(AR) rcs $@ $^
libinterp/math.o: $(ROOT)/libinterp/math.c
	@mkdir -p libinterp
	$(CC) $(CFLAGS) -fno-strict-aliasing -I$(ROOT)/libinterp -c $< -o $@

image: kernel.bin

# O ckimage.py confere a imagem contra as regras do bootloader da IDF e
# compara com a secao .irom do ELF (entry, load, bytes).  Se ele falhar, a
# imagem nao deve ser gravada.
kernel.bin: kernel.elf $(IMGSTAMP)
	$(ESPTOOL) --chip esp32s3 elf2image --flash_mode dio --flash_size $(FLASHSIZE) -o $@ $<
	@$(PYTHON) $(WS)/scripts/ckimage.py $@ $< || { rm -f $@; echo "kernel.bin removed"; exit 1; }

clean:
	rm -f $(IMGSTAMP) $(REVSTAMP) $(WIFI_EXTRACT) $(AOBJ) iramhot.ld wtest.o wintest.o $(PORT_OBJ) kernel.elf kernel.bin kernel.map rootfs.img
	rm -f *.d port/*.d wifi/*.d $(WIFI_OBJ) libsec.a libmp.a libkeyring.a libmath.a libsoftfp.a fpcontrol.o fdlibmw.o
	rm -rf port
	rm -rf libkern libdraw libmemdraw libmemlayer libtk libinterp libsec libmp libkeyring libmath softfp

.PHONY: all image clean rootfs wifi-gen
