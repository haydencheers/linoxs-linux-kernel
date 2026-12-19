/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __UM_IRQFLAGS_H
#define __UM_IRQFLAGS_H

int um_get_signals(void);
int um_set_signals(int enable);
void block_signals(void);
void unblock_signals(void);

#ifdef CONFIG_UML_HOST_LINOXS
/*
 * "Interrupts off" is a word per CPU that the host's signal handlers look at.
 * The kernel changes it many times per system call, so it does so itself and
 * calls the host only when an interrupt came meanwhile.
 */
#include <linux/compiler.h>
#include <linoxs/cpu.h>

#define arch_local_save_flags arch_local_save_flags
static __always_inline unsigned long arch_local_save_flags(void)
{
	return READ_ONCE(linoxs_this()->irqs_on);
}

#define arch_local_irq_disable arch_local_irq_disable
static __always_inline void arch_local_irq_disable(void)
{
	WRITE_ONCE(linoxs_this()->irqs_on, 0);
	barrier();
}

#define arch_local_irq_enable arch_local_irq_enable
static __always_inline void arch_local_irq_enable(void)
{
	struct linoxs_cpu *c = linoxs_this();

	if (READ_ONCE(c->irqs_on))
		return;
	barrier();
	WRITE_ONCE(c->irqs_on, 1);
	barrier();
	/* From here on handlers run at once; what came before is pending. */
	if (unlikely(READ_ONCE(c->irqs_pending))) {
		WRITE_ONCE(c->irqs_on, 0);
		unblock_signals();
	}
}

#define arch_local_irq_restore arch_local_irq_restore
static __always_inline void arch_local_irq_restore(unsigned long flags)
{
	if (flags)
		arch_local_irq_enable();
	else
		arch_local_irq_disable();
}
#else
#define arch_local_save_flags arch_local_save_flags
static inline unsigned long arch_local_save_flags(void)
{
	return um_get_signals();
}

#define arch_local_irq_restore arch_local_irq_restore
static inline void arch_local_irq_restore(unsigned long flags)
{
	um_set_signals(flags);
}

#define arch_local_irq_enable arch_local_irq_enable
static inline void arch_local_irq_enable(void)
{
	unblock_signals();
}

#define arch_local_irq_disable arch_local_irq_disable
static inline void arch_local_irq_disable(void)
{
	block_signals();
}
#endif

#define ARCH_IRQ_DISABLED	0

#include <asm-generic/irqflags.h>

#endif
