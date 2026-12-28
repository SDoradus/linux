// SPDX-License-Identifier: GPL-2.0
/*
 * DEC DELQA and DEQNA, Ethernet controllers for the Q-bus.
 *
 * The controller follows two lists of buffer descriptors, one for receiving
 * and one for sending, until it comes to a descriptor that is not valid. Then
 * it stops, and has to be given an address to go on from. Both lists are rings
 * here, closed by a descriptor that points back to the first. At least one
 * descriptor in each is always invalid. The controller never clears the valid
 * bit, so without that it would go round and process descriptors twice.
 *
 * Whether the controller has stopped at a descriptor just before that became
 * valid is something the driver can only find out from the CSR, a moment
 * later. In case that was too early, a timer looks again.
 *
 * Frames are copied: that costs no more than to set up and take down the map
 * registers for them, and the checksum is computed on the way.
 *
 * Addresses to receive are set with a "setup frame" in the send list. The
 * controller loops it back into the receive list.
 *
 * References: DELQA User's Guide, EK-DELQA-UG; DEQNA User's Guide,
 * EK-DEQNA-UG.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include <net/checksum.h>

#include <asm/qbus.h>

/* Registers. The first six give the station address when read. */
#define DELQA_RCLL	4		/* receive list address */
#define DELQA_RCLH	6
#define DELQA_XMTL	8		/* send list address */
#define DELQA_XMTH	10
#define DELQA_VAR	12		/* vector */
#define DELQA_CSR	14

#define CSR_RI		0x8000		/* received; write 1 to clear */
#define CSR_OK		0x1000		/* transceiver has power */
#define CSR_IL		0x0100		/* not internal loopback */
#define CSR_XI		0x0080		/* sent; write 1 to clear */
#define CSR_IE		0x0040		/* interrupts enabled */
#define CSR_RL		0x0020		/* receive list invalid */
#define CSR_XL		0x0010		/* send list invalid */
#define CSR_NI		0x0004		/* no such memory */
#define CSR_SR		0x0002		/* software reset */
#define CSR_RE		0x0001		/* receiver enabled */

#define VAR_MODE	0x8000		/* 0 if switched to act as a DEQNA */
#define VAR_IDENT	0x0001		/* can only be set in a DELQA */

struct delqa_desc {
	__le16	flag;
	__le16	bits;			/* and high part of the address */
	__le16	addr;
	__le16	words;			/* negative */
	__le16	status1;
	__le16	status2;
};

static_assert(sizeof(struct delqa_desc) == 12);

#define DESC_VALID	0x8000
#define DESC_CHAIN	0x4000		/* address is that of a descriptor */
#define DESC_END	0x2000		/* of the frame */
#define DESC_SETUP	0x1000
#define DESC_LOW	0x0080		/* last word has only a low byte */

/* Status word 1. The host sets the first of these. */
#define ST1_STATE	0xc000
#define ST1_UNUSED	0x8000
#define ST1_NOT_LAST	0xc000
#define ST1_ERROR	0x4000
/* received */
#define ST1_LOOPED	0x2000		/* a setup frame */
#define ST1_DISCARD	0x0800
#define ST1_LENGTH	0x0700
#define ST1_FRAMING	0x0004
#define ST1_CRC		0x0002
#define ST1_OVERFLOW	0x0001
/* sent */
#define ST1_NO_CARRIER	0x1000
#define ST1_ABORT	0x0200		/* 16 collisions */
#define ST1_COLLISIONS	0x00f0

/* The bytes of status word 2 are equal in a received frame. */
#define ST2_UNUSED	0x8000

#define RING_SIZE	16
#define BUF_SIZE	1536
#define SETUP_ADDRS	14
#define SETUP_SIZE	128
#define SETUP_ALLMULTI	1		/* added to the size */
#define SETUP_PROMISC	2

