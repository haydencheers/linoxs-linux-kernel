// SPDX-License-Identifier: GPL-2.0
/*
 * Compile-time checks that structures crossing the linoxs host boundary
 * have the layout the host assumes (host/include/linoxs/um_types.h).
 */
#include <linux/build_bug.h>
#include <linux/stddef.h>
#include "../../../fs/hostfs/hostfs.h"

static_assert(sizeof(struct hostfs_iattr) == 72);
static_assert(offsetof(struct hostfs_iattr, ia_size) == 16);
static_assert(sizeof(struct hostfs_stat) == 128);
static_assert(offsetof(struct hostfs_stat, blksize) == 96);
static_assert(offsetof(struct hostfs_stat, dev) == 120);
static_assert(HOSTFS_ATTR_MODE == 1 && HOSTFS_ATTR_UID == 2 &&
	      HOSTFS_ATTR_GID == 4 && HOSTFS_ATTR_SIZE == 8 &&
	      HOSTFS_ATTR_ATIME == 16 && HOSTFS_ATTR_MTIME == 32 &&
	      HOSTFS_ATTR_ATIME_SET == 128 && HOSTFS_ATTR_MTIME_SET == 256);
