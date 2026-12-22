// SPDX-License-Identifier: GPL-2.0
/*
 * /dev/linoxs-share: where in this machine's memory a program's pages are.
 *
 * All of the machine's memory is one file on the Mac (physmem), which a
 * program there can map too (decision 0013: the windows of `linoxs gui`
 * read the pictures that Linux programs draw). SHARE_PAGES pins the pages of
 * a range of the caller's memory and gives each one's place in that file, as
 * a page number. They stay pinned until the file descriptor is closed.
 *
 * Memory of the window (physmem.c: a GPU's, by a dma-buf) has its place in
 * the same file but no struct pages, so nothing pins it: the caller has to
 * keep the dma-buf open for as long as the numbers are used.
 */
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <as-layout.h>
#include <linoxs/share.h>

#define MAX_PAGES	(SZ_1G >> PAGE_SHIFT)	/* of one descriptor */

struct pins {
	struct mutex lock;
	unsigned long n, room;
	struct page **pages;
};

static int share_open(struct inode *inode, struct file *file)
{
	struct pins *p = kzalloc(sizeof(*p), GFP_KERNEL);

	if (!p)
		return -ENOMEM;
	mutex_init(&p->lock);
	file->private_data = p;		/* misc_open put the device there */
	return 0;
}

static int share_release(struct inode *inode, struct file *file)
{
	struct pins *p = file->private_data;

	unpin_user_pages(p->pages, p->n);
	kvfree(p->pages);
	kfree(p);
	return 0;
}

/* The places of N pages of the window, mapped by a driver at ADDR */
static long share_window(unsigned long addr, unsigned long n, u32 __user *to)
{
	unsigned long first = physmem_size >> PAGE_SHIFT;
	unsigned long end = first + (um_window_size >> PAGE_SHIFT);

	for (unsigned long i = 0; i < n; i++, addr += PAGE_SIZE) {
		struct follow_pfnmap_args a = { .address = addr };
		unsigned long pfn = 0;
		int err;

		mmap_read_lock(current->mm);
		a.vma = vma_lookup(current->mm, addr);
		err = a.vma && (a.vma->vm_flags & (VM_IO | VM_PFNMAP)) ?
			follow_pfnmap_start(&a) : -EFAULT;
		if (!err) {
			pfn = a.pfn;
			follow_pfnmap_end(&a);
		}
		mmap_read_unlock(current->mm);
		if (err || pfn < first || pfn >= end || put_user((u32)pfn, to + i))
			return -EFAULT;
		cond_resched();
	}
	return 0;
}

static long share_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct pins *p = file->private_data;
	struct linoxs_share s;
	struct page **more;
	u32 __user *to;
	unsigned long first;
	long err = 0;

	if (cmd != LINOXS_SHARE_PAGES)
		return -ENOTTY;
	if (copy_from_user(&s, (void __user *)arg, sizeof(s)))
		return -EFAULT;
	if (!s.npages || offset_in_page(s.addr) || s.npages > MAX_PAGES)
		return -EINVAL;
	to = u64_to_user_ptr(s.pages);

	mutex_lock(&p->lock);
	if (p->n + s.npages > MAX_PAGES) {
		err = -ENOMEM;
		goto out;
	}
	if (p->n + s.npages > p->room) {
		more = kvmalloc_array(p->n + s.npages, sizeof(*more), GFP_KERNEL);
		if (!more) {
			err = -ENOMEM;
			goto out;
		}
		if (p->n)
			memcpy(more, p->pages, p->n * sizeof(*more));
		kvfree(p->pages);
		p->pages = more;
		p->room = p->n + s.npages;
	}
	first = p->n;
	while (p->n - first < s.npages) {
		unsigned long done = p->n - first;
		int got = pin_user_pages_fast(s.addr + done * PAGE_SIZE, s.npages - done,
					      FOLL_LONGTERM, p->pages + p->n);
		if (got == -EFAULT && !done) {
			err = share_window(s.addr, s.npages, to);
			goto out;
		}
		if (got <= 0) {
			err = got ? got : -EFAULT;
			goto out;	/* what we have goes with the descriptor */
		}
		for (int i = 0; i < got; i++)
			if (put_user((u32)page_to_pfn(p->pages[p->n + i]), to + done + i))
				err = -EFAULT;
		p->n += got;
		if (err)
			goto out;
		cond_resched();
	}
out:
	mutex_unlock(&p->lock);
	return err;
}

static const struct file_operations share_fops = {
	.owner = THIS_MODULE,
	.open = share_open,
	.release = share_release,
	.unlocked_ioctl = share_ioctl,
	.llseek = noop_llseek,
};

/* For every user: a place in memory is no secret within the machine, and
 * only its owner on the Mac can read that file. */
static struct miscdevice share_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "linoxs-share",
	.fops = &share_fops,
	.mode = 0666,
};

static int __init share_init(void)
{
	return misc_register(&share_dev);
}
device_initcall(share_init);
