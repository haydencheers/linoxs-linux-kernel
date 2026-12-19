// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2000 - 2007 Jeff Dike (jdike@{addtoit,linux.intel}.com)
 */

#include <linux/init.h>
#include <linux/notifier.h>
#include <linux/oom.h>
#include <linux/ratelimit.h>
#include <linux/rcupdate.h>
#include <linux/sizes.h>
#include <linux/swap.h>
#include <linux/cacheflush.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched/signal.h>

#include <asm/tlbflush.h>
#include <asm/mmu_context.h>
#include <as-layout.h>
#include <mem_user.h>
#include <os.h>
#include <skas.h>
#include <kern_util.h>
#ifdef CONFIG_UML_HOST_LINOXS
#include <linoxs/os_linoxs.h>
#endif

struct vm_ops {
	struct mm_id *mm_idp;
	bool user;

	int (*mmap)(struct mm_id *mm_idp,
		    unsigned long virt, unsigned long len, int prot,
		    int phys_fd, unsigned long long offset);
	int (*unmap)(struct mm_id *mm_idp,
		     unsigned long virt, unsigned long len);
};

static int kern_map(struct mm_id *mm_idp,
		    unsigned long virt, unsigned long len, int prot,
		    int phys_fd, unsigned long long offset)
{
	/*
	 * UML's kernel mappings are all executable, but only execmem
	 * (modules, JITs, probes) runs code there. macOS keeps 544 bytes for
	 * good for every executable mapping of shared memory, and each kernel
	 * stack takes four.
	 */
	int exec = IS_ENABLED(CONFIG_EXECMEM) ? prot & UM_PROT_EXEC : 0;

	return os_map_memory((void *)virt, phys_fd, offset, len,
			     prot & UM_PROT_READ, prot & UM_PROT_WRITE,
			     exec);
}

static int kern_unmap(struct mm_id *mm_idp,
		      unsigned long virt, unsigned long len)
{
	return os_unmap_memory((void *)virt, len);
}

void report_enomem(void)
{
	printk(KERN_ERR "UML ran out of memory on the host side! "
			"This can happen due to a memory limitation or "
			"vm.max_map_count has been reached.\n");
}

/* Code in this page was written since it was last mapped executable? Then
 * make instruction fetch see it, as arch/arm64's __sync_icache_dcache. */
static void sync_icache(unsigned long phys)
{
#ifdef CONFIG_UML_HOST_LINOXS
	struct folio *folio;

	if (!pfn_valid(PFN_DOWN(phys)))
		return;
	folio = page_folio(pfn_to_page(PFN_DOWN(phys)));
	if (!test_bit(PG_dcache_clean, &folio->flags.f)) {
		os_icache_sync(folio_address(folio), folio_size(folio));
		set_bit(PG_dcache_clean, &folio->flags.f);
	}
#endif
}

#ifdef CONFIG_UML_HOST_LINOXS
void flush_icache_user_page(struct vm_area_struct *vma, struct page *page,
			    unsigned long addr, int len)
{
	os_icache_sync(page_address(page) + offset_in_page(addr), len);
}
EXPORT_SYMBOL_GPL(flush_icache_user_page);
#endif

static inline int update_pte_range(pmd_t *pmd, unsigned long addr,
				   unsigned long end,
				   struct vm_ops *ops)
{
	pte_t *ptep, pte;
	int ret = 0;

	ptep = pte_offset_kernel(pmd, addr);
	do {
		pte = READ_ONCE(*ptep);
		if (!pte_needsync(pte))
			continue;

		if (pte_present(pte)) {
			__u64 offset;
			unsigned long phys = pte_val(pte) & PAGE_MASK;
			int fd = phys_mapping(phys, &offset);
			int r, w, x, prot;

			r = pte_read(pte);
			w = pte_write(pte);
			x = pte_exec(pte);
			if (!pte_young(pte)) {
				r = 0;
				w = 0;
			} else if (!pte_dirty(pte))
				w = 0;

			prot = (r ? UM_PROT_READ : 0) |
			       (w ? UM_PROT_WRITE : 0) |
			       (x ? UM_PROT_EXEC : 0);

			if (x && ops->user)
				sync_icache(phys);
			ret = ops->mmap(ops->mm_idp, addr, PAGE_SIZE,
					prot, fd, offset);
		} else
			ret = ops->unmap(ops->mm_idp, addr, PAGE_SIZE);

		um_entry_synced(ptep, pte_val(pte));
	} while (ptep++, addr += PAGE_SIZE, ((addr < end) && !ret));
	return ret;
}

