# RV32 kernel build, included by the machine's Makefile (os/<machine>),
# where make runs and where everything it generates stays.
#
#   make rootfs     root FS tables and rootfs.img
#   make            kernel.elf
#
# The machine sets MACH_OBJ (its own objects) and MACH_CFLAGS (HEAPLO and
# HEAPHI, the bounds of its RAM, see include/interp.h), and may set ARCH, ROOTFSMAX,
# ROOTEXCLUDE, LDSCRIPT, MACHPORT (more files of os/port) and MACHDIR (more
# headers).  MACHSHARED adds to SHARED.  Toolchain: Espressif's riscv32-esp-elf (comes with
# ESP-IDF), or any riscv32 GCC with an rv32imac/ilp32 libgcc, through
# RISCV=/path/bin/prefix-.

ROOT      := $(abspath ../..)
WS        := $(abspath $(ROOT)/..)
OS        := $(ROOT)/os
SOC       := $(OS)/riscv
S3        := $(OS)/esp32s3
IDF_TOOLS ?= $(if $(IDF_TOOLS_PATH),$(IDF_TOOLS_PATH),$(WS)/.espressif)
RISCV     ?= $(firstword $(wildcard $(IDF_TOOLS)/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin) $(patsubst %/,%,$(dir $(shell command -v riscv32-esp-elf-gcc))))/riscv32-esp-elf-
CC         = $(RISCV)gcc
AR         = $(RISCV)ar

# The FPU stays off (no FP context switch): Dis reals are doubles, which
# it does not do anyway.
ARCH ?= -march=rv32imac_zicsr_zifencei -mabi=ilp32

INCLUDES = -nostdinc -I$(ROOT)/include -I$(ROOT)/Inferno/riscv/include \
	   -I. $(MACHDIR:%=-I%) -I$(SOC) -I$(OS)/port -I$(ROOT)/libinterp

CFLAGS = -DNDEBUG $(ARCH) -mcmodel=medany -Os -g -ffunction-sections -fdata-sections -ffreestanding \
	 -std=gnu89 -fplan9-extensions -fcommon -w -MMD -MP -D'USED(...)=((void)0)' -D'SET(...)=((void)0)' \
	 -DKEYRING=1 -DMATH=1 $(MACH_CFLAGS) $(INCLUDES)
ifdef INITMOD
CFLAGS += -DINITMOD=\"$(INITMOD)\"
endif
KERNREV := $(shell git -c safe.directory='*' -C $(WS) rev-parse --short=8 HEAD 2>/dev/null)

PORT = alloc xalloc allocb chan dev devXXX devcons devdup devenv devindir devpipe devroot \
	latin1 print qio parse pgrp proc qlock taslock sysfile dis exception inferno dynld \
	devprog devsrv discall alarm devmnt exportfs nocache netif netaux dial devssl \
	$(MACHPORT)
IP = devip ip ipv6 ipaux iproute arp netlog ptclbsum iprouter plan9 \
	nullmedium pktmedium loopbackmedium ethermedium netdevmedium \
	tcp udp ipifc icmp icmp6
LI = runt conv string heap gc link load readmod raise sign stack xec alt dec geom draw tk \
	keyring ipint crypt qmat math

# Portable files that live in the ESP32-S3 port.  Their #include "mem.h"
# looks first beside the source, so they are compiled through a link in
# shared/, where only this machine's headers can be found.
SHARED = ramfs klog rootsel modtab fpcontrol fdlibmw $(MACHSHARED)
SHARED_OBJ = $(SHARED:%=shared/%.o)
ARCH_OBJ = l.o trap.o clock.o console.o main.o stubs.o random.o flash.o nojit.o

