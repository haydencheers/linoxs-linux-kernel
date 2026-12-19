// SPDX-License-Identifier: GPL-2.0
/*
 * Published TCP ports (`linoxs run -p`), without the NAT in between.
 *
 * The host gives us listening sockets on the Mac. For each connection that
 * arrives on one, we connect to the port inside this machine and pass the
 * data from one to the other. From the command line:
 *
 *   linoxs_ports=FD:PORT[,FD:PORT]...	FD: the host's listening socket
 *
 * Why not through eth0: the NAT at its other end is a second TCP stack in a
 * second process, with a window of 64 KiB. Here the host writes into pages
 * that become the connection's, and reads from the pages it consists of.
 *
 * Nothing here waits. Host sockets report through one interrupt (an evset);
 * the kernel's socket through its callbacks; both start a connection's work
 * items, one per direction, each of which goes on until one side has no
 * data or no room. A work item started while it runs runs again, so no
 * change is missed. A short answer from the program goes out at once, from
 * the callback.
 *
 * Programs see these connections come from this machine's own address.
 */
#include <linux/bvec.h>
#include <linux/if_ether.h>
#include <linux/inet.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/net.h>
#include <linux/rcupdate.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <net/net_namespace.h>
#include <net/sock.h>
#include <net/tcp.h>
#include <irq_kern.h>
#include <os.h>
#include <linoxs/os_linoxs.h>

/* eth0's address (guest/init), where a program in this machine listens. */
#define GUEST_ADDR	0x0a00020f	/* 10.0.2.15 */

#define MAX_PORTS	128
#define EVENTS		32
#define BUF_SIZE	(128 * 1024)
#define BUF_ORDER	get_order(BUF_SIZE)
/* Start a new buffer rather than read into less room than this. */
#define ROOM_MIN	(16 * 1024)
/* Below this, copying is cheaper than handing over part of a page. */
#define COPY_MAX	4096
/* An answer up to this size does not wait for a work item. Larger ones do:
 * then one CPU can send while the program makes the next on another. */
#define INLINE_MAX	(16 * 1024)
/* Turns before others in the queue get one. */
#define TURNS		64

/* What an event's address points to: both start with the kind. */
enum kind { LISTENER, CONN };

struct port {
	enum kind kind;
	int fd;
	u16 port;
	struct work_struct accept;
};

struct conn {
	enum kind kind;
	int fd;				/* the Mac's side */
	struct socket *sock;		/* the program's side */
	struct work_struct in;		/* from the Mac to the program */
	struct work_struct out;		/* from the program to the Mac */
	struct work_struct end;
	struct rcu_work free;
	unsigned long flags;
#define IN_DONE		0
#define OUT_DONE	1
#define ENDING		2		/* no more work */
#define FAILED		3		/* reset both, do not close them */
#define IN_EOF		4		/* the Mac's data ends after what is there */
	/* `in` only: the buffer, its used part, and what of that is unsent. */
	struct page *page;
	unsigned int off, sent;
};

static struct port ports[MAX_PORTS];
static int nports;
static int evset = -1;
static struct workqueue_struct *wq;

static int __init linoxs_ports_setup(char *str)
{
	char *one;

	while ((one = strsep(&str, ",")) && nports < MAX_PORTS) {
		struct port *p = &ports[nports];

		if (sscanf(one, "%d:%hu", &p->fd, &p->port) == 2)
			nports++;
	}
	return 1;
}
__setup("linoxs_ports=", linoxs_ports_setup);

static void conn_kick(struct conn *c, struct work_struct *w)
{
	if (!test_bit(ENDING, &c->flags))
		queue_work(wq, w);
}

static void conn_end(struct conn *c, bool failed)
{
	if (failed)
		set_bit(FAILED, &c->flags);
	if (!test_and_set_bit(ENDING, &c->flags))
		queue_work(wq, &c->end);
}

static void conn_done(struct conn *c, int which)
{
	set_bit(which, &c->flags);
	smp_mb__after_atomic();
	if (test_bit(IN_DONE, &c->flags) && test_bit(OUT_DONE, &c->flags))
		conn_end(c, false);
}

/* ---- the kernel socket's callbacks ---- */

static int conn_actor(read_descriptor_t *desc, struct sk_buff *skb,
		      unsigned int offset, size_t len);