#define NEXT(i)		(((i) + 1) % RING_SIZE)
#define PREV(i)		(((i) + RING_SIZE - 1) % RING_SIZE)

/* What the controller has access to */
struct delqa_rings {
	struct delqa_desc	rx[RING_SIZE + 1];
	struct delqa_desc	tx[RING_SIZE + 1];
	u8			setup[SETUP_SIZE + 4];
	u8			rx_buf[RING_SIZE][BUF_SIZE] __aligned(4);
	u8			tx_buf[RING_SIZE][BUF_SIZE] __aligned(4);
};

struct delqa {
	struct net_device	*ndev;
	struct qbus_device	*qdev;
	void __iomem		*regs;
	struct delqa_rings	*rings;
	dma_addr_t		rings_dma;
	struct napi_struct	napi;
	struct timer_list	timer;
	struct work_struct	reset_work;
	bool			is_delqa;

	unsigned int		rx_next;

	spinlock_t		lock;		/* the send list, and csr */
	u16			csr;		/* without bits that act; 0: stopped */
	unsigned int		tx_head;	/* next to fill */
	unsigned int		tx_tail;	/* next to be done */
	bool			setup_busy;	/* one is in the list */
	bool			setup_again;	/* another has to follow */
};

static u32 delqa_dma(struct delqa *priv, const void *p)
{
	return (u32)priv->rings_dma + (p - (const void *)priv->rings);
}

static void delqa_desc_init(struct delqa *priv, struct delqa_desc *desc,
			    const void *buf, unsigned int bits)
{
	u32 addr = delqa_dma(priv, buf);

	desc->flag = 0;
	desc->bits = cpu_to_le16(bits | addr >> 16);
	desc->addr = cpu_to_le16(addr & 0xffff);
	desc->words = 0;
	desc->status1 = cpu_to_le16(ST1_UNUSED);
	desc->status2 = cpu_to_le16(ST2_UNUSED);
}

static void delqa_desc_valid(struct delqa_desc *desc, bool valid)
{
	u16 bits = le16_to_cpu(desc->bits);

	/* The rest of the descriptor is written before it becomes valid. */
	dma_wmb();
	bits = valid ? bits | DESC_VALID : bits & ~DESC_VALID;
	WRITE_ONCE(desc->bits, cpu_to_le16(bits));
	dma_wmb();
}

static bool delqa_desc_unused(const struct delqa_desc *desc)
{
	u16 status = le16_to_cpu(READ_ONCE(desc->status1));

	return (status & ST1_STATE) == ST1_UNUSED;
}

/* Makes the controller follow a list, from this descriptor on. */
static void delqa_start_list(struct delqa *priv, unsigned int reg,
			     const struct delqa_desc *desc)
{
	u32 addr = delqa_dma(priv, desc);

	/* The high half starts it. */
	writew(addr & 0xffff, priv->regs + reg);
	writew(addr >> 16, priv->regs + reg + 2);
}

/* ---- sending ---- */

static unsigned int delqa_tx_free(struct delqa *priv)
{
	return (priv->tx_tail + RING_SIZE - 1 - priv->tx_head) % RING_SIZE;
}

/* If the controller has stopped before the end of the list, start it. */
static void delqa_tx_kick(struct delqa *priv)
{
	unsigned int i;

	/* The CSR is only of use if read after the descriptor became valid. */
	mb();
	if (!(readw(priv->regs + DELQA_CSR) & CSR_XL))
		return;
	for (i = priv->tx_tail; i != priv->tx_head; i = NEXT(i)) {
		if (delqa_desc_unused(&priv->rings->tx[i])) {
			delqa_start_list(priv, DELQA_XMTL, &priv->rings->tx[i]);
			return;
		}
	}
}

