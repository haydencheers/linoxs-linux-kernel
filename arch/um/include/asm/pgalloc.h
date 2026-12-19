/* SPDX-License-Identifier: GPL-2.0 */
/* 
 * Copyright (C) 2000, 2001, 2002 Jeff Dike (jdike@karaya.com)
 * Copyright 2003 PathScale, Inc.
 * Derived from include/asm-i386/pgalloc.h and include/asm-i386/pgtable.h
 */

#ifndef __UM_PGALLOC_H
#define __UM_PGALLOC_H

#include <linux/mm.h>

#include <asm-generic/pgalloc.h>

#define pmd_populate_kernel(mm, pmd, pte) \
	set_pmd(pmd, __pmd(_PAGE_TABLE + (unsigned long) __pa(pte)))

/*
 * A page table can be freed and replaced while the region stays mapped
 * (CONFIG_PT_RECLAIM), by another thread's fault, before the old one's
 * entries left the hardware's tables. "Needs sync" on the empty pmd is what
 * says so; pass it on to every entry of the new table, or nobody would know
 * that they still have to go.
 */
static inline void um_inherit_needsync(pmd_t *pmd, struct page *pte)
{
	unsigned long *e = page_address(pte);
	int i;

	if (!pmd_needsync(READ_ONCE(*pmd)))
		return;
	for (i = 0; i < PTRS_PER_PTE; i++)
		e[i] = _PAGE_NEEDSYNC;
	smp_wmb();	/* the entries before the table is reachable */
}

#define pmd_populate(mm, pmd, pte) 				\
	um_inherit_needsync(pmd, pte),				\
	set_pmd(pmd, __pmd(_PAGE_TABLE +			\
		((unsigned long long)page_to_pfn(pte) <<	\
			(unsigned long long) PAGE_SHIFT)))

/*
 * Allocate and free page tables.
 */
extern pgd_t *pgd_alloc(struct mm_struct *);

/*
 * Page tables are freed by RCU, because other CPUs may be walking them
 * without a lock. When the last user of an address space is gone nobody is:
 * the rmap no longer leads here (free_pgtables unlinks the vmas first) and no
 * CPU runs it or copies from it. Freeing them at once then matters: with
 * 16 KiB pages a process has some 100 KiB of tables, and several CPUs end
 * processes much faster than grace periods pass.
 */
#define um_free_table(tlb, pt)						\
do {									\
	if (IS_ENABLED(CONFIG_UML_HOST_LINOXS) && (tlb)->fullmm &&	\
	    atomic_read(&(tlb)->mm->mm_users) == 0)			\
		pagetable_dtor_free(pt);				\
	else								\
		tlb_remove_ptdesc((tlb), (pt));				\
} while (0)

#define __pte_free_tlb(tlb, pte, address)	\
	um_free_table((tlb), page_ptdesc(pte))

#if CONFIG_PGTABLE_LEVELS > 2

#define __pmd_free_tlb(tlb, pmd, address)	\
	um_free_table((tlb), virt_to_ptdesc(pmd))

#if CONFIG_PGTABLE_LEVELS > 3

#define __pud_free_tlb(tlb, pud, address)	\
	um_free_table((tlb), virt_to_ptdesc(pud))

#endif
#endif

#endif