/* Comes with the socket locked: by a softirq, or by conn_in's sendmsg. */
static void conn_data_ready(struct sock *sk)
{
	struct conn *c;

	read_lock_bh(&sk->sk_callback_lock);
	c = sk->sk_user_data;
	if (c && !sock_owned_by_user_nocheck(sk) &&
	    !test_bit(ENDING, &c->flags) && tcp_inq(sk) <= INLINE_MAX) {
		read_descriptor_t desc = { .arg.data = c, .count = 1 };

		tcp_read_sock(sk, &desc, conn_actor);
		if (!skb_queue_empty(&sk->sk_receive_queue) ||
		    (sk->sk_shutdown & RCV_SHUTDOWN) || sk->sk_err)
			conn_kick(c, &c->out);
	} else if (c) {
		conn_kick(c, &c->out);
	}
	read_unlock_bh(&sk->sk_callback_lock);
}

static void conn_write_space(struct sock *sk)
{
	struct conn *c;

	read_lock_bh(&sk->sk_callback_lock);
	c = sk->sk_user_data;
	if (c && sk_stream_is_writeable(sk)) {
		if (sk->sk_socket)
			clear_bit(SOCK_NOSPACE, &sk->sk_socket->flags);
		conn_kick(c, &c->in);
	}
	read_unlock_bh(&sk->sk_callback_lock);
}

static void conn_state_change(struct sock *sk)
{
	struct conn *c;

	read_lock_bh(&sk->sk_callback_lock);
	c = sk->sk_user_data;
	if (c) {
		conn_kick(c, &c->in);
		conn_kick(c, &c->out);
	}
	read_unlock_bh(&sk->sk_callback_lock);
}

/* ---- from the Mac to the program ---- */

/* Pass on what the buffer holds: 1 all, 0 no room now, or an error. */
static int conn_send(struct conn *c)
{
	while (c->sent < c->off) {
		unsigned int n = c->off - c->sent;
		struct msghdr msg = { .msg_flags = MSG_DONTWAIT | MSG_NOSIGNAL };
		struct bio_vec bv;
		int r;

		if (n > COPY_MAX)
			msg.msg_flags |= MSG_SPLICE_PAGES;
		bvec_set_page(&bv, c->page, n, c->sent);
		iov_iter_bvec(&msg.msg_iter, ITER_SOURCE, &bv, 1, n);
		r = sock_sendmsg(c->sock, &msg);
		if (r == -EAGAIN)
			return 0;
		if (r <= 0)
			return r ? r : -EPIPE;
		c->sent += r;
	}
	return 1;
}

static void conn_in(struct work_struct *w)
{
	struct conn *c = container_of(w, struct conn, in);
	struct sock *sk = c->sock->sk;
	int turn, r;

	if (test_bit(ENDING, &c->flags) || test_bit(IN_DONE, &c->flags))
		return;
	if (READ_ONCE(sk->sk_state) == TCP_SYN_SENT)
		return;			/* conn_state_change comes */
	for (turn = 0; turn < TURNS; turn++) {
		r = conn_send(c);
		if (!r)
			return;		/* conn_write_space comes */
		if (r < 0)
			return conn_end(c, true);

		if (c->page && BUF_SIZE - c->off < ROOM_MIN) {
			put_page(c->page);
			c->page = NULL;
		}
		if (!c->page) {
			c->page = alloc_pages(GFP_KERNEL | __GFP_COMP, BUF_ORDER);
			if (!c->page)
				return conn_end(c, true);
			c->off = c->sent = 0;
		}
		r = os_read_file(c->fd, page_address(c->page) + c->off,
				 BUF_SIZE - c->off);
		if (r == -EAGAIN) {
			/* An idle connection keeps no buffer. */
			put_page(c->page);
			c->page = NULL;
			c->off = c->sent = 0;
			return;		/* an event comes */
		}
		if (r == -EINTR)
			continue;
		if (r < 0)
			return conn_end(c, true);
		if (r == 0) {
			kernel_sock_shutdown(c->sock, SHUT_WR);
			return conn_done(c, IN_DONE);
		}
		c->off += r;
		if (c->off < BUF_SIZE && !test_bit(IN_EOF, &c->flags)) {
			/* That was all, so an event comes for more. */
			r = conn_send(c);
			if (r < 0)
				return conn_end(c, true);
			if (r) {
				put_page(c->page);
				c->page = NULL;
				c->off = c->sent = 0;
			}
			return;
		}
	}
	conn_kick(c, &c->in);
}

