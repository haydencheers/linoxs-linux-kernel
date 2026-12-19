/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The little of arch/arm64/include/asm/assembler.h that the string routines
 * reused from arch/arm64/lib need. The rest of it is for EL1.
 */
#ifndef __UM_ARM64_ASSEMBLER_H
#define __UM_ARM64_ASSEMBLER_H

#include <linux/export.h>

#define EXPORT_SYMBOL_NOKASAN(name)	EXPORT_SYMBOL(name)

#ifdef CONFIG_CPU_BIG_ENDIAN
#define CPU_BE(code...) code
#define CPU_LE(code...)
#else
#define CPU_BE(code...)
#define CPU_LE(code...) code
#endif

#endif /* __UM_ARM64_ASSEMBLER_H */
