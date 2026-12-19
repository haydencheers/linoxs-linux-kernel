// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2002 - 2007 Jeff Dike (jdike@{addtoit,linux.intel}.com)
 */

#include <linux/err.h>
#include <linux/highmem.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <asm/current.h>
#include <asm/page.h>
#include <asm/tlbflush.h>
#include <kern_util.h>
#include <asm/futex.h>
#include <os.h>

pte_t *virt_to_pte(struct mm_struct *mm, unsigned long addr)
{
	pgd_t *pgd;
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;

	if (mm == NULL)
		return NULL;

	pgd = pgd_offset(mm, addr);
	if (!pgd_present(*pgd))
		return NULL;

	p4d = p4d_offset(pgd, addr);
	if (!p4d_present(*p4d))
		return NULL;

	pud = pud_offset(p4d, addr);
	if (!pud_present(*pud))
		return NULL;

	pmd = pmd_offset(pud, addr);
	if (!pmd_present(*pmd))
		return NULL;

	return pte_offset_kernel(pmd, addr);
}

/* The page at virt if the access is allowed as things are, else NULL. Only
 * between um_user_access_begin and um_user_access_end. */
static struct page *user_page(struct mm_struct *mm, unsigned long virt,
			      int is_write)
{
	pte_t *ptep = virt_to_pte(mm, virt), pte;

	if (!ptep)
		return NULL;
	pte = READ_ONCE(*ptep);
	if (!pte_present(pte) || !pte_read(pte) ||
	    (is_write && !(pte_write(pte) && pte_dirty(pte))))
		return NULL;
	return pte_page(pte);
}

/*
 * Find the page behind a user address and keep it there: on success the
 * caller is in a um_user_access section (see asm/tlbflush.h) and must end it
 * with um_user_access_end(*old). Another CPU may change the page table at any
 * time, so the entry is read once, inside the section.
 *
 * For a write the entry must be dirty as well as writable: otherwise the
 * kernel would believe the page unchanged and could drop what we write
 * (MADV_FREE leaves such entries).
 */
static struct page *map_user_page(unsigned long virt, int is_write,
				  struct mm_struct **old)
{
	struct mm_struct *mm = current->mm;
	struct page *page;
	int dummy_code;

	if (!mm)
		return NULL;
	for (;;) {
		*old = um_user_access_begin(mm);
		page = user_page(mm, virt, is_write);
		if (page)
			return page;
		um_user_access_end(*old);

		if (handle_page_fault(virt, 0, is_write, 1, &dummy_code))
			return NULL;
	}
}

/*
 * One section (um_user_access_begin) for up to this many pages. Its barrier
 * waits for all earlier stores, which after a page of copying takes longer
 * than finding the next page. Other CPUs that unmap something of this mm
 * wait for the end of the section, so it must not get long.
 */
#define PAGES_PER_SECTION	16

static long buffer_op(unsigned long addr, int len, int is_write,
		      int (*op)(unsigned long, int, void *), void *arg)
{
	struct mm_struct *mm = current->mm, *old;
	long remain = len;
	int dummy_code;

	if (!mm)
		return remain;

	while (remain > 0) {
		struct page *page = NULL;
		int i;

		old = um_user_access_begin(mm);
		for (i = 0; i < PAGES_PER_SECTION && remain > 0; i++) {
			unsigned long size = min(PAGE_SIZE - offset_in_page(addr),
						 (unsigned long) remain);
			void *p;
			int n;

			page = user_page(mm, addr, is_write);
			if (!page)
				break;
#ifdef CONFIG_64BIT
			pagefault_disable();
			p = page_address(page);
#else
			p = kmap_atomic(page);
#endif
			n = (*op)((unsigned long) p + offset_in_page(addr),
				  size, arg);
#ifdef CONFIG_64BIT
			pagefault_enable();
#else
			kunmap_atomic(p);
#endif
			if (n) {
				um_user_access_end(old);
				return n < 0 ? remain : 0;
			}
			addr += size;
			remain -= size;
		}
		um_user_access_end(old);

		if (!page && handle_page_fault(addr, 0, is_write, 1, &dummy_code))
			return remain;
	}
	return 0;
}

static int copy_chunk_from_user(unsigned long from, int len, void *arg)
{
	unsigned long *to_ptr = arg, to = *to_ptr;

	memcpy((void *) to, (void *) from, len);
	*to_ptr += len;
	return 0;
}

unsigned long raw_copy_from_user(void *to, const void __user *from, unsigned long n)
{
	return buffer_op((unsigned long) from, n, 0, copy_chunk_from_user, &to);
}
EXPORT_SYMBOL(raw_copy_from_user);

static int copy_chunk_to_user(unsigned long to, int len, void *arg)
{
	unsigned long *from_ptr = arg, from = *from_ptr;

	memcpy((void *) to, (void *) from, len);
	*from_ptr += len;
	return 0;
}

unsigned long raw_copy_to_user(void __user *to, const void *from, unsigned long n)
{
	return buffer_op((unsigned long) to, n, 1, copy_chunk_to_user, &from);
}
EXPORT_SYMBOL(raw_copy_to_user);

