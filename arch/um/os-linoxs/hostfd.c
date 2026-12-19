// SPDX-License-Identifier: GPL-2.0
/*
 * /dev/hostfd0, /dev/hostfd1, /dev/hostfd2: the linoxs host process's own
 * stdin, stdout and stderr, passed through with pipe semantics, for
 * `linoxs run` when they are not terminals. (A terminal goes through the
 * console tty instead, which gives job control; but a tty cannot carry a
 * pipe or a file: it echoes input, and UML hangs the line up at the
 * input's EOF.)
 *
 * read: host read; EOF is EOF. write: host write; a closed reader gives
 * EPIPE and SIGPIPE. Both sleep on the host fd's IRQ when it would block,
 * so a waiting process does not stop the kernel.
 *
 * Also: host signals. SIGINT, SIGTERM, SIGHUP and SIGQUIT sent to the
 * linoxs process arrive as Linux signal numbers on a pipe from the host
 * (os_host_signal_fd); each is sent to init, which passes it on to the
 * program.
 */
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <irq_kern.h>
#include <os.h>
#include <linoxs/os_linoxs.h>

#define CHUNK (64 * 1024)

struct hostfd {
	int fd;
	int irqs_on;
	int rready, wready;	/* set by the IRQ handlers */
	wait_queue_head_t wq;
	struct miscdevice misc;
	char name[16];
};

static struct hostfd hostfds[3];
static DEFINE_MUTEX(irq_lock);

static irqreturn_t hostfd_rirq(int irq, void *dev)
{
	struct hostfd *h = dev;

	h->rready = 1;
	wake_up_interruptible(&h->wq);
	return IRQ_HANDLED;
}

static irqreturn_t hostfd_wirq(int irq, void *dev)
{
	struct hostfd *h = dev;

	h->wready = 1;
	wake_up_interruptible(&h->wq);
	return IRQ_HANDLED;
}

static struct hostfd *of(struct file *file)
{
	return container_of(file->private_data, struct hostfd, misc);
}

static int hostfd_open(struct inode *inode, struct file *file)
{
	struct hostfd *h = of(file);
	int err = stream_open(inode, file);	/* not seekable, like a pipe */

	if (err)
		return err;
	mutex_lock(&irq_lock);
	if (!h->irqs_on) {
		os_set_fd_block(h->fd, 0);
		err = um_request_irq(UM_IRQ_ALLOC, h->fd,
				     h->fd == 0 ? IRQ_READ : IRQ_WRITE,
				     h->fd == 0 ? hostfd_rirq : hostfd_wirq,
				     0, h->name, h);
		if (err >= 0) {
			h->irqs_on = 1;
			err = 0;
		} else if (err == -EINVAL || err == -EPERM || err == -EALREADY) {
			/* kqueue refuses some fds (/dev/null), and those never
			 * block, so they need no IRQ; EALREADY: another
			 * driver owns the IRQ (not expected: the CLI gives a
			 * fd to the console or to hostfd, not both) */
			h->irqs_on = 1;
			err = 0;
		}
	}
	mutex_unlock(&irq_lock);
	return err;
}

static ssize_t hostfd_read(struct file *file, char __user *ubuf, size_t count,
			   loff_t *ppos)
{
	struct hostfd *h = of(file);
	size_t n = min_t(size_t, count, CHUNK);
	char *buf;
	int r;

	if (!count)
		return 0;
	buf = kmalloc(n, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	for (;;) {
		h->rready = 0;
		r = os_read_file(h->fd, buf, n);
		if (r != -EAGAIN)
			break;
		if (file->f_flags & O_NONBLOCK)
			break;
		if (wait_event_interruptible(h->wq, h->rready)) {
			r = -ERESTARTSYS;
			break;
		}
	}
	if (r > 0 && copy_to_user(ubuf, buf, r))
		r = -EFAULT;
	kfree(buf);
	return r;
}

static ssize_t hostfd_write(struct file *file, const char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct hostfd *h = of(file);
	size_t done = 0;
	char *buf;
	int r = 0;

	buf = kmalloc(min_t(size_t, count, CHUNK), GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	while (done < count) {
		size_t n = min_t(size_t, count - done, CHUNK);

		if (copy_from_user(buf, ubuf + done, n)) {
			r = -EFAULT;
			break;
		}
		h->wready = 0;
		r = os_write_file(h->fd, buf, n);
		if (r > 0) {
			done += r;
			continue;
		}
		if (r == -EAGAIN && !(file->f_flags & O_NONBLOCK)) {
			if (wait_event_interruptible(h->wq, h->wready)) {
				r = -ERESTARTSYS;
				break;
			}
			continue;
		}
		break;
	}
	kfree(buf);
	if (r == -EPIPE && !done)
		send_sig(SIGPIPE, current, 0);
	return done ? done : r;
}

static __poll_t hostfd_poll(struct file *file, poll_table *wait)
{
	struct hostfd *h = of(file);
	int ready;

	poll_wait(file, &h->wq, wait);
	ready = os_fd_poll(h->fd, h->fd == 0 ? POLLIN : POLLOUT);
	if (ready < 0)
		return EPOLLERR;
	/* POLL* bits have the same values on Darwin */
	return (__poll_t)ready;
}

static const struct file_operations hostfd_fops = {
	.owner = THIS_MODULE,
	.open = hostfd_open,
	.read = hostfd_read,
	.write = hostfd_write,
	.poll = hostfd_poll,
};

/* ---- host signals ---- */

static int sigfd = -1;

static irqreturn_t host_signal_irq(int irq, void *dev)
{
	unsigned char sigs[16];
	int n;

	while ((n = os_read_file(sigfd, sigs, sizeof(sigs))) > 0)
		for (int i = 0; i < n; i++)
			kill_cad_pid(sigs[i], 1);
	return IRQ_HANDLED;
}

static int __init hostfd_init(void)
{
	int err;

	for (int i = 0; i < 3; i++) {
		struct hostfd *h = &hostfds[i];

		h->fd = i;
		init_waitqueue_head(&h->wq);
		snprintf(h->name, sizeof(h->name), "hostfd%d", i);
		h->misc.minor = MISC_DYNAMIC_MINOR;
		h->misc.name = h->name;
		h->misc.fops = &hostfd_fops;
		h->misc.mode = i == 0 ? 0444 : 0222;
		err = misc_register(&h->misc);
		if (err)
			pr_err("hostfd%d: misc_register failed: %d\n", i, err);
	}

	sigfd = os_host_signal_fd();
	if (sigfd >= 0) {
		os_set_fd_block(sigfd, 0);
		err = um_request_irq(UM_IRQ_ALLOC, sigfd, IRQ_READ,
				     host_signal_irq, 0, "host-signals", NULL);
		if (err < 0)
			pr_err("host signals: no IRQ: %d\n", err);
	}
	return 0;
}
device_initcall(hostfd_init);