/* ---- from the program to the Mac ---- */

/* tcp_read_sock's actor: send one skb's data from where it lies. */
static int conn_actor(read_descriptor_t *desc, struct sk_buff *skb,
		      unsigned int offset, size_t len)
{
	struct conn *c = desc->arg.data;
	struct linoxs_iov iov[MAX_SKB_FRAGS + 1];
	size_t left = len;
	int n = 0, i;
	long r;

	if (skb_has_frag_list(skb)) {
		/* GRO can make these; not worth a fast path. */
		if (skb_linearize(skb)) {	/* GFP_ATOMIC */
			desc->error = -ENOMEM;
			return 0;
		}
	}
	if (offset < skb_headlen(skb)) {
		iov[n].base = skb->data + offset;
		iov[n].len = min_t(size_t, skb_headlen(skb) - offset, left);
		left -= iov[n++].len;
		offset = 0;
	} else {
		offset -= skb_headlen(skb);
	}
	for (i = 0; left && i < skb_shinfo(skb)->nr_frags; i++) {
		const skb_frag_t *f = &skb_shinfo(skb)->frags[i];

		if (offset >= skb_frag_size(f)) {
			offset -= skb_frag_size(f);
			continue;
		}
		iov[n].base = skb_frag_address(f) + offset;
		iov[n].len = min_t(size_t, skb_frag_size(f) - offset, left);
		left -= iov[n++].len;
		offset = 0;
	}
	r = os_stream_writev(c->fd, iov, n);
	if (r < 0) {
		desc->error = r;
		return 0;
	}
	if (r < len)
		desc->count = 0;	/* full: stop here */
	return r;
}

static void conn_out(struct work_struct *w)
{
	struct conn *c = container_of(w, struct conn, out);
	struct sock *sk = c->sock->sk;
	read_descriptor_t desc = { .arg.data = c };
	bool eof;
	int r, turn;

	if (test_bit(ENDING, &c->flags) || test_bit(OUT_DONE, &c->flags))
		return;
	if (READ_ONCE(sk->sk_state) == TCP_SYN_SENT)
		return;
	for (turn = 0; turn < TURNS; turn++) {
		desc.count = 1;
		desc.error = 0;
		lock_sock(sk);
		r = tcp_read_sock(sk, &desc, conn_actor);
		eof = (sk->sk_shutdown & RCV_SHUTDOWN) &&
		      skb_queue_empty(&sk->sk_receive_queue);
		release_sock(sk);
		if (desc.error == -EAGAIN) {
			if (os_evset_add(evset, c->fd, c, 1) < 0)
				conn_end(c, true);
			return;		/* an event comes when there is room */
		}
		if ((desc.error && desc.error != -EINTR) || READ_ONCE(sk->sk_err))
			return conn_end(c, true);
		if (eof) {
			os_shutdown_socket(c->fd, 0, 1);
			return conn_done(c, OUT_DONE);
		}
		if (r < 0 && r != -EAGAIN)
			return conn_end(c, true);
		if (r <= 0 && !desc.error)
			return;		/* conn_data_ready comes */
	}
	conn_kick(c, &c->out);
}

/* ---- the end ---- */

static void conn_free(struct work_struct *w)
{
	struct conn *c = container_of(to_rcu_work(w), struct conn, free);

	/* No interrupt and no callback can start them now. */
	cancel_work_sync(&c->in);
	cancel_work_sync(&c->out);
	if (test_bit(FAILED, &c->flags)) {
		os_stream_abort(c->fd);
		sock_no_linger(c->sock->sk);
	} else {
		os_close_file(c->fd);
	}
	sock_release(c->sock);
	if (c->page)
		put_page(c->page);
	kfree(c);
}

static void conn_end_work(struct work_struct *w)
{
	struct conn *c = container_of(w, struct conn, end);
	struct sock *sk = c->sock->sk;

	write_lock_bh(&sk->sk_callback_lock);
	sk->sk_user_data = NULL;
	write_unlock_bh(&sk->sk_callback_lock);
	os_evset_del(evset, c->fd);
	/* An interrupt on another CPU may have taken an event for c already. */
	queue_rcu_work(wq, &c->free);
}

/* ---- the beginning ---- */