static void delqa_tx_add(struct delqa *priv, const void *buf, unsigned int len,
			 unsigned int bits)
{
	struct delqa_desc *desc = &priv->rings->tx[priv->tx_head];

	if (len & 1)
		bits |= DESC_LOW;
	delqa_desc_init(priv, desc, buf, bits | DESC_END);
	desc->words = cpu_to_le16(-DIV_ROUND_UP(len, 2));
	delqa_desc_valid(desc, true);
	priv->tx_head = NEXT(priv->tx_head);
}

static netdev_tx_t delqa_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct delqa *priv = netdev_priv(ndev);
	unsigned int len = skb->len;
	u8 *buf;

	if (unlikely(len > BUF_SIZE)) {
		ndev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	spin_lock(&priv->lock);
	buf = priv->rings->tx_buf[priv->tx_head];
	skb_copy_and_csum_dev(skb, buf);
	if (len < ETH_ZLEN) {
		memset(buf + len, 0, ETH_ZLEN - len);
		len = ETH_ZLEN;
	}
	skb_tx_timestamp(skb);
	delqa_tx_add(priv, buf, len, 0);

	/* One is kept for a setup frame. */
	if (delqa_tx_free(priv) < 2)
		netif_stop_queue(ndev);
	if (!netdev_xmit_more() || netif_queue_stopped(ndev))
		delqa_tx_kick(priv);
	spin_unlock(&priv->lock);

	dev_consume_skb_any(skb);
	return NETDEV_TX_OK;
}

/* Queues a setup frame with the addresses that we listen to. */
static void delqa_setup(struct delqa *priv)
{
	struct net_device *ndev = priv->ndev;
	unsigned int len = SETUP_SIZE, n = 0, i, k;
	const u8 *addrs[SETUP_ADDRS];
	struct netdev_hw_addr *ha;
	u8 *buf = priv->rings->setup;

	lockdep_assert_held(&priv->lock);
	if (priv->setup_busy) {
		priv->setup_again = true;
		return;
	}
	priv->setup_busy = true;
	priv->setup_again = false;

	addrs[n++] = ndev->dev_addr;
	addrs[n++] = ndev->broadcast;
	if (ndev->flags & IFF_PROMISC) {
		len += SETUP_PROMISC | SETUP_ALLMULTI;
	} else if (ndev->flags & IFF_ALLMULTI ||
		   netdev_mc_count(ndev) + netdev_uc_count(ndev) >
		   SETUP_ADDRS - n) {
		len += SETUP_ALLMULTI;
		if (netdev_uc_count(ndev))
			len += SETUP_PROMISC;
	} else {
		netdev_for_each_uc_addr(ha, ndev)
			addrs[n++] = ha->addr;
		netdev_for_each_mc_addr(ha, ndev)
			addrs[n++] = ha->addr;
	}
	while (n < SETUP_ADDRS)
		addrs[n++] = ndev->dev_addr;

	/*
	 * Two blocks of 8 by 8 bytes. An address is a column, from top to
	 * bottom. The first column and the last two rows are not used.
	 */
	memset(buf, 0, sizeof(priv->rings->setup));
	for (i = 0; i < SETUP_ADDRS; i++)
		for (k = 0; k < ETH_ALEN; k++)
			buf[i / 7 * 64 + k * 8 + i % 7 + 1] = addrs[i][k];

	delqa_tx_add(priv, buf, len, DESC_SETUP);
	delqa_tx_kick(priv);
}

static void delqa_set_rx_mode(struct net_device *ndev)
{
	struct delqa *priv = netdev_priv(ndev);

	/*
	 * IPv6 calls this without the RTNL, also while delqa_close() is at work.
	 * delqa_start() queues a setup frame anyway.
	 */
	spin_lock_bh(&priv->lock);
	if (priv->csr)
		delqa_setup(priv);
	spin_unlock_bh(&priv->lock);
}

static void delqa_setup_done(struct delqa *priv)
{
	priv->setup_busy = false;
	if (!(priv->csr & CSR_RE)) {
		/* The first one: now we know whom we listen to. */
		priv->csr |= CSR_RE;
		writew(priv->csr, priv->regs + DELQA_CSR);
	}
	if (priv->setup_again)
		delqa_setup(priv);
}

