/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2002 - 2007 Jeff Dike (jdike@{addtoit,linux.intel}.com)
 */

#ifndef __UM_TLBFLUSH_H
#define __UM_TLBFLUSH_H

#include <linux/mm.h>

/*
 * In UML, we need to sync the TLB over by using mmap/munmap syscalls from
 * the process handling the MM (which can be the kernel itself).
 *
 * To track updates, we can hook into set_ptes and flush_tlb_*. With set_ptes
 * we catch all PTE transitions where memory that was unusable becomes usable.
 * While with flush_tlb_* we can track any memory that becomes unusable and
 * even if a higher layer of the page table was modified.
 *
 * So, we simply track updates using both methods and mark the memory area to
 * be synced later on. The only special case is that flush_tlb_kern_* needs to
 * be executed immediately as there is no good synchronization point in that
 * case. In contrast, in the set_ptes case we can wait for the next kernel
 * segfault before we do the synchornization.
 *
 *  - flush_tlb_all() flushes all processes TLBs
 *  - flush_tlb_mm(mm) flushes the specified mm context TLB's
 *  - flush_tlb_page(vma, vmaddr) flushes one page
 *  - flush_tlb_range(vma, start, end) flushes a range of pages
 *  - flush_tlb_kernel_range(start, end) flushes a range of kernel pages
 */

#ifdef CONFIG_MMU

extern int um_tlb_sync(struct mm_struct *mm);

#ifdef CONFIG_UML_HOST_LINOXS
struct um_cpu_mm {
	struct mm_struct *user_mm;	/* running programs of this mm */
	struct mm_struct *access_mm;	/* the kernel copies from or to it */
} ____cacheline_aligned_in_smp;
extern struct um_cpu_mm um_cpu_mm[NR_CPUS];
extern void um_tlb_shootdown(struct mm_struct *mm);

/* From before um_tlb_sync until the vCPU is back; does not sleep between. */
static inline void um_enter_user_mm(struct mm_struct *mm)
{
	WRITE_ONCE(um_cpu_mm[raw_smp_processor_id()].user_mm, mm);
	smp_mb();	/* pairs with um_tlb_shootdown */
}

static inline void um_leave_user_mm(void)
{
	smp_store_release(&um_cpu_mm[raw_smp_processor_id()].user_mm, NULL);
}

/*
 * Around a page table lookup and the use of the page found: the page stays
 * mapped and allocated until um_user_access_end. No sleeping between. An
 * interrupt may nest one inside another, hence the saved value.
 */
static inline struct mm_struct *um_user_access_begin(struct mm_struct *mm)
{
	struct um_cpu_mm *c;
	struct mm_struct *old;

	preempt_disable();
	c = &um_cpu_mm[raw_smp_processor_id()];
	old = c->access_mm;
	WRITE_ONCE(c->access_mm, mm);
	smp_mb();	/* pairs with um_tlb_shootdown */
	return old;
}

static inline void um_user_access_end(struct mm_struct *old)
{
	smp_store_release(&um_cpu_mm[raw_smp_processor_id()].access_mm, old);
	preempt_enable();
}
#else
static inline void um_tlb_shootdown(struct mm_struct *mm) { }
static inline struct mm_struct *um_user_access_begin(struct mm_struct *mm)
{
	preempt_disable();
	return NULL;
}
static inline void um_user_access_end(struct mm_struct *old)
{
	preempt_enable();
}
#endif

extern void flush_tlb_all(void);
extern void flush_tlb_mm(struct mm_struct *mm);

static inline void flush_tlb_page(struct vm_area_struct *vma,
				  unsigned long address)
{
	um_tlb_mark_sync(vma->vm_mm, address, address + PAGE_SIZE);
	um_tlb_shootdown(vma->vm_mm);
}

static inline void flush_tlb_range(struct vm_area_struct *vma,
				   unsigned long start, unsigned long end)
{
	um_tlb_mark_sync(vma->vm_mm, start, end);
	um_tlb_shootdown(vma->vm_mm);
}

static inline void flush_tlb_kernel_range(unsigned long start,
					  unsigned long end)
{
	um_tlb_mark_sync(&init_mm, start, end);

	/* Kernel needs to be synced immediately */
	um_tlb_sync(&init_mm);
}

#else /* !CONFIG_MMU */

/*
 * With NOMMU the kernel and userspace share a single host address space,
 * so there is nothing to synchronise and all TLB flushes are no-ops.
 */
static inline int um_tlb_sync(struct mm_struct *mm) { return 0; }
static inline void flush_tlb_all(void) { }
static inline void flush_tlb_mm(struct mm_struct *mm) { }
static inline void flush_tlb_page(struct vm_area_struct *vma,
				  unsigned long address) { }
static inline void flush_tlb_range(struct vm_area_struct *vma,
				   unsigned long start, unsigned long end) { }
static inline void flush_tlb_kernel_range(unsigned long start,
					  unsigned long end) { }

#endif /* CONFIG_MMU */

#endif
