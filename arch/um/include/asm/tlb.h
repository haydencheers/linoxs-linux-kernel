/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __UM_TLB_H
#define __UM_TLB_H

#include <linux/mm.h>

#include <asm/tlbflush.h>
#include <asm/cacheflush.h>
#ifdef CONFIG_UML_HOST_LINOXS
/*
 * When page tables were freed, sync at once: another thread may build new
 * ones for the same addresses, and then nothing would say that the old
 * entries still have to go. (At exit the whole address space goes.)
 */
struct mmu_gather;
static void tlb_flush(struct mmu_gather *tlb);
#define tlb_flush tlb_flush
#endif

#include <asm-generic/tlb.h>

#ifdef CONFIG_UML_HOST_LINOXS
static inline void tlb_flush(struct mmu_gather *tlb)
{
	if (tlb->fullmm || tlb->need_flush_all) {
		if (atomic_read(&tlb->mm->mm_users))
			flush_tlb_mm(tlb->mm);
	} else if (tlb->end) {
		struct vm_area_struct vma = {
			.vm_mm = tlb->mm,
		};

		flush_tlb_range(&vma, tlb->start, tlb->end);
		if (tlb->freed_tables)
			um_tlb_sync(tlb->mm);
	}
}
#endif

#endif