static void delqa_tx_status(struct delqa *priv, const struct delqa_desc *desc)
{
	struct net_device_stats *stats = &priv->ndev->stats;
	unsigned int status = le16_to_cpu(desc->status1);

	/* The field says 1 for one collision and 2 for more. */
	stats->collisions += (status & ST1_COLLISIONS) >> 4;
	if ((status & ST1_STATE) != ST1_ERROR) {
		stats->tx_packets++;
		stats->tx_bytes += -(s16)le16_to_cpu(desc->words) * 2 -
				   !!(le16_to_cpu(desc->bits) & DESC_LOW);
		return;
	}
	stats->tx_errors++;
	if (status & ST1_ABORT) {
		stats->tx_aborted_errors++;
		stats->collisions += 16;
	} else if (status & ST1_NO_CARRIER) {
		stats->tx_carrier_errors++;
	}
}

static void delqa_tx_done(struct delqa *priv)
{
	struct net_device *ndev = priv->ndev;

	spin_lock(&priv->lock);
	while (priv->tx_tail != priv->tx_head) {
		struct delqa_desc *desc = &priv->rings->tx[priv->tx_tail];

		if (delqa_desc_unused(desc))
			break;
		dma_rmb();
		delqa_desc_valid(desc, false);
		priv->tx_tail = NEXT(priv->tx_tail);
		if (le16_to_cpu(desc->bits) & DESC_SETUP)
			delqa_setup_done(priv);
		else
			delqa_tx_status(priv, desc);
	}
	if (priv->tx_tail != priv->tx_head)
		delqa_tx_kick(priv);
	if (netif_queue_stopped(ndev) && delqa_tx_free(priv) >= 4)
		netif_wake_queue(ndev);
	spin_unlock(&priv->lock);
}

/* ---- receiving ---- */

static void delqa_rx_frame(struct delqa *priv, unsigned int i)
{
	const struct delqa_desc *desc = &priv->rings->rx[i];
	unsigned int status1 = le16_to_cpu(desc->status1);
	unsigned int status2 = le16_to_cpu(desc->status2);
	struct net_device *ndev = priv->ndev;
	struct net_device_stats *stats = &ndev->stats;
	const u8 *buf = priv->rings->rx_buf[i];
	struct sk_buff *skb;
	unsigned int len;

	if (status1 & ST1_LOOPED)
		return;

	len = ((status1 & ST1_LENGTH) | (status2 & 0xff)) + ETH_ZLEN;
	if ((status1 & ST1_STATE) || len > BUF_SIZE) {
		stats->rx_errors++;
		if ((status1 & ST1_STATE) == ST1_NOT_LAST || len > BUF_SIZE ||
		    status1 & ST1_DISCARD)
			stats->rx_length_errors++;
		else if (status1 & ST1_FRAMING)
			stats->rx_frame_errors++;
		else if (status1 & ST1_CRC)
			stats->rx_crc_errors++;
		else if (status1 & ST1_OVERFLOW)
			stats->rx_fifo_errors++;
		return;
	}

	skb = napi_alloc_skb(&priv->napi, len);
	if (!skb) {
		stats->rx_dropped++;
		return;
	}
	skb_put_data(skb, buf, ETH_HLEN);
	skb->csum = csum_partial_copy_nocheck(buf + ETH_HLEN,
					      skb_put(skb, len - ETH_HLEN),
					      len - ETH_HLEN);
	skb->ip_summed = CHECKSUM_COMPLETE;
	skb->protocol = eth_type_trans(skb, ndev);
	stats->rx_packets++;
	stats->rx_bytes += len;
	napi_gro_receive(&priv->napi, skb);
}

