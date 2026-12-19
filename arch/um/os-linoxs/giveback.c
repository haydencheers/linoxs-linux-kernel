// SPDX-License-Identifier: GPL-2.0
/*
 * Give free memory back to the Mac.
 *
 * Linux's free page reporting hands us blocks that have been free for about
 * two seconds; the host tells macOS that it may take them (MADV_FREE_REUSABLE).
 * They stop counting as ours at once, and macOS takes the pages themselves
 * when it needs some. Before one is used again the host must say so.
 *
 * Page reporting has no call for "used again": other hypervisors notice by
 * the page fault. So we remember what was given, per chunk, and look at
 * every allocation (arch_alloc_page, from post_alloc_hook): one bit to test.
 * Linux's PageReported flag cannot tell us, it goes when blocks merge.
 *
 * The file cache is not free memory, but the Mac has most of those files in
 * its own cache too. So Linux lets go of the pages that are clean and not
 * mapped when macOS is short of memory, and when the machine has done next
 * to nothing for a while (idle_seconds, 0 for never). To read them again
 * costs a copy from the Mac.
 */
#include <linux/bitmap.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel_stat.h>
#include <linux/log2.h>
#include <linux/memblock.h>
#include <linux/moduleparam.h>
#include <linux/vmstat.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <os.h>
#include <linux/mm.h>
#include <linux/page_reporting.h>
#include <linux/scatterlist.h>
#include <linux/sizes.h>
#include <linoxs/os_linoxs.h>

#define CHUNK		SZ_1M
#define CHUNK_ORDER	(ilog2(CHUNK) - PAGE_SHIFT)
#define CHUNK_PAGES	(1UL << CHUNK_ORDER)

/* A bit for each chunk of physical memory: macOS may take it. */
static unsigned long *given;
/* For changes of a bit together with the host's view of the chunk. */
static DEFINE_SPINLOCK(given_lock);

static void *chunk_address(unsigned long c)
{
	return __va(pfn_to_phys(c << CHUNK_ORDER));
}

void linoxs_take_back(struct page *page, unsigned int order)
{
	unsigned long c = page_to_pfn(page) >> CHUNK_ORDER;
	unsigned long end = (page_to_pfn(page) + (1UL << order) - 1) >> CHUNK_ORDER;
	unsigned long *map = READ_ONCE(given), flags;

	if (!map)
		return;
	for (; c <= end; c++) {
		/* Clear only after the host has it: a page of the same chunk
		 * for another CPU must wait here too. Pairs with the release. */
		if (likely(!test_bit_acquire(c, map)))
			continue;
		spin_lock_irqsave(&given_lock, flags);
		if (test_bit(c, map)) {
			os_memory_take(chunk_address(c), CHUNK);
			clear_bit_unlock(c, map);
		}
		spin_unlock_irqrestore(&given_lock, flags);
	}
}

/* The blocks are off the free lists, so nobody allocates them meanwhile. */
static int give(struct page_reporting_dev_info *dev, struct scatterlist *sgl,
		unsigned int nents)
{
	struct scatterlist *sg;
	unsigned int i;

	for_each_sg(sgl, sg, nents, i) {
		unsigned long c = page_to_pfn(sg_page(sg)) >> CHUNK_ORDER;
		unsigned long end = c + (sg->length >> (CHUNK_ORDER + PAGE_SHIFT));

		for (; c < end; c++) {
			unsigned long flags;

			if (test_bit(c, given))
				continue;	/* it merged with others */
			spin_lock_irqsave(&given_lock, flags);
			if (!os_memory_give(chunk_address(c), CHUNK))
				set_bit(c, given);
			spin_unlock_irqrestore(&given_lock, flags);
		}
	}
	return 0;
}

static struct page_reporting_dev_info giveback = {
	.report = give,
	.order = CHUNK_ORDER,
};

/* ---- the file cache ---- */

#define LOOK_SECONDS	5
/* Idle: less than 1% of one CPU in use. */
#define BUSY_NS		(LOOK_SECONDS * (NSEC_PER_SEC / 100))
/* Not worth it for less than this. */
#define CACHE_MIN	(SZ_32M / PAGE_SIZE)

static unsigned int idle_seconds = 60;
module_param(idle_seconds, uint, 0644);

static int pressure_fd = -1;

static unsigned long cache_pages(void)
{
	long n = global_node_page_state(NR_FILE_PAGES) -
		 global_node_page_state(NR_SHMEM) -
		 global_node_page_state(NR_FILE_MAPPED) -
		 global_node_page_state(NR_FILE_DIRTY);

	return max(n, 0L);
}

static u64 busy_ns(void)
{
	u64 ns = 0;
	int cpu;

	for_each_possible_cpu(cpu) {
		u64 *t = kcpustat_cpu(cpu).cpustat;

		ns += t[CPUTIME_USER] + t[CPUTIME_NICE] + t[CPUTIME_SYSTEM] +
		      t[CPUTIME_IRQ] + t[CPUTIME_SOFTIRQ];
	}
	return ns;
}

static void pressure_work(struct work_struct *w)
{
	drop_pagecache();
}
static DECLARE_WORK(pressure, pressure_work);

static irqreturn_t pressure_irq(int irq, void *unused)
{
	char buf[16];

	while (os_read_file(pressure_fd, buf, sizeof(buf)) > 0)
		;
	queue_work(system_unbound_wq, &pressure);
	return IRQ_HANDLED;
}

static void idle_work(struct work_struct *w)
{
	static unsigned int idle_for;
	static u64 last;
	u64 now = busy_ns();

	idle_for = now - last < BUSY_NS ? idle_for + LOOK_SECONDS : 0;
	last = now;
	if (idle_seconds && idle_for >= idle_seconds && cache_pages() > CACHE_MIN) {
		drop_pagecache();
		idle_for = 0;
	}
	queue_delayed_work(system_unbound_wq, to_delayed_work(w), LOOK_SECONDS * HZ);
}
static DECLARE_DELAYED_WORK(idle, idle_work);

static int __init giveback_init(void)
{
	unsigned long chunks = DIV_ROUND_UP(PHYS_PFN(memblock_end_of_DRAM()), CHUNK_PAGES);

	WRITE_ONCE(given, bitmap_zalloc(chunks, GFP_KERNEL));
	if (!given)
		return -ENOMEM;
	pressure_fd = os_memory_pressure_fd();
	if (pressure_fd >= 0 &&
	    um_request_irq(UM_IRQ_ALLOC, pressure_fd, IRQ_READ, pressure_irq, 0,
			   "memory-pressure", &pressure) < 0)
		pr_warn("linoxs: the Mac cannot tell us when it is short of memory\n");
	queue_delayed_work(system_unbound_wq, &idle, LOOK_SECONDS * HZ);
	return page_reporting_register(&giveback);
}
late_initcall(giveback_init);
