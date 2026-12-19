// SPDX-License-Identifier: GPL-2.0
/*
 * eth0 for `linoxs run`: Ethernet frames over a host datagram socket (one
 * frame per datagram), whose other end is a userspace NAT on the Mac
 * (linoxs-net). From the command line:
 *
 *   linoxs_net=FD          the host's fd number
 *   linoxs_net_mtu=BYTES   largest packet, as the other end has it (1500)
 *
 * The "wire" is a socket inside one Mac, and each frame costs a system call
 * at both ends and a pass through two TCP stacks, so frames should be large.
 *
 * Receive runs from the fd's IRQ. Transmit writes at once; if the socket is
 * full, the queue stops and tries again shortly: nothing is lost on the way.
 */
#include <linux/etherdevice.h>
#include <linux/hrtimer.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <irq_kern.h>
#include <os.h>

/* NET_IP_ALIGN and the largest frame fill two 16 KiB pages exactly. */
#define BUF_SIZE	32768
#define BUF_ORDER	get_order(BUF_SIZE)
#define MTU_MAX		(BUF_SIZE - NET_IP_ALIGN - ETH_HLEN)
/* Copy frames up to this size: handing over the whole buffer would charge
 * the receiving socket 32 KiB for it. */
#define COPY_MAX	8192

static int net_fd = -1;
static int net_mtu = ETH_DATA_LEN;

struct linoxs_net {
	struct page *rx;	/* the next frame goes here; IRQ handler only */
	void *tx;		/* under the transmit lock */
	struct hrtimer retry;
	struct net_device *dev;
};

static int __init linoxs_net_setup(char *str)
{
	if (kstrtoint(str, 10, &net_fd))
		net_fd = -1;
	return 1;
}
__setup("linoxs_net=", linoxs_net_setup);

static int __init linoxs_net_mtu_setup(char *str)
{
	if (kstrtoint(str, 10, &net_mtu) || net_mtu < ETH_MIN_MTU ||
	    net_mtu > MTU_MAX)
		net_mtu = ETH_DATA_LEN;
	return 1;
}
__setup("linoxs_net_mtu=", linoxs_net_mtu_setup);

static irqreturn_t linoxs_net_rx(int irq, void *dev_id)
{
	struct net_device *dev = dev_id;
	struct linoxs_net *ln = netdev_priv(dev);

	for (;;) {
		struct sk_buff *skb;
		bool copy;
		void *buf;
		int n;

		if (!ln->rx)
			ln->rx = dev_alloc_pages(BUF_ORDER);
		if (!ln->rx) {
			/* Take the frame off the socket all the same: the
			 * interrupt comes again only for new ones. */
			char c;

			if (os_read_file(net_fd, &c, 1) <= 0)
				break;
			dev->stats.rx_dropped++;
			continue;
		}
		buf = page_address(ln->rx) + NET_IP_ALIGN;
		n = os_read_file(net_fd, buf, BUF_SIZE - NET_IP_ALIGN);
		if (n <= 0)
			break;
		copy = n <= COPY_MAX;
		skb = netdev_alloc_skb_ip_align(dev, copy ? n : ETH_HLEN);
		if (!skb || n < ETH_HLEN) {
			dev_kfree_skb_irq(skb);
			dev->stats.rx_dropped++;
			continue;
		}
		if (copy) {
			skb_put_data(skb, buf, n);
		} else {
			skb_put_data(skb, buf, ETH_HLEN);
			skb_add_rx_frag(skb, 0, ln->rx, NET_IP_ALIGN + ETH_HLEN,
					n - ETH_HLEN, BUF_SIZE);
			ln->rx = NULL;
		}
		skb->protocol = eth_type_trans(skb, dev);
		/* It came through a socket on this Mac, not over a wire. */
		skb->ip_summed = CHECKSUM_UNNECESSARY;
		dev->stats.rx_packets++;
		dev->stats.rx_bytes += n;
		netif_rx(skb);
	}
	return IRQ_HANDLED;
}

/* macOS does not tell when a full peer has room again, so look. */
#define RETRY_NS	(50 * NSEC_PER_USEC)

static enum hrtimer_restart linoxs_net_retry(struct hrtimer *t)
{
	netif_wake_queue(container_of(t, struct linoxs_net, retry)->dev);
	return HRTIMER_NORESTART;
}

static netdev_tx_t linoxs_net_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct linoxs_net *ln = netdev_priv(dev);
	int len = skb->len, n = -1;

	if (len <= BUF_SIZE) {
		/* One pass to gather, copy and checksum: the NAT checks it. */
		skb_copy_and_csum_dev(skb, ln->tx);
		n = os_write_file(net_fd, ln->tx, len);
		if (n == -EAGAIN || n == -ENOBUFS) {
			netif_stop_queue(dev);
			hrtimer_start(&ln->retry, RETRY_NS, HRTIMER_MODE_REL);
			return NETDEV_TX_BUSY;
		}
	}
	if (n == len) {
		dev->stats.tx_packets++;
		dev->stats.tx_bytes += n;
	} else {
		dev->stats.tx_dropped++;
	}
	dev_kfree_skb(skb);
	return NETDEV_TX_OK;
}

static int linoxs_net_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int linoxs_net_stop(struct net_device *dev)
{
	struct linoxs_net *ln = netdev_priv(dev);

	netif_stop_queue(dev);
	hrtimer_cancel(&ln->retry);
	return 0;
}

static const struct net_device_ops linoxs_net_ops = {
	.ndo_open = linoxs_net_open,
	.ndo_stop = linoxs_net_stop,
	.ndo_start_xmit = linoxs_net_xmit,
	.ndo_set_mac_address = eth_mac_addr,
	.ndo_validate_addr = eth_validate_addr,
};

static int __init linoxs_net_init(void)
{
	static const u8 mac[ETH_ALEN] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
	struct net_device *dev;
	struct linoxs_net *ln;
	int err;

	if (net_fd < 0)
		return 0;
	dev = alloc_etherdev(sizeof(struct linoxs_net));
	if (!dev)
		return -ENOMEM;
	ln = netdev_priv(dev);
	ln->dev = dev;
	hrtimer_setup(&ln->retry, linoxs_net_retry, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL);
	ln->tx = (void *)__get_free_pages(GFP_KERNEL, BUF_ORDER);
	if (!ln->tx) {
		err = -ENOMEM;
		goto free;
	}
	strscpy(dev->name, "eth0", sizeof(dev->name));
	dev->netdev_ops = &linoxs_net_ops;
	dev->max_mtu = net_mtu;
	dev->mtu = net_mtu;
	dev->features = dev->hw_features = NETIF_F_SG | NETIF_F_HW_CSUM;
	eth_hw_addr_set(dev, mac);

	os_set_fd_block(net_fd, 0);
	err = register_netdev(dev);
	if (err)
		goto free;
	err = um_request_irq(UM_IRQ_ALLOC, net_fd, IRQ_READ, linoxs_net_rx, 0,
			     "eth0", dev);
	if (err < 0) {
		unregister_netdev(dev);
		goto free;
	}
	return 0;
free:
	free_pages((unsigned long)ln->tx, BUF_ORDER);
	free_netdev(dev);
	pr_err("linoxs net: eth0 on host fd %d failed: %d\n", net_fd, err);
	return err;
}
device_initcall(linoxs_net_init);
