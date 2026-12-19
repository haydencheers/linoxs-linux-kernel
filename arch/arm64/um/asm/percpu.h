/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Per-CPU operations for UML on arm64. The generic ones turn interrupts off
 * and on around each update. One atomic instruction does as well: interrupts
 * are signals on the CPU's own thread, and a task does not change CPU in the
 * middle (preemption off, as arch/arm64/include/asm/percpu.h, on which this is
 * based: Copyright (C) 2013 ARM Ltd.).
 *
 * Only under the linoxs host: it runs on Apple silicon, all of which has the
 * LSE atomics.
 */
#ifndef __UM_ARM64_PERCPU_H
#define __UM_ARM64_PERCPU_H

#if defined(CONFIG_UML_HOST_LINOXS) && defined(CONFIG_SMP)

#include <linux/preempt.h>
#include <asm/cmpxchg.h>
#include <linoxs/cpu.h>

#define __my_cpu_offset (linoxs_this()->pcpu_offset)

#define __UM_PCPU_OP(w, sfx, sz, name, insn)				\
static __always_inline void						\
__um_pcpu_##name##_##sz(void *ptr, unsigned long val)			\
{									\
	asm volatile(".arch_extension lse\n"				\
		     insn #sfx " %" #w "[v], %[p]"			\
		     : [p] "+Q" (*(u##sz *)ptr) : [v] "r" ((u##sz)val)); \
}
#define __UM_PCPU_OPS(name, insn)					\
	__UM_PCPU_OP(w, b, 8, name, insn)				\
	__UM_PCPU_OP(w, h, 16, name, insn)				\
	__UM_PCPU_OP(w, , 32, name, insn)				\
	__UM_PCPU_OP(x, , 64, name, insn)

#define __UM_PCPU_ADD_RETURN(w, sfx, sz)				\
static __always_inline u##sz						\
__um_pcpu_add_return_##sz(void *ptr, unsigned long val)			\
{									\
	u##sz old;							\
									\
	asm volatile(".arch_extension lse\n"				\
		     "ldadd" #sfx " %" #w "[v], %" #w "[o], %[p]"	\
		     : [p] "+Q" (*(u##sz *)ptr), [o] "=r" (old)		\
		     : [v] "r" ((u##sz)val));				\
	return old + (u##sz)val;					\
}

__UM_PCPU_OPS(add, "stadd")
__UM_PCPU_OPS(andnot, "stclr")
__UM_PCPU_OPS(or, "stset")
__UM_PCPU_ADD_RETURN(w, b, 8)
__UM_PCPU_ADD_RETURN(w, h, 16)
__UM_PCPU_ADD_RETURN(w, , 32)
__UM_PCPU_ADD_RETURN(x, , 64)

#define __um_pcpu_do(name, sz, pcp, val)				\
({									\
	preempt_disable_notrace();					\
	__um_pcpu_##name##_##sz(raw_cpu_ptr(&(pcp)), (unsigned long)(val)); \
	preempt_enable_notrace();					\
})

#define __um_pcpu_do_return(sz, pcp, val)				\
({									\
	typeof(pcp) __r;						\
	preempt_disable_notrace();					\
	__r = (typeof(pcp))__um_pcpu_add_return_##sz(raw_cpu_ptr(&(pcp)), \
						     (unsigned long)(val)); \
	preempt_enable_notrace();					\
	__r;								\
})

#define __um_pcpu_protect(op, pcp, ...)					\
({									\
	preempt_disable_notrace();					\
	typeof(pcp) __r = (typeof(pcp))op(raw_cpu_ptr(&(pcp)), ##__VA_ARGS__); \
	preempt_enable_notrace();					\
	__r;								\
})

#define __um_pcpu_write(pcp, val)					\
({									\
	preempt_disable_notrace();					\
	WRITE_ONCE(*raw_cpu_ptr(&(pcp)), (val));			\
	preempt_enable_notrace();					\
})

#define this_cpu_write_1(pcp, val)	__um_pcpu_write(pcp, val)
#define this_cpu_write_2(pcp, val)	__um_pcpu_write(pcp, val)
#define this_cpu_write_4(pcp, val)	__um_pcpu_write(pcp, val)
#define this_cpu_write_8(pcp, val)	__um_pcpu_write(pcp, val)

#define this_cpu_add_1(pcp, val)	__um_pcpu_do(add, 8, pcp, val)
#define this_cpu_add_2(pcp, val)	__um_pcpu_do(add, 16, pcp, val)
#define this_cpu_add_4(pcp, val)	__um_pcpu_do(add, 32, pcp, val)
#define this_cpu_add_8(pcp, val)	__um_pcpu_do(add, 64, pcp, val)

#define this_cpu_and_1(pcp, val)	__um_pcpu_do(andnot, 8, pcp, ~(val))
#define this_cpu_and_2(pcp, val)	__um_pcpu_do(andnot, 16, pcp, ~(val))
#define this_cpu_and_4(pcp, val)	__um_pcpu_do(andnot, 32, pcp, ~(val))
#define this_cpu_and_8(pcp, val)	__um_pcpu_do(andnot, 64, pcp, ~(val))

#define this_cpu_or_1(pcp, val)		__um_pcpu_do(or, 8, pcp, val)
#define this_cpu_or_2(pcp, val)		__um_pcpu_do(or, 16, pcp, val)
#define this_cpu_or_4(pcp, val)		__um_pcpu_do(or, 32, pcp, val)
#define this_cpu_or_8(pcp, val)		__um_pcpu_do(or, 64, pcp, val)

#define this_cpu_add_return_1(pcp, val)	__um_pcpu_do_return(8, pcp, val)
#define this_cpu_add_return_2(pcp, val)	__um_pcpu_do_return(16, pcp, val)
#define this_cpu_add_return_4(pcp, val)	__um_pcpu_do_return(32, pcp, val)
#define this_cpu_add_return_8(pcp, val)	__um_pcpu_do_return(64, pcp, val)

#define this_cpu_xchg_1(pcp, val)	__um_pcpu_protect(xchg_relaxed, pcp, val)
#define this_cpu_xchg_2(pcp, val)	__um_pcpu_protect(xchg_relaxed, pcp, val)
#define this_cpu_xchg_4(pcp, val)	__um_pcpu_protect(xchg_relaxed, pcp, val)
#define this_cpu_xchg_8(pcp, val)	__um_pcpu_protect(xchg_relaxed, pcp, val)

#define this_cpu_cmpxchg_1(pcp, o, n)	__um_pcpu_protect(cmpxchg_relaxed, pcp, o, n)
#define this_cpu_cmpxchg_2(pcp, o, n)	__um_pcpu_protect(cmpxchg_relaxed, pcp, o, n)
#define this_cpu_cmpxchg_4(pcp, o, n)	__um_pcpu_protect(cmpxchg_relaxed, pcp, o, n)
#define this_cpu_cmpxchg_8(pcp, o, n)	__um_pcpu_protect(cmpxchg_relaxed, pcp, o, n)

#endif

#include <asm-generic/percpu.h>

#endif