static bool delqa_rx_pending(struct delqa *priv)
{
	const struct delqa_desc *desc = &priv->rings->rx[priv->rx_next];
	unsigned int status2;

	if (delqa_desc_unused(desc))
		return false;
	dma_rmb();
	/* The controller writes this word after the first. */
	status2 = le16_to_cpu(READ_ONCE(desc->status2));
	return (status2 & 0xff) == status2 >> 8;
}

static int delqa_rx(struct delqa *priv, int budget)
{
	struct delqa_desc *ring = priv->rings->rx;
	int work = 0;

again:
	while (work < budget && delqa_rx_pending(priv)) {
		unsigned int i = priv->rx_next;

		delqa_rx_frame(priv, i);
		/*
		 * This one becomes the invalid one, and the one before, which
		 * was that until now, is ready for a frame.
		 */
		delqa_desc_valid(&ring[i], false);
		ring[i].status1 = cpu_to_le16(ST1_UNUSED);
		ring[i].status2 = cpu_to_le16(ST2_UNUSED);
		delqa_desc_valid(&ring[PREV(i)], true);
		priv->rx_next = NEXT(i);
		work++;
	}
	if (work == budget)
		return work;

	mb();	/* as in delqa_tx_kick() */
	if (readw(priv->regs + DELQA_CSR) & CSR_RL) {
		/* It has stopped, but perhaps only after another frame. */
		if (delqa_rx_pending(priv))
			goto again;
		if (delqa_desc_unused(&ring[priv->rx_next]))
			delqa_start_list(priv, DELQA_RCLL, &ring[priv->rx_next]);
	}
	return work;
}

/* ---- interrupts ---- */

static irqreturn_t delqa_interrupt(int irq, void *data)
{
	struct delqa *priv = data;

	/*
	 * There are no more interrupts until delqa_poll() has cleared the bits
	 * that caused this one.
	 */
	napi_schedule(&priv->napi);
	return IRQ_HANDLED;
}

static int delqa_poll(struct napi_struct *napi, int budget)
{
	struct delqa *priv = container_of(napi, struct delqa, napi);
	unsigned int csr;
	int work;

	spin_lock(&priv->lock);
	csr = readw(priv->regs + DELQA_CSR);
	/* Writing XI clears NI too. */
	if (csr & (CSR_RI | CSR_XI))
		writew(priv->csr | (csr & (CSR_RI | CSR_XI)),
		       priv->regs + DELQA_CSR);
	spin_unlock(&priv->lock);

	if (unlikely(csr & CSR_NI)) {
		netdev_err(priv->ndev, "bad bus address, CSR %#06x\n", csr);
		schedule_work(&priv->reset_work);
		napi_complete(napi);
		return 0;
	}

	delqa_tx_done(priv);
	work = delqa_rx(priv, budget);
	if (work < budget)
		napi_complete_done(napi, work);
	return work;
}

static void delqa_timer(struct timer_list *timer)
{
	struct delqa *priv = timer_container_of(priv, timer, timer);

	napi_schedule(&priv->napi);
	mod_timer(&priv->timer, jiffies + HZ);
}

/* ---- starting and stopping ---- */

static void delqa_reset(struct delqa *priv)
{
	writew(CSR_SR, priv->regs + DELQA_CSR);
	udelay(10);
	writew(0, priv->regs + DELQA_CSR);
	msleep(20);
}

static void delqa_init_rings(struct delqa *priv)
{
	struct delqa_rings *rings = priv->rings;
	unsigned int i;

	for (i = 0; i < RING_SIZE; i++) {
		delqa_desc_init(priv, &rings->rx[i], rings->rx_buf[i],
				i < RING_SIZE - 1 ? DESC_VALID : 0);
		rings->rx[i].words = cpu_to_le16(-(BUF_SIZE / 2));
		delqa_desc_init(priv, &rings->tx[i], rings->tx_buf[i], 0);
	}
	delqa_desc_init(priv, &rings->rx[RING_SIZE], &rings->rx[0],
			DESC_VALID | DESC_CHAIN);
	delqa_desc_init(priv, &rings->tx[RING_SIZE], &rings->tx[0],
			DESC_VALID | DESC_CHAIN);
	priv->rx_next = 0;
	priv->tx_head = 0;
	priv->tx_tail = 0;
	priv->setup_busy = false;
	priv->setup_again = false;
}

