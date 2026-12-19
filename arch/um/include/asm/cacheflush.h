#ifndef __UM_ASM_CACHEFLUSH_H
#define __UM_ASM_CACHEFLUSH_H

#include <asm/tlbflush.h>
#define flush_cache_vmap flush_tlb_kernel_range
#define flush_cache_vunmap flush_tlb_kernel_range

#ifdef CONFIG_UML_HOST_LINOXS
/*
 * Instruction cache: a page is synced when it is first mapped executable
 * after the kernel wrote to it (um_tlb_sync), as on arch/arm64.
 */
#include <linux/page-flags.h>
#define PG_dcache_clean PG_arch_1

static inline void flush_dcache_folio(struct folio *folio)
{
	if (test_bit(PG_dcache_clean, &folio->flags.f))
		clear_bit(PG_dcache_clean, &folio->flags.f);
}
#define flush_dcache_folio flush_dcache_folio

static inline void flush_dcache_page(struct page *page)
{
	flush_dcache_folio(page_folio(page));
}
#define ARCH_IMPLEMENTS_FLUSH_DCACHE_PAGE 1

/* ptrace and uprobes writing code into a running program */
struct vm_area_struct;
extern void flush_icache_user_page(struct vm_area_struct *vma,
				   struct page *page, unsigned long addr,
				   int len);
#define flush_icache_user_page flush_icache_user_page
#endif

#include <asm-generic/cacheflush.h>
#endif /* __UM_ASM_CACHEFLUSH_H */