static inline int update_pmd_range(pud_t *pud, unsigned long addr,
				   unsigned long end,
				   struct vm_ops *ops)
{
	pmd_t *pmd;
	unsigned long next;
	int ret = 0;

	pmd = pmd_offset(pud, addr);
	do {
		next = pmd_addr_end(addr, end);
		pmd_t pmdv = READ_ONCE(*pmd);
		if (!pmd_present(pmdv)) {
			if (pmd_needsync(pmdv)) {
				ret = ops->unmap(ops->mm_idp, addr,
						 next - addr);
				um_entry_synced(pmd, pmd_val(pmdv));
			}
		}
		else ret = update_pte_range(pmd, addr, next, ops);
	} while (pmd++, addr = next, ((addr < end) && !ret));
	return ret;
}

static inline int update_pud_range(p4d_t *p4d, unsigned long addr,
				   unsigned long end,
				   struct vm_ops *ops)
{
	pud_t *pud;
	unsigned long next;
	int ret = 0;

	pud = pud_offset(p4d, addr);
	do {
		next = pud_addr_end(addr, end);
		pud_t pudv = READ_ONCE(*pud);
		if (!pud_present(pudv)) {
			if (pud_needsync(pudv)) {
				ret = ops->unmap(ops->mm_idp, addr,
						 next - addr);
				um_entry_synced(pud, pud_val(pudv));
			}
		}
		else ret = update_pmd_range(pud, addr, next, ops);
	} while (pud++, addr = next, ((addr < end) && !ret));
	return ret;
}

static inline int update_p4d_range(pgd_t *pgd, unsigned long addr,
				   unsigned long end,
				   struct vm_ops *ops)
{
	p4d_t *p4d;
	unsigned long next;
	int ret = 0;

	p4d = p4d_offset(pgd, addr);
	do {
		next = p4d_addr_end(addr, end);
		p4d_t p4dv = READ_ONCE(*p4d);
		if (!p4d_present(p4dv)) {
			if (p4d_needsync(p4dv)) {
				ret = ops->unmap(ops->mm_idp, addr,
						 next - addr);
				um_entry_synced(p4d, p4d_val(p4dv));
			}
		} else
			ret = update_pud_range(p4d, addr, next, ops);
	} while (p4d++, addr = next, ((addr < end) && !ret));
	return ret;
}

#ifdef CONFIG_UML_HOST_LINOXS
/*
 * Several CPUs (linoxs decision 0009). A CPU is "in user space" for an mm
 * from before it syncs until it is back from the VM, and "accessing" it while
 * the kernel copies to or from a page it looked up in the mm's page table.
 */
struct um_cpu_mm um_cpu_mm[NR_CPUS];

static bool mm_running_elsewhere(struct mm_struct *mm)
{
	int cpu, me = raw_smp_processor_id();

	for_each_online_cpu(cpu)
		if (cpu != me && READ_ONCE(um_cpu_mm[cpu].user_mm) == mm)
			return true;
	return false;
}

/*
 * After the page table changed and the range was marked: on return no other
 * CPU uses what was there before. Often called with page_table_lock held.
 */
void um_tlb_shootdown(struct mm_struct *mm)
{
	int cpu, me;

	/* Nobody else can be using our own mm: sync on the way to user space */
	if (mm == current->mm && atomic_read(&mm->mm_users) == 1)
		return;

	preempt_disable();
	me = raw_smp_processor_id();

	/* Pairs with the barriers in um_enter_user_mm, um_user_access_begin:
	 * either they see the change, or we see them. */
	smp_mb();
	if (mm_running_elsewhere(mm))
		um_tlb_sync(mm);
	for_each_online_cpu(cpu)
		if (cpu != me)
			while (smp_load_acquire(&um_cpu_mm[cpu].access_mm) == mm)
				cpu_relax();
	preempt_enable();
}
EXPORT_SYMBOL(um_tlb_shootdown);
#endif

