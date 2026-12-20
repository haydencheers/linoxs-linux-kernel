// SPDX-License-Identifier: GPL-2.0
/*
 * File changes on the Mac, for inotify in the guest.
 *
 * When a program first watches something in a hostfs mount, the host starts
 * to report what others change in that folder on the Mac (host/os-darwin/
 * watch.c). For each change we look the path up again, so that the guest
 * sees the new state, and then tell the watchers what Linux would have told
 * them had a program in here made the change.
 *
 * macOS merges changes of one file that follow closely, and says only that
 * a name was moved, not from where to where. So the file's state now decides
 * between "gone" and "there", and a move is two events that are not linked.
 */
#include <linux/fs.h>
#include <linux/fsnotify.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <linoxs/os_linoxs.h>
#include "hostfs.h"
#include "hostfs_watch.h"

static LIST_HEAD(watches);
static DEFINE_MUTEX(lock);	/* the list, and held while an event is handled */
static int event_fd = -1;

/* A cached dentry goes stale when the Mac changes the file, so hostfs keeps
 * none that is not in use. A watched file's must stay, or its inode could
 * not be found by name; d_revalidate looks at those each time. */
static void keep(struct dentry *dentry)
{
	spin_lock(&dentry->d_lock);
	dentry->d_flags &= ~DCACHE_DONTCACHE;
	dentry->d_fsdata = HOSTFS_KEPT;
	spin_unlock(&dentry->d_lock);
}

void hostfs_watched(struct dentry *dentry)
{
	struct super_block *sb = dentry->d_sb;
	struct hostfs_fs_info *fsi = sb->s_fs_info;
	static unsigned int ids;
	int err;

	if (!IS_ROOT(dentry))
		keep(dentry);
	if (READ_ONCE(fsi->watch_id) || event_fd < 0)
		return;
	mutex_lock(&lock);
	if (!fsi->watch_id) {
		err = os_watch_start(fsi->host_root_path, ++ids);
		if (err) {
			pr_warn_ratelimited("hostfs: cannot watch %s on the Mac: %d\n",
					    fsi->host_root_path, err);
		} else {
			fsi->sb = sb;
			list_add(&fsi->watch, &watches);
			WRITE_ONCE(fsi->watch_id, ids);
		}
	}
	mutex_unlock(&lock);
}

void hostfs_unwatch(struct hostfs_fs_info *fsi)
{
	mutex_lock(&lock);
	if (fsi->watch_id) {
		os_watch_stop(fsi->watch_id);
		list_del(&fsi->watch);
		fsi->watch_id = 0;
	}
	mutex_unlock(&lock);
}

static struct dentry *step(struct dentry *dir, char *name)
{
	struct dentry *next;

	next = lookup_noperm_unlocked(&QSTR(name), dir);
	dput(dir);
	if (!IS_ERR(next) && d_is_negative(next)) {
		dput(next);
		next = ERR_PTR(-ENOENT);
	}
	return next;
}

