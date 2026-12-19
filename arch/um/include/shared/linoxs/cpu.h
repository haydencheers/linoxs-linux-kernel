/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __LINOXS_CPU_H
#define __LINOXS_CPU_H

#include <linoxs/hostabi.h>

extern unsigned long linoxs_cpu_tsd_offset;

/*
 * The calling CPU's words shared with the host. Volatile: the answer changes
 * when the calling task moves to another CPU, so do not keep it across
 * anything that can schedule.
 */
static inline __attribute__((always_inline)) struct linoxs_cpu *linoxs_this(void)
{
	struct linoxs_cpu *c;

	__asm__ __volatile__("mrs %0, tpidrro_el0\n"
			     "and %0, %0, #~7\n"
			     "ldr %0, [%0, %1]"
			     : "=&r" (c) : "r" (linoxs_cpu_tsd_offset));
	return c;
}

#endif