static void delqa_start(struct delqa *priv)
{
	unsigned int var;

	delqa_reset(priv);
	/* The mode is for the switches on the board to choose. */
	var = readw(priv->regs + DELQA_VAR) & VAR_MODE;
	writew(var | priv->qdev->vector, priv->regs + DELQA_VAR);

	napi_enable(&priv->napi);

	spin_lock_bh(&priv->lock);
	delqa_init_rings(priv);
	priv->csr = CSR_IL | CSR_IE;
	writew(priv->csr, priv->regs + DELQA_CSR);
	delqa_start_list(priv, DELQA_RCLL, &priv->rings->rx[0]);
	delqa_setup(priv);
	spin_unlock_bh(&priv->lock);

	mod_timer(&priv->timer, jiffies + HZ);
	netif_start_queue(priv->ndev);
}

static void delqa_stop(struct delqa *priv)
{
	timer_delete_sync(&priv->timer);
	napi_disable(&priv->napi);
	/* Not before, as delqa_tx_done() wakes the queue. */
	netif_tx_disable(priv->ndev);

	spin_lock_bh(&priv->lock);
	priv->csr = 0;
	spin_unlock_bh(&priv->lock);
	delqa_reset(priv);
}

static void delqa_reset_work(struct work_struct *work)
{
	struct delqa *priv = container_of(work, struct delqa, reset_work);

	rtnl_lock();
	if (netif_running(priv->ndev)) {
		delqa_stop(priv);
		delqa_start(priv);
		netif_wake_queue(priv->ndev);
	}
	rtnl_unlock();
}

static void delqa_tx_timeout(struct net_device *ndev, unsigned int txqueue)
{
	struct delqa *priv = netdev_priv(ndev);

	netdev_err(ndev, "sending has stopped, CSR %#06x\n",
		   readw(priv->regs + DELQA_CSR));
	ndev->stats.tx_errors++;
	schedule_work(&priv->reset_work);
}

static void delqa_free_rings(struct delqa *priv)
{
	dma_free_coherent(&priv->qdev->dev, sizeof(*priv->rings), priv->rings,
			  priv->rings_dma);
	priv->rings = NULL;
}

static int delqa_open(struct net_device *ndev)
{
	struct delqa *priv = netdev_priv(ndev);
	int err;

	priv->rings = dma_alloc_coherent(&priv->qdev->dev, sizeof(*priv->rings),
					 &priv->rings_dma, GFP_KERNEL);
	if (!priv->rings)
		return -ENOMEM;
	err = request_irq(ndev->irq, delqa_interrupt, 0, ndev->name, priv);
	if (err) {
		delqa_free_rings(priv);
		return err;
	}
	delqa_start(priv);
	if (!(readw(priv->regs + DELQA_CSR) & CSR_OK))
		netdev_warn(ndev, "the transceiver has no power\n");
	return 0;
}

static int delqa_close(struct net_device *ndev)
{
	struct delqa *priv = netdev_priv(ndev);

	delqa_stop(priv);
	free_irq(ndev->irq, priv);
	delqa_free_rings(priv);
	return 0;
}

static const struct net_device_ops delqa_netdev_ops = {
	.ndo_open		= delqa_open,
	.ndo_stop		= delqa_close,
	.ndo_start_xmit		= delqa_xmit,
	.ndo_set_rx_mode	= delqa_set_rx_mode,
	.ndo_set_mac_address	= eth_mac_addr,
	.ndo_validate_addr	= eth_validate_addr,
	.ndo_tx_timeout		= delqa_tx_timeout,
};