static void changed(struct super_block *sb, unsigned int what, char *path)
{
	struct dentry *dir = dget(sb->s_root), *was, *now;
	char *name = strrchr(path, '/'), *part;
	u32 is_dir = what & LINOXS_FILE_IS_DIR ? FS_ISDIR : 0;
	struct inode *old = NULL, *inode, *parent;
	struct qstr q;

	if (name)
		*name++ = 0;
	else
		name = path;
	while (name != path && (part = strsep(&path, "/"))) {
		if (!*part)
			continue;
		dir = step(dir, part);
		if (IS_ERR(dir))
			return;
	}
	if (!*name || !d_is_dir(dir))
		goto out;
	parent = d_inode(dir);

	q = QSTR(name);
	was = try_lookup_noperm(&q, dir);	/* in the cache only */
	if (IS_ERR(was))
		was = NULL;
	if (!was && !READ_ONCE(parent->i_fsnotify_mask))
		goto out;		/* nobody here cares */
	if (was && d_is_positive(was))
		old = igrab(d_inode(was));
	dput(was);

	/* This drops a dentry whose file is gone or another one now, which
	 * tells the old file's own watchers, and updates what is cached. */
	now = lookup_noperm_unlocked(&q, dir);
	if (IS_ERR(now))
		goto put;
	inode = d_inode(now);
	if (!inode) {
		/* "Moved" can be from earlier, when it came here. */
		if (what & LINOXS_FILE_REMOVED)
			fsnotify_name(FS_DELETE | is_dir, old, old ? FSNOTIFY_EVENT_INODE : FSNOTIFY_EVENT_NONE,
				      parent, &q, 0);
		else if (what & LINOXS_FILE_MOVED)
			fsnotify_name(FS_MOVED_FROM | is_dir, old, old ? FSNOTIFY_EVENT_INODE : FSNOTIFY_EVENT_NONE,
				      parent, &q, fsnotify_get_cookie());
	} else {
		u32 mask = 0;

		is_dir = S_ISDIR(inode->i_mode) ? FS_ISDIR : 0;
		if (what & LINOXS_FILE_MOVED)
			fsnotify_name(FS_MOVED_TO | is_dir, inode, FSNOTIFY_EVENT_INODE,
				      parent, &q, fsnotify_get_cookie());
		else if ((what & LINOXS_FILE_CREATED) || (old && old != inode))
			fsnotify_name(FS_CREATE | is_dir, inode, FSNOTIFY_EVENT_INODE,
				      parent, &q, 0);
		if ((what & LINOXS_FILE_MODIFIED) && !is_dir)
			mask = FS_MODIFY;
		else if ((what & LINOXS_FILE_ATTRIB) && !(what & (LINOXS_FILE_MOVED | LINOXS_FILE_CREATED)))
			mask = FS_ATTRIB | is_dir;
		if (mask)
			fsnotify(mask | FS_EVENT_ON_CHILD, inode, FSNOTIFY_EVENT_INODE,
				 parent, &q, inode, 0);
		if (mask == FS_MODIFY)
			fsnotify(FS_CLOSE_WRITE | FS_EVENT_ON_CHILD, inode, FSNOTIFY_EVENT_INODE,
				 parent, &q, inode, 0);
	}
	dput(now);
put:
	iput(old);
out:
	dput(dir);
}

static void event_work(struct work_struct *w)
{
	static struct {
		struct linoxs_file_event e;
		char path[PATH_MAX];
	} m;		/* this work never runs twice at once */
	struct hostfs_fs_info *fsi;
	int n;

	while ((n = os_read_file(event_fd, &m, sizeof(m))) > 0) {
		if (n <= sizeof(m.e))
			continue;
		((char *)&m)[n - 1] = 0;
		mutex_lock(&lock);
		list_for_each_entry(fsi, &watches, watch) {
			if (fsi->watch_id != m.e.id)
				continue;
			if (!(m.e.what & LINOXS_FILE_MISSED)) {
				changed(fsi->sb, m.e.what, m.path);
				break;
			}
			/* The host has looked for what is new or changed, and
			 * told us before this. It cannot see what is gone:
			 * programs that want to know look again now. */
			pr_info_ratelimited("hostfs: macOS lost changes in %s/%s\n",
					    fsi->host_root_path, m.path);
			fsnotify_sb_overflow(fsi->sb);
			break;
		}
		mutex_unlock(&lock);
		cond_resched();
	}
}
static DECLARE_WORK(events, event_work);

static irqreturn_t event_irq(int irq, void *unused)
{
	queue_work(system_unbound_wq, &events);
	return IRQ_HANDLED;
}

static int __init hostfs_watch_init(void)
{
	int fd = os_watch_fd(), err;

	if (fd < 0)
		return fd;
	err = um_request_irq(UM_IRQ_ALLOC, fd, IRQ_READ, event_irq, 0,
			     "hostfs-events", &events);
	if (err < 0)
		return err;
	event_fd = fd;
	return 0;
}
late_initcall(hostfs_watch_init);