/*
 * Bring the process's real page tables (or the kernel's mappings) up to date
 * with the marked range.
 *
 * Does not take page_table_lock, as um_tlb_shootdown may hold it. Instead:
 * sync_tlb_lock keeps syncs of one mm apart; an entry that changes under us
 * stays marked, and whoever changed it marks the range and syncs after us;
 * page tables are freed by RCU, which the irq-off section holds off.
 */
int um_tlb_sync(struct mm_struct *mm)
{
	pgd_t *pgd;
	struct vm_ops ops;
	unsigned long addr, next;
	int ret = 0;

	/*
	 * Without the lock: every return to user space comes here. The range
	 * is cleared last, so zero means that earlier changes are done, on
	 * every CPU.
	 */
	if (smp_load_acquire(&mm->context.sync_tlb_range_to) == 0)
		return 0;

	guard(spinlock_irqsave)(&mm->context.sync_tlb_lock);

	if (mm->context.sync_tlb_range_to == 0)
		return 0;

	ops.mm_idp = &mm->context.id;
	ops.user = mm != &init_mm;
	if (mm == &init_mm) {
		ops.mmap = kern_map;
		ops.unmap = kern_unmap;
	} else {
		ops.mmap = map;
		ops.unmap = unmap;
	}

	addr = mm->context.sync_tlb_range_from;
	pgd = pgd_offset(mm, addr);
	do {
		next = pgd_addr_end(addr, mm->context.sync_tlb_range_to);
		pgd_t pgdv = READ_ONCE(*pgd);
		if (!pgd_present(pgdv)) {
			if (pgd_needsync(pgdv)) {
				ret = ops.unmap(ops.mm_idp, addr,
						next - addr);
				um_entry_synced(pgd, pgd_val(pgdv));
			}
		} else
			ret = update_p4d_range(pgd, addr, next, &ops);
	} while (pgd++, addr = next,
		 ((addr < mm->context.sync_tlb_range_to) && !ret));

	if (ret == -ENOMEM)
		report_enomem();

#ifdef CONFIG_UML_HOST_LINOXS
	if (mm != &init_mm) {
		smp_mb();
		os_vm_flush(mm->context.id.pid, mm_running_elsewhere(mm));
	}
#endif

	mm->context.sync_tlb_range_from = 0;
	smp_store_release(&mm->context.sync_tlb_range_to, 0);

	return ret;
}

void flush_tlb_all(void)
{
	/*
	 * Don't bother flushing if this address space is about to be
	 * destroyed.
	 */
	if (!current->mm || atomic_read(&current->mm->mm_users) == 0)
		return;

	flush_tlb_mm(current->mm);
}

void flush_tlb_mm(struct mm_struct *mm)
{
	struct vm_area_struct *vma;
	VMA_ITERATOR(vmi, mm, 0);

	for_each_vma(vmi, vma)
		um_tlb_mark_sync(mm, vma->vm_start, vma->vm_end);
	um_tlb_shootdown(mm);
}

#ifdef CONFIG_UML_HOST_LINOXS
/*
 * Freed page tables wait for an RCU grace period, and a page table is 16 KiB
 * here. A grace period needs every CPU, and a CPU is a thread that macOS may
 * have put aside for a while, so a program that maps and unmaps quickly can
 * have much of a small machine's memory waiting. Collect that before the
 * kernel decides that it is out of memory and kills something.
 */
static int um_oom_collect(struct notifier_block *nb, unsigned long unused,
			  void *freed)
{
	static struct ratelimit_state again =
		RATELIMIT_STATE_INIT_FLAGS(again, 5 * HZ, 50,
					   RATELIMIT_MSG_ON_RELEASE);
	unsigned long before = nr_free_pages(), after;

	rcu_barrier();
	after = nr_free_pages();
	/* Less than this is others' coming and going: no reason to go on. */
	if (after > before + SZ_1M / PAGE_SIZE)
		*(unsigned long *)freed += after - before;
	/*
	 * Or it came back just before we looked. Not without end: a request
	 * for several pages in a row can fail with plenty free.
	 */
	else if (after > totalreserve_pages + SZ_2M / PAGE_SIZE &&
		 __ratelimit(&again))
		*(unsigned long *)freed += 1;
	return NOTIFY_OK;
}

static struct notifier_block um_oom_nb = { .notifier_call = um_oom_collect };

static int __init um_oom_init(void)
{
	return register_oom_notifier(&um_oom_nb);
}
device_initcall(um_oom_init);
#endif