# one object per source, in a directory with the name of the library
srcs = $(filter-out $(2:%=$(ROOT)/$(1)/%.c),$(wildcard $(ROOT)/$(1)/*.c))
objs = $(patsubst $(ROOT)/%.c,%.o,$(call srcs,$(1),$(2)))

# libmath has the better strtod, floor, sin, ...; the ARM frexp and NaN are
# plain C for a little-endian IEEE double
KERN_ARCH = 386 arm mips power sparc spim thumb
KERN_EXCL = netmkaddr strtoll snprint strtod charstod floor sin sqrt exp log pow \
	$(foreach a,$(KERN_ARCH),frexp-$(a) nan-$(a) vlrt-$(a) strchr-$(a))
MATH_C = blas dtoa fdim gemm g_fmt gfltconv pow10
FDLIBM_C = e_acos e_acosh e_asin e_atan2 e_atanh e_cosh e_exp e_fmod e_hypot \
	e_j0 e_j1 e_jn e_lgamma_r e_log e_log10 e_pow e_rem_pio2 e_remainder \
	e_sinh e_sqrt k_cos k_rem_pio2 k_sin k_tan s_asinh s_atan s_cbrt s_ceil \
	s_copysign s_cos s_erf s_expm1 s_fabs s_finite s_floor s_ilogb s_log1p \
	s_nextafter s_rint s_scalbn s_sin s_tan s_tanh

KERN_OBJ = $(MACH_OBJ) $(ARCH_OBJ) $(filter-out shared/fpcontrol.o shared/fdlibmw.o,$(SHARED_OBJ)) \
	$(PORT:%=os/port/%.o) $(IP:%=os/ip/%.o) $(LI:%=libinterp/%.o)
LIB_OBJ = $(call objs,libtk) $(call objs,libmemlayer,lalloc-x11) \
	$(call objs,libdraw,test freesubfont subfontcache subfontname) \
	$(call objs,libmemdraw,drawtest iprint) \
	$(call objs,libsec/port,decodepem egtest primetest rsatest hmactest md4test) \
	$(call objs,libmp/port,crttest) $(call objs,libkeyring) \
	$(call objs,libkern,$(KERN_EXCL)) libkern/frexp-arm.o libkern/nan-arm.o \
	$(MATH_C:%=libmath/%.o) $(FDLIBM_C:%=libmath/fdlibm/%.o) shared/fpcontrol.o shared/fdlibmw.o
ALLOBJ = $(KERN_OBJ) $(LIB_OBJ)

LDSCRIPT ?= linker.ld
all: kernel.elf

kernel.elf: $(KERN_OBJ) libs.a $(LDSCRIPT)
	$(CC) $(ARCH) -nostdlib -static -T $(LDSCRIPT) -Wl,--gc-sections -Wl,-Map=kernel.map -o $@ \
		$(KERN_OBJ) libs.a -lgcc

libs.a: $(LIB_OBJ)
	rm -f $@ && $(AR) rcs $@ $^

# a change of flags or toolchain rebuilds everything
CONF = $(CC) $(CFLAGS)
.imgconf: FORCE
	@printf '%s\n' '$(subst ','\'',$(CONF))' | cmp -s - $@ || printf '%s\n' '$(subst ','\'',$(CONF))' > $@
.kernrev: FORCE
	@echo '$(KERNREV)' | cmp -s - $@ || echo '$(KERNREV)' > $@
FORCE:
$(ALLOBJ): .imgconf
main.o: .kernrev
main.o: CFLAGS += $(if $(KERNREV),-DKERNREV=\"$(KERNREV)\")
shared/rootsel.o: rootfs-console.h rootfs-full.h

libsec/%.o libmp/%.o: CFLAGS += -DSMALLPRIMES1K -I$(ROOT)/libmp/port
# they read the halves of a double through int pointers
libmath/%.o libinterp/math.o: CFLAGS += -fno-strict-aliasing -I$(ROOT)/libmath/fdlibm

shared/%.c: $(S3)/%.c
	@mkdir -p shared
	ln -sf $< $@
.PRECIOUS: shared/%.c
errstr.h etherif.h: %: $(S3)/%
	ln -sf $< $@
os/port/proc.o: errstr.h
shared/devether.o modem.o: etherif.h

$(SHARED_OBJ): %.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@
# the machine's own source first, then the architecture's
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@
%.o: $(SOC)/%.c
	$(CC) $(CFLAGS) -c $< -o $@
%.o: $(SOC)/%.S
	$(CC) $(CFLAGS) -c $< -o $@
# (a plain %.o rule would not match a target with a directory)
$(filter os/% lib%,$(ALLOBJ)): %.o: $(ROOT)/%.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

-include $(wildcard $(ALLOBJ:.o=.d))

# The mount points are empty directories, which git does not keep.
MOUNTS = dev prog chan env tmp data net fd usr keydb mnt/factotum mnt/keys mnt/registry \
	n/remote n/client n/temp n/sd n/ble
ROOTFSMAX ?= 0x1000000
rootfs:
	mkdir -p $(MOUNTS:%=$(WS)/rootimg/%)
	python3 $(WS)/hostbuild/mkroot.py $(WS)/rootimg-console \
		rootfs-console.c --prefix console --section .iromdata
	python3 $(WS)/hostbuild/mkroot.py $(WS)/rootimg \
		--prefix full --image rootfs.img --c rootfs-full.c \
		--max $(ROOTFSMAX) $(foreach e,$(ROOTEXCLUDE),--exclude $(e))
# generated, not in git: built on first use
rootfs-console.c rootfs-console.h rootfs-full.c rootfs-full.h:
	$(MAKE) rootfs
rootfs-console.h rootfs-full.c rootfs-full.h: | rootfs-console.c

clean:
	rm -rf os shared lib libs.a libinterp libtk libmemlayer libdraw libmemdraw \
		libsec libmp libkeyring libkern libmath
	rm -f *.o *.d .imgconf .kernrev .modemuart errstr.h etherif.h kernel.elf kernel.map kernel.bin partitions.bin flash.bin rootfs.img \
		rootfs-console.[ch] rootfs-full.[ch]

.PHONY: all rootfs clean FORCE
