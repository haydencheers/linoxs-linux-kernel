/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __HOSTFS_WATCH_H
#define __HOSTFS_WATCH_H

#include <linux/list.h>

struct dentry;
struct super_block;

struct hostfs_fs_info {
	char *host_root_path;
	/* hostfs_watch.c */
	unsigned int watch_id;		/* 0: the Mac is not asked for changes */
	struct super_block *sb;
	struct list_head watch;
};

/* dentry->d_fsdata: stays in the cache; check it against the Mac each time */
#define HOSTFS_KEPT ((void *)1)

void hostfs_watched(struct dentry *dentry);
void hostfs_unwatch(struct hostfs_fs_info *fsi);

#endif