static void conn_new(struct port *p, int fd)
{
	struct sockaddr_in to = {
		.sin_family = AF_INET,
		.sin_port = htons(p->port),
		.sin_addr.s_addr = htonl(GUEST_ADDR),
	};
	struct conn *c = kzalloc(sizeof(*c), GFP_KERNEL);
	struct sock *sk;
	int err;

	if (!c)
		goto abort;
	if (sock_create_kern(&init_net, AF_INET, SOCK_STREAM, IPPROTO_TCP,
			     &c->sock))
		goto free;
	c->kind = CONN;
	c->fd = fd;
	INIT_WORK(&c->in, conn_in);
	INIT_WORK(&c->out, conn_out);
	INIT_WORK(&c->end, conn_end_work);
	INIT_RCU_WORK(&c->free, conn_free);
	sk = c->sock->sk;
	tcp_sock_set_nodelay(sk);
	write_lock_bh(&sk->sk_callback_lock);
	sk->sk_user_data = c;
	sk->sk_data_ready = conn_data_ready;
	sk->sk_write_space = conn_write_space;
	sk->sk_state_change = conn_state_change;
	write_unlock_bh(&sk->sk_callback_lock);

	err = kernel_connect(c->sock, (struct sockaddr_unsized *)&to, sizeof(to),
			     O_NONBLOCK);
	if (err && err != -EINPROGRESS)
		return conn_end(c, true);
	if (os_evset_add(evset, fd, c, 0) < 0)
		return conn_end(c, true);
	conn_kick(c, &c->in);
	conn_kick(c, &c->out);
	return;
free:
	kfree(c);
abort:
	os_stream_abort(fd);
}

static void port_accept(struct work_struct *w)
{
	struct port *p = container_of(w, struct port, accept);
	int fd, turn;

	for (turn = 0; turn < TURNS; turn++) {
		fd = os_stream_accept(p->fd);
		if (fd == -EAGAIN)
			return;		/* an event comes */
		if (fd == -EMFILE || fd == -ENFILE) {
			/* The connection stays in the queue: look again. */
			pr_warn_ratelimited("linoxs: port %u: the Mac has no file descriptor left\n",
					    p->port);
			schedule_timeout_uninterruptible(HZ / 10);
			continue;
		}
		if (fd >= 0)
			conn_new(p, fd);
	}
	queue_work(wq, &p->accept);
}

static irqreturn_t hostport_irq(int irq, void *unused)
{
	unsigned long data[EVENTS];
	int n, i;

	rcu_read_lock();
	do {
		n = os_evset_next(evset, data, EVENTS);
		for (i = 0; i < n; i++) {
			void *at = (void *)(data[i] & ~3UL);

			if (*(enum kind *)at == LISTENER) {
				queue_work(wq, &((struct port *)at)->accept);
			} else {
				struct conn *c = at;

				if (data[i] & 2)
					set_bit(IN_EOF, &c->flags);
				conn_kick(c, data[i] & 1 ? &c->out : &c->in);
			}
		}
	} while (n == EVENTS);
	rcu_read_unlock();
	return IRQ_HANDLED;
}

static int __init hostport_init(void)
{
	int i, err;

	if (!nports)
		return 0;
	/* Every connection comes from one address and leaves a port behind
	 * for a minute: let a new one take it over when that is safe. */
	WRITE_ONCE(init_net.ipv4.sysctl_tcp_tw_reuse, 1);
	wq = alloc_workqueue("hostport", WQ_UNBOUND | WQ_HIGHPRI, 0);
	if (!wq)
		return -ENOMEM;
	evset = os_evset_new();
	if (evset < 0) {
		err = evset;
		goto fail;
	}
	err = um_request_irq(UM_IRQ_ALLOC, evset, IRQ_READ, hostport_irq, 0,
			     "hostport", &ports);
	if (err < 0)
		goto fail;
	for (i = 0; i < nports; i++) {
		struct port *p = &ports[i];

		p->kind = LISTENER;
		INIT_WORK(&p->accept, port_accept);
		os_set_fd_block(p->fd, 0);
		err = os_evset_add(evset, p->fd, p, 0);
		if (err < 0)
			goto fail;
	}
	return 0;
fail:
	pr_err("linoxs: published ports do not work: %d\n", err);
	return err;
}
late_initcall(hostport_init);