static int strncpy_chunk_from_user(unsigned long from, int len, void *arg)
{
	char **to_ptr = arg, *to = *to_ptr;
	int n;

	n = strnlen((void *) from, len);
	memcpy_and_pad(to, len, (void *) from, n, 0);
	*to_ptr += n;

	if (n < len)
	        return 1;
	return 0;
}

long strncpy_from_user(char *dst, const char __user *src, long count)
{
	long n;
	char *ptr = dst;

	if (!access_ok(src, 1))
		return -EFAULT;
	n = buffer_op((unsigned long) src, count, 0, strncpy_chunk_from_user,
		      &ptr);
	if (n != 0)
		return -EFAULT;
	return strnlen(dst, count);
}
EXPORT_SYMBOL(strncpy_from_user);

static int clear_chunk(unsigned long addr, int len, void *unused)
{
	memset((void *) addr, 0, len);
	return 0;
}

unsigned long __clear_user(void __user *mem, unsigned long len)
{
	return buffer_op((unsigned long) mem, len, 1, clear_chunk, NULL);
}
EXPORT_SYMBOL(__clear_user);

static int strnlen_chunk(unsigned long str, int len, void *arg)
{
	int *len_ptr = arg, n;

	n = strnlen((void *) str, len);
	*len_ptr += n;

	if (n < len)
		return 1;
	return 0;
}

long strnlen_user(const char __user *str, long len)
{
	int count = 0, n;

	/* 0 on a fault, as lib/strnlen_user.c documents: callers such as
	 * strndup_user test for 0, and a negative "length" made them
	 * kmalloc a huge buffer and fail with ENOMEM instead of EFAULT. */
	if (!access_ok(str, 1))
		return 0;
	n = buffer_op((unsigned long) str, len, 0, strnlen_chunk, &count);
	if (n == 0)
		return count + 1;
	return 0;
}
EXPORT_SYMBOL(strnlen_user);

/**
 * arch_futex_atomic_op_inuser() - Atomic arithmetic operation with constant
 *			  argument and comparison of the previous
 *			  futex value with another constant.
 *
 * @op:		operation to execute
 * @oparg:	argument to operation
 * @oval:	old value at uaddr
 * @uaddr:	pointer to user space address
 *
 * Return:
 * 0 - On success
 * -EFAULT - User access resulted in a page fault
 * -EAGAIN - Atomic operation was unable to complete due to contention
 * -ENOSYS - Operation not supported
 */

int arch_futex_atomic_op_inuser(int op, u32 oparg, int *oval, u32 __user *uaddr)
{
	unsigned long addr = (unsigned long) uaddr;
	struct mm_struct *old;
	struct page *page;
	atomic_t *v;
	int ret = 0;

	if (!access_ok(uaddr, sizeof(*uaddr)))
		return -EFAULT;
	page = map_user_page(addr, 1, &old);
	if (!page)
		return -EFAULT;
	v = page_address(page) + offset_in_page(addr);

	/* Atomic: programs on other CPUs use the same word. */
	switch (op) {
	case FUTEX_OP_SET:
		*oval = atomic_xchg(v, oparg);
		break;
	case FUTEX_OP_ADD:
		*oval = atomic_fetch_add(oparg, v);
		break;
	case FUTEX_OP_OR:
		*oval = atomic_fetch_or(oparg, v);
		break;
	case FUTEX_OP_ANDN:
		*oval = atomic_fetch_andnot(oparg, v);
		break;
	case FUTEX_OP_XOR:
		*oval = atomic_fetch_xor(oparg, v);
		break;
	default:
		ret = -ENOSYS;
	}
	um_user_access_end(old);
	return ret;
}
EXPORT_SYMBOL(arch_futex_atomic_op_inuser);

/**
 * futex_atomic_cmpxchg_inatomic() - Compare and exchange the content of the
 *				uaddr with newval if the current value is
 *				oldval.
 * @uval:	pointer to store content of @uaddr
 * @uaddr:	pointer to user space address
 * @oldval:	old value
 * @newval:	new value to store to @uaddr
 *
 * Return:
 * 0 - On success
 * -EFAULT - User access resulted in a page fault
 * -EAGAIN - Atomic operation was unable to complete due to contention
 */

int futex_atomic_cmpxchg_inatomic(u32 *uval, u32 __user *uaddr,
			      u32 oldval, u32 newval)
{
	struct mm_struct *old;
	struct page *page;
	u32 *p;

	if (!access_ok(uaddr, sizeof(*uaddr)))
		return -EFAULT;

	page = map_user_page((unsigned long) uaddr, 1, &old);
	if (!page)
		return -EFAULT;
	p = page_address(page) + offset_in_page(uaddr);
	/* What the compare saw, not what was there a moment before. */
	*uval = cmpxchg(p, oldval, newval);
	um_user_access_end(old);
	return 0;
}
EXPORT_SYMBOL(futex_atomic_cmpxchg_inatomic);
