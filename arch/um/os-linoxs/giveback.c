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
 */
#include <linux/bitmap.h>
#include <linux/init.h>
#include <linux/log2.h>
#include <linux/memblock.h>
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

static int __init giveback_init(void)
{
	unsigned long chunks = DIV_ROUND_UP(PHYS_PFN(memblock_end_of_DRAM()), CHUNK_PAGES);

	WRITE_ONCE(given, bitmap_zalloc(chunks, GFP_KERNEL));
	if (!given)
		return -ENOMEM;
	return page_reporting_register(&giveback);
}
late_initcall(giveback_init);
