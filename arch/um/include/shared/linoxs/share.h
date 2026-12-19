/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* /dev/linoxs-share (os-linoxs/share.c), for the kernel and guest/init */
#ifndef LINOXS_SHARE_H
#define LINOXS_SHARE_H

#include <linux/ioctl.h>
#include <linux/types.h>

struct linoxs_share {
	__u64 addr;		/* of the caller's memory, at a page's start */
	__u32 npages;
	__u32 pad;
	__u64 pages;		/* address of __u32[npages]: gets the page numbers */
};

#define LINOXS_SHARE_PAGES	_IOW('x', 1, struct linoxs_share)

#endif