static void delqa_get_drvinfo(struct net_device *ndev,
			      struct ethtool_drvinfo *info)
{
	struct delqa *priv = netdev_priv(ndev);

	strscpy(info->driver, "delqa");
	strscpy(info->bus_info, dev_name(&priv->qdev->dev));
}

static const struct ethtool_ops delqa_ethtool_ops = {
	.get_drvinfo	= delqa_get_drvinfo,
	.get_link	= ethtool_op_get_link,
};

static int delqa_probe(struct qbus_device *qdev)
{
	struct net_device *ndev;
	struct delqa *priv;
	u8 mac[ETH_ALEN];
	unsigned int var;
	int i, err;

	ndev = devm_alloc_etherdev(&qdev->dev, sizeof(*priv));
	if (!ndev)
		return -ENOMEM;
	SET_NETDEV_DEV(ndev, &qdev->dev);
	priv = netdev_priv(ndev);
	priv->ndev = ndev;
	priv->qdev = qdev;
	priv->regs = qdev->regs;
	spin_lock_init(&priv->lock);
	timer_setup(&priv->timer, delqa_timer, 0);
	INIT_WORK(&priv->reset_work, delqa_reset_work);

	delqa_reset(priv);
	var = readw(priv->regs + DELQA_VAR);
	writew(var | VAR_IDENT, priv->regs + DELQA_VAR);
	priv->is_delqa = readw(priv->regs + DELQA_VAR) & VAR_IDENT;
	writew(var & ~VAR_IDENT, priv->regs + DELQA_VAR);

	for (i = 0; i < ETH_ALEN; i++)
		mac[i] = readw(priv->regs + 2 * i) & 0xff;
	if (is_valid_ether_addr(mac)) {
		eth_hw_addr_set(ndev, mac);
	} else {
		dev_warn(&qdev->dev, "bad station address %pM\n", mac);
		eth_hw_addr_random(ndev);
	}

	ndev->irq = qdev->irq;
	ndev->netdev_ops = &delqa_netdev_ops;
	ndev->ethtool_ops = &delqa_ethtool_ops;
	ndev->watchdog_timeo = 5 * HZ;
	/* As delqa_xmit() copies, it can gather and checksum as well. */
	ndev->hw_features = NETIF_F_SG | NETIF_F_HW_CSUM;
	ndev->features = ndev->hw_features | NETIF_F_RXCSUM;
	ndev->priv_flags |= IFF_UNICAST_FLT;
	netif_napi_add_weight(ndev, &priv->napi, delqa_poll, RING_SIZE);

	qbus_set_drvdata(qdev, priv);
	err = register_netdev(ndev);
	if (err)
		return err;
	netdev_info(ndev, "%s, address %pM\n",
		    !priv->is_delqa ? "DEQNA" :
		    var & VAR_MODE ? "DELQA" : "DELQA in DEQNA mode",
		    ndev->dev_addr);
	return 0;
}

static void delqa_remove(struct qbus_device *qdev)
{
	struct delqa *priv = qbus_get_drvdata(qdev);

	unregister_netdev(priv->ndev);
	cancel_work_sync(&priv->reset_work);
}

static void delqa_shutdown(struct qbus_device *qdev)
{
	struct delqa *priv = qbus_get_drvdata(qdev);

	rtnl_lock();
	netif_device_detach(priv->ndev);
	if (netif_running(priv->ndev))
		dev_close(priv->ndev);
	rtnl_unlock();
}

static struct qbus_driver delqa_driver = {
	.type		= "delqa",
	.probe		= delqa_probe,
	.remove		= delqa_remove,
	.shutdown	= delqa_shutdown,
	.driver.name	= "delqa",
};
module_qbus_driver(delqa_driver);

MODULE_DESCRIPTION("DEC DELQA and DEQNA Ethernet");
MODULE_LICENSE("GPL");
MODULE_ALIAS("qbus:delqa");
