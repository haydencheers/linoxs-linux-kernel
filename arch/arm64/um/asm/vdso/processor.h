/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __UM_ARM64_VDSO_PROCESSOR_H
#define __UM_ARM64_VDSO_PROCESSOR_H

#ifndef __ASSEMBLER__

#ifdef BUILD_VDSO
static inline void cpu_relax(void)
{
	asm volatile("yield" ::: "memory");
}
#else
/* UML's own cpu_relax() */
#include <asm/processor.h>
#endif

#endif /* !__ASSEMBLER__ */

#endif /* __UM_ARM64_VDSO_PROCESSOR_H */
