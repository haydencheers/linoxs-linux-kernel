/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What lib/vdso/gettimeofday.c needs, for ARCH=um SUBARCH=arm64 under the
 * linoxs host. After arch/arm64/include/asm/vdso/gettimeofday.h, Copyright
 * (C) 2018 ARM Limited, without the alternatives and EL1 headers.
 *
 * The counter is CNTVCT_EL0. The host keeps it equal to the value the
 * kernel's clocksource reads (os_counter), so both sides compute the same
 * time from the same data page.
 */
#ifndef __UM_ARM64_VDSO_GETTIMEOFDAY_H
#define __UM_ARM64_VDSO_GETTIMEOFDAY_H

#ifndef __ASSEMBLER__

#include <vdso/clocksource.h>

#include <asm/barrier.h>
#include <asm/unistd.h>

#define VDSO_HAS_CLOCK_GETRES		1

static __always_inline long vdso_syscall2(long _nr, long _a0, long _a1)
{
	register long a1 asm("x1") = _a1;
	register long a0 asm("x0") = _a0;
	register long nr asm("x8") = _nr;

	asm volatile("svc #0" : "+r" (a0) : "r" (a1), "r" (nr) : "memory");

	return a0;
}

static __always_inline
int gettimeofday_fallback(struct __kernel_old_timeval *tv, struct timezone *tz)
{
	return vdso_syscall2(__NR_gettimeofday, (long)tv, (long)tz);
}

static __always_inline
long clock_gettime_fallback(clockid_t clkid, struct __kernel_timespec *ts)
{
	return vdso_syscall2(__NR_clock_gettime, clkid, (long)ts);
}

static __always_inline
int clock_getres_fallback(clockid_t clkid, struct __kernel_timespec *ts)
{
	return vdso_syscall2(__NR_clock_getres, clkid, (long)ts);
}

static __always_inline u64 __arch_get_hw_counter(s32 clock_mode,
						 const struct vdso_time_data *vd)
{
	u64 cnt, tmp;

	/* Raced with an update; the caller will notice and retry. */
	if (clock_mode == VDSO_CLOCKMODE_NONE)
		return 0;

	/*
	 * The ISB keeps the read from being speculated ahead of earlier
	 * instructions; the load that depends on the result keeps later
	 * loads (the sequence count) behind it, as in
	 * arch_counter_enforce_ordering().
	 */
	asm volatile("isb\n"
		     "	mrs	%0, cntvct_el0\n"
		     "	eor	%1, %0, %0\n"
		     "	add	%1, sp, %1\n"
		     "	ldr	xzr, [%1]"
		     : "=r" (cnt), "=&r" (tmp) : : "memory");

	return cnt;
}

#endif /* !__ASSEMBLER__ */

#endif /* __UM_ARM64_VDSO_GETTIMEOFDAY_H */
