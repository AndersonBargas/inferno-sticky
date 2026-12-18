/*
 * The Xtensa HAL names libgcc's lib1funcs.S expects, from the compiler's
 * own __XCHAL_* builtins (the toolchain describes the ESP32-S3 core).
 *
 * The single-precision FPU is turned off here on purpose: the kernel
 * never enables the coprocessor (CPENABLE is 0 and there is no lazy
 * FP context switch), so __divsf3, __sqrtf and friends must use the
 * integer code paths, like every other routine in this archive.
 */
#ifndef XTENSA_CONFIG_BUILTIN_H
#define XTENSA_CONFIG_BUILTIN_H

#define XCHAL_HAVE_BE		__XCHAL_HAVE_BE
#define XCHAL_HAVE_ABS		__XCHAL_HAVE_ABS
#define XCHAL_HAVE_ADDX		__XCHAL_HAVE_ADDX
#define XCHAL_HAVE_L32R		__XCHAL_HAVE_L32R
#define XCHAL_HAVE_MAC16	__XCHAL_HAVE_MAC16
#define XCHAL_HAVE_MUL16	__XCHAL_HAVE_MUL16
#define XCHAL_HAVE_MUL32	__XCHAL_HAVE_MUL32
#define XCHAL_HAVE_MUL32_HIGH	__XCHAL_HAVE_MUL32_HIGH
#define XCHAL_HAVE_DIV32	__XCHAL_HAVE_DIV32
#define XCHAL_HAVE_NSA		__XCHAL_HAVE_NSA
#define XCHAL_HAVE_LOOPS	__XCHAL_HAVE_LOOPS
#define XCHAL_HAVE_WINDOWED	__XCHAL_HAVE_WINDOWED

#define XCHAL_HAVE_FP		0
#define XCHAL_HAVE_FP_DIV	0
#define XCHAL_HAVE_FP_RECIP	0
#define XCHAL_HAVE_FP_SQRT	0
#define XCHAL_HAVE_FP_RSQRT	0
#define XCHAL_HAVE_DFP		0
#define XCHAL_HAVE_DFP_DIV	0
#define XCHAL_HAVE_DFP_RECIP	0
#define XCHAL_HAVE_DFP_SQRT	0
#define XCHAL_HAVE_DFP_RSQRT	0

#endif
