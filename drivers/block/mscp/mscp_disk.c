// SPDX-License-Identifier: GPL-2.0
/*
 * Disks on MSCP controllers: /dev/ra0 and so on.
 *
 * A controller has up to 14 commands at a time, for all of its units together,
 * and orders them as it likes. It takes one bus address and a byte count for
 * a transfer: the Q-bus map registers make the pages of a request contiguous.
 *
 * Bad blocks are the controller's business, and there is no write cache that
 * we would have to flush.
 *
 * What can go wrong, and what is done about it:
 * - A unit is no longer online: the drive was stopped, the disk was changed, or
 *   the controller has had a reset. A worker brings it online again, and then
 *   the requests are repeated. Not so if the disk can be removed: it may be
 *   another one now, and what belongs to the old one must not go there. All
 *   requests fail until everybody who had the disk open has closed it.
 * - The controller reports an error of its own or does not answer: a worker
 *   initialises it, and all requests are repeated.
 */
#include <linux/backing-dev.h>
#include <linux/blk-mq.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/idr.h>
#include <linux/module.h>
#include <linux/pagemap.h>
#include <linux/scatterlist.h>
#include <linux/string_helpers.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>

#include <asm/qbus.h>

#include "uqssp.h"

#define MSCP_MAX_SECTORS	256
#define MSCP_MAX_SEGMENTS	(MSCP_MAX_SECTORS / (PAGE_SIZE / 512) + 1)
#define MSCP_MAX_ERASE		2048
#define MSCP_MAX_RETRIES	5
#define MSCP_START_TRIES	6

/* How often to look after a command that takes long */
#define MSCP_POLL_SECONDS	2

/* Spinning up a big disk takes a while. */
#define MSCP_ONLINE_TIMEOUT	(120 * HZ)

struct mscp {
	struct uqssp		port;
	struct blk_mq_tag_set	tags;
	struct mutex		lock;		/* units, and their state */
	struct list_head	units;
	struct work_struct	scan_work;
	struct work_struct	reset_work;
	struct work_struct	done_work;
	struct list_head	done;		/* under port.lock */
	u32			ref;		/* under port.lock */
	struct scatterlist	*sg;		/* a list for each tag */
	bool			dying;		/* do not start it again */
};

struct mscp_unit {
	struct mscp		*ctlr;
	struct list_head	list;
	struct gendisk		*disk;
	struct work_struct	online_work;
	unsigned int		number;
	int			id;
	unsigned long		flags;
#define UNIT_LOST	0	/* online_work is to run, the queue is stopped */
#define UNIT_DOOR	1	/* the disk may be another one, whatever it says */
#define UNIT_STALE	2	/* changed while it was open */
	bool			online;		/* requests are welcome */
	bool			removable;
	int			error;		/* why it is not online */
	u32			serial;
};

struct mscp_request {
	struct list_head	list;
	u32			ref;
	u16			status;
	u8			retries;
	bool			again;
	unsigned int		waited;		/* seconds */
	int			nents;
};

static DEFINE_IDA(mscp_ida);

#define port_to_mscp(p)	container_of(p, struct mscp, port)

/* ---- units ---- */

/*
 * Brings a unit online. Returns true if what is there now is not the disk that
 * was there before; then the unit is not yet used.
 */
static bool mscp_online(struct mscp_unit *unit)
{
	struct mscp_msg msg = {
		.opcode	= MSCP_OP_ONLINE,
		.unit	= cpu_to_le16(unit->number),
	};
	struct gendisk *disk = unit->disk;
	unsigned int status, flags;
	bool changed;
	u32 serial;
	u64 size;

	lockdep_assert_held(&unit->ctlr->lock);

	unit->error = uqssp_exec(&unit->ctlr->port, &msg, MSCP_ONLINE_TIMEOUT);
	if (unit->error)
		return false;

	status = le16_to_cpu(msg.status);
	if (status & MSCP_ST_MASK) {
		if (status == MSCP_ST_NO_VOLUME) {
			unit->error = -ENOMEDIUM;
		} else {
			unit->error = -EIO;
			dev_warn(unit->ctlr->port.dev,
				 "%s: unit %u is not online, status %#06x\n",
				 disk->disk_name, unit->number, status);
		}
		changed = unit->removable && get_capacity(disk);
		if (changed)
			set_capacity_and_notify(disk, 0);
		return changed;
	}

	flags = le16_to_cpu(msg.info.flags);
	size = le32_to_cpu(msg.info.disk.size);
	serial = le32_to_cpu(msg.info.disk.serial);

	/* Floppy disks have no serial number. */
	changed = get_capacity(disk) &&
		  (get_capacity(disk) != size || unit->serial != serial ||
		   test_bit(UNIT_DOOR, &unit->flags));
	unit->removable = flags & MSCP_UF_REMOVABLE;
	unit->serial = serial;
	set_disk_ro(disk, (flags & MSCP_UF_WP) ||
			  (status & MSCP_ST_READ_ONLY_VOL));
	set_capacity_and_notify(disk, size);
	return changed;
}

static void mscp_online_work(struct work_struct *work)
{
	struct mscp_unit *unit = container_of(work, struct mscp_unit,
					      online_work);
	struct mscp *ctlr = unit->ctlr;
	bool changed;

	mutex_lock(&ctlr->lock);
	changed = mscp_online(unit);
	unit->online = !unit->error && !changed;
	if (changed && disk_openers(unit->disk))
		set_bit(UNIT_STALE, &unit->flags);
	clear_bit(UNIT_DOOR, &unit->flags);
	clear_bit(UNIT_LOST, &unit->flags);
	mutex_unlock(&ctlr->lock);
	blk_mq_unquiesce_queue(unit->disk->queue);

	/* What was meant for the old disk has to fail before we go on. */
	if (changed) {
		disk_force_media_change(unit->disk);
		unit->online = !unit->error;
	}
}

/* The unit has to be brought online again. No requests until then. */
static void mscp_unit_lost(struct mscp_unit *unit)
{
	if (test_and_set_bit(UNIT_LOST, &unit->flags))
		return;
	blk_mq_quiesce_queue_nowait(unit->disk->queue);
	schedule_work(&unit->online_work);
}

static int mscp_open(struct gendisk *disk, blk_mode_t mode)
{
	struct mscp_unit *unit = disk->private_data;

	if (!disk_openers(disk))
		clear_bit(UNIT_STALE, &unit->flags);
	if (test_bit(UNIT_STALE, &unit->flags))
		return -ENOMEDIUM;

	/* The controller does not always notice that there is a disk now. */
	if (!unit->online) {
		mscp_unit_lost(unit);
		flush_work(&unit->online_work);
	}
	return mode & BLK_OPEN_NDELAY ? 0 : unit->error;
}

static const struct block_device_operations mscp_fops = {
	.owner	= THIS_MODULE,
	.open	= mscp_open,
};

/* ---- requests ---- */

/*
 * The lists are not part of struct mscp_request, because the I/O scheduler has
 * many more requests than there are tags. A request has a tag from before
 * mscp_queue_rq() until it is requeued or ended, and is unmapped before that.
 */
static struct scatterlist *mscp_sg(struct mscp *ctlr, struct request *rq)
{
	return ctlr->sg + rq->tag * MSCP_MAX_SEGMENTS;
}

static void mscp_unmap(struct mscp *ctlr, struct request *rq)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);

	if (req->nents)
		dma_unmap_sg(ctlr->port.dev, mscp_sg(ctlr, rq), req->nents,
			     rq_dma_dir(rq));
	req->nents = 0;
}

static blk_status_t mscp_map(struct mscp *ctlr, struct request *rq)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);
	struct scatterlist *sg = mscp_sg(ctlr, rq);
	int nents, count;

	req->nents = 0;
	if (!blk_rq_nr_phys_segments(rq) || req_op(rq) == REQ_OP_WRITE_ZEROES)
		return BLK_STS_OK;

	nents = blk_rq_map_sg(rq, sg);
	count = dma_map_sg(ctlr->port.dev, sg, nents, rq_dma_dir(rq));
	if (!count)
		return BLK_STS_RESOURCE;
	req->nents = nents;

	/* The limits of the queue ensure this. */
	if (WARN_ON_ONCE(count != 1)) {
		mscp_unmap(ctlr, rq);
		return BLK_STS_IOERR;
	}
	return BLK_STS_OK;
}

static blk_status_t mscp_queue_rq(struct blk_mq_hw_ctx *hctx,
				  const struct blk_mq_queue_data *bd)
{
	struct request *rq = bd->rq;
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);
	struct mscp_unit *unit = rq->q->queuedata;
	struct mscp *ctlr = unit->ctlr;
	struct mscp_msg *cmd;
	unsigned long flags;
	blk_status_t err;
	u8 opcode;

	switch (req_op(rq)) {
	case REQ_OP_READ:
		opcode = MSCP_OP_READ;
		break;
	case REQ_OP_WRITE:
		opcode = MSCP_OP_WRITE;
		break;
	case REQ_OP_WRITE_ZEROES:
		opcode = MSCP_OP_ERASE;
		break;
	default:
		return BLK_STS_NOTSUPP;
	}
	if (test_bit(UNIT_STALE, &unit->flags) ||
	    (!unit->online && !test_bit(UNIT_LOST, &unit->flags)))
		return BLK_STS_OFFLINE;

	err = mscp_map(ctlr, rq);
	if (err)
		return err;

	cmd = uqssp_cmd_begin(&ctlr->port, false, &flags);
	if (!cmd) {
		mscp_unmap(ctlr, rq);
		return BLK_STS_RESOURCE;
	}
	blk_mq_start_request(rq);

	/* The tag, and a number that makes the reference unique */
	ctlr->ref = (ctlr->ref + 0x100) & ~UQSSP_REF_EXEC;
	req->ref = ctlr->ref | rq->tag;
	req->again = false;
	req->waited = 0;

	cmd->ref = cpu_to_le32(req->ref);
	cmd->unit = cpu_to_le16(unit->number);
	cmd->opcode = opcode;
	cmd->xfer.count = cpu_to_le32(blk_rq_bytes(rq));
	if (req->nents)
		cmd->xfer.buffer = cpu_to_le32(sg_dma_address(mscp_sg(ctlr, rq)));
	cmd->xfer.lbn = cpu_to_le32(blk_rq_pos(rq));
	uqssp_cmd_end(&ctlr->port, flags, bd->last);
	return BLK_STS_OK;
}

static void mscp_commit_rqs(struct blk_mq_hw_ctx *hctx)
{
	struct mscp *ctlr = hctx->queue->tag_set->driver_data;

	uqssp_kick(&ctlr->port);
}

/* The answer to a command. Interrupts are off, so the rest is done later. */
static void mscp_end(struct uqssp *port, const struct mscp_msg *msg)
{
	struct mscp *ctlr = port_to_mscp(port);
	u32 ref = le32_to_cpu(msg->ref);
	struct mscp_request *req;
	struct request *rq;

	rq = blk_mq_tag_to_rq(ctlr->tags.tags[0], ref & 0xff);
	req = rq ? blk_mq_rq_to_pdu(rq) : NULL;
	if (!rq || !blk_mq_request_started(rq) || req->ref != ref ||
	    !list_empty(&req->list)) {
		dev_err_ratelimited(port->dev, "answer to no command, %#x\n",
				    ref);
		return;
	}

	req->status = le16_to_cpu(msg->status);
	list_add_tail(&req->list, &ctlr->done);
	queue_work(system_bh_wq, &ctlr->done_work);
}

static void mscp_done_work(struct work_struct *work)
{
	struct mscp *ctlr = container_of(work, struct mscp, done_work);
	struct mscp_request *req, *next;
	LIST_HEAD(done);

	spin_lock_irq(&ctlr->port.lock);
	list_splice_init(&ctlr->done, &done);
	spin_unlock_irq(&ctlr->port.lock);

	list_for_each_entry_safe(req, next, &done, list) {
		list_del_init(&req->list);
		blk_mq_complete_request(blk_mq_rq_from_pdu(req));
	}
}

static blk_status_t mscp_status(struct request *rq)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);
	struct mscp_unit *unit = rq->q->queuedata;

	switch (req->status & MSCP_ST_MASK) {
	case MSCP_ST_SUCCESS:
		return BLK_STS_OK;

	case MSCP_ST_OFFLINE:
	case MSCP_ST_AVAILABLE:
		if (unit->removable)
			set_bit(UNIT_DOOR, &unit->flags);
		mscp_unit_lost(unit);
		req->again = !unit->removable;
		return BLK_STS_OFFLINE;

	case MSCP_ST_COMMAND:
		if (req_op(rq) == REQ_OP_WRITE_ZEROES) {
			blk_queue_disable_write_zeroes(rq->q);
			return BLK_STS_NOTSUPP;
		}
		return BLK_STS_IOERR;

	case MSCP_ST_ABORTED:
	case MSCP_ST_HOST_BUFFER:
	case MSCP_ST_CONTROLLER:
	case MSCP_ST_DRIVE:
		req->again = true;
		return BLK_STS_IOERR;

	case MSCP_ST_DATA:
	case MSCP_ST_MEDIA_FORMAT:
		return BLK_STS_MEDIUM;

	default:
		return BLK_STS_IOERR;
	}
}

static void mscp_complete(struct request *rq)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);
	struct mscp_unit *unit = rq->q->queuedata;
	blk_status_t err;

	mscp_unmap(unit->ctlr, rq);

	/* Without an answer, after a reset of the controller */
	if (req->again)
		err = BLK_STS_IOERR;
	else
		err = mscp_status(rq);

	if (err && req->again && req->retries < MSCP_MAX_RETRIES &&
	    !blk_queue_dying(rq->q)) {
		req->retries++;
		blk_mq_requeue_request(rq, true);
		return;
	}
	if (err && err != BLK_STS_NOTSUPP)
		dev_err_ratelimited(unit->ctlr->port.dev,
				    "%s: error at block %llu, status %#06x\n",
				    unit->disk->disk_name,
				    (u64)blk_rq_pos(rq), req->status);
	req->retries = 0;
	blk_mq_end_request(rq, err);
}

static enum blk_eh_timer_return mscp_timeout(struct request *rq)
{
	struct mscp_unit *unit = rq->q->queuedata;
	struct mscp *ctlr = unit->ctlr;
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);
	unsigned long flags;
	bool answered;

	/*
	 * This finds out if the controller has failed or if we have only
	 * missed an interrupt. If it is neither, wait some more.
	 */
	if (!uqssp_poll(&ctlr->port))
		return BLK_EH_RESET_TIMER;
	spin_lock_irqsave(&ctlr->port.lock, flags);
	answered = !list_empty(&req->list) || blk_mq_request_completed(rq);
	spin_unlock_irqrestore(&ctlr->port.lock, flags);
	req->waited += MSCP_POLL_SECONDS;
	if (!answered && req->waited >= max(30U, 2 * ctlr->port.timeout)) {
		dev_err(ctlr->port.dev, "%s: no answer to a command\n",
			unit->disk->disk_name);
		schedule_work(&ctlr->reset_work);
	}
	return BLK_EH_RESET_TIMER;
}

static int mscp_init_request(struct blk_mq_tag_set *set, struct request *rq,
			     unsigned int hctx_idx, unsigned int numa_node)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);

	INIT_LIST_HEAD(&req->list);
	req->ref = 0;
	req->retries = 0;
	return 0;
}

static const struct blk_mq_ops mscp_mq_ops = {
	.queue_rq	= mscp_queue_rq,
	.commit_rqs	= mscp_commit_rqs,
	.complete	= mscp_complete,
	.timeout	= mscp_timeout,
	.init_request	= mscp_init_request,
};

/* ---- finding units ---- */

static int mscp_add_unit(struct mscp *ctlr, unsigned int number,
			 const struct mscp_msg *msg)
{
	struct queue_limits lim = {
		.features		= BLK_FEAT_ROTATIONAL,
		.max_hw_sectors		= MSCP_MAX_SECTORS,
		.max_segments		= MSCP_MAX_SEGMENTS,
		.max_write_zeroes_sectors = MSCP_MAX_ERASE,
		/* so that every request has one bus address */
		.virt_boundary_mask	= dma_get_merge_boundary(ctlr->port.dev),
	};
	u32 max = ctlr->port.max_count / 512;
	struct mscp_unit *unit;
	struct gendisk *disk;
	char name[8], size[16];
	int err;

	if (max >= PAGE_SIZE / 512) {
		lim.max_hw_sectors = min(lim.max_hw_sectors, max);
		lim.max_write_zeroes_sectors =
			min(lim.max_write_zeroes_sectors, max);
	}

	unit = kzalloc(sizeof(*unit), GFP_KERNEL);
	if (!unit)
		return -ENOMEM;
	unit->ctlr = ctlr;
	unit->number = number;
	unit->removable = le16_to_cpu(msg->info.flags) & MSCP_UF_REMOVABLE;
	INIT_WORK(&unit->online_work, mscp_online_work);

	/* The unit number, or the next that another controller has not taken */
	unit->id = ida_alloc_min(&mscp_ida, number, GFP_KERNEL);
	if (unit->id < 0) {
		err = unit->id;
		goto free_unit;
	}

	disk = blk_mq_alloc_disk(&ctlr->tags, &lim, unit);
	if (IS_ERR(disk)) {
		err = PTR_ERR(disk);
		goto free_id;
	}
	unit->disk = disk;
	disk->fops = &mscp_fops;
	disk->private_data = unit;
	if (unit->removable)
		disk->flags |= GENHD_FL_REMOVABLE;
	snprintf(disk->disk_name, DISK_NAME_LEN, "ra%d", unit->id);

	mscp_online(unit);
	unit->online = !unit->error;
	string_get_size(get_capacity(disk), 512, STRING_UNITS_10, size,
			sizeof(size));
	dev_info(ctlr->port.dev, "%s: unit %u, %s, %s%s\n", disk->disk_name,
		 number, mscp_media_name(le32_to_cpu(msg->info.media), name),
		 unit->online ? size : "not online",
		 get_disk_ro(disk) ? ", read-only" : "");

	/* Opening the disk to read its partition table takes the lock. */
	list_add_tail(&unit->list, &ctlr->units);
	mutex_unlock(&ctlr->lock);
	err = device_add_disk(ctlr->port.dev, disk, NULL);
	/*
	 * The block layer reads ahead twice the largest request, 256 KB. That is
	 * no faster, and throws more out of a small memory. Do it before the lock
	 * is taken, and only if the value is still that one: programs know of the
	 * disk by now, and may set their own.
	 */
	if (!err && disk->bdi->ra_pages == 2 * disk->bdi->io_pages)
		WRITE_ONCE(disk->bdi->ra_pages, VM_READAHEAD_PAGES);
	mutex_lock(&ctlr->lock);
	if (!err)
		return 0;

	list_del(&unit->list);
	mutex_unlock(&ctlr->lock);
	cancel_work_sync(&unit->online_work);
	mutex_lock(&ctlr->lock);
	put_disk(disk);
free_id:
	ida_free(&mscp_ida, unit->id);
free_unit:
	kfree(unit);
	return err;
}

static struct mscp_unit *mscp_find_unit(struct mscp *ctlr, unsigned int number)
{
	struct mscp_unit *unit;

	list_for_each_entry(unit, &ctlr->units, list)
		if (unit->number == number)
			return unit;
	return NULL;
}

/* Asks for all units, adds new ones, and brings online what is available. */
static void mscp_scan(struct mscp *ctlr)
{
	unsigned int number, status;
	struct mscp_unit *unit;
	struct mscp_msg msg;

	mutex_lock(&ctlr->lock);
	for (number = 0; !READ_ONCE(ctlr->dying) &&
	     uqssp_next_unit(&ctlr->port, number, &msg); number++) {
		number = le16_to_cpu(msg.unit);
		status = le16_to_cpu(msg.status);
		unit = mscp_find_unit(ctlr, number);
		if (!unit) {
			mscp_add_unit(ctlr, number, &msg);
		} else if ((status & MSCP_ST_MASK) == MSCP_ST_AVAILABLE) {
			if (unit->removable)
				set_bit(UNIT_DOOR, &unit->flags);
			mscp_unit_lost(unit);
		}
	}
	mutex_unlock(&ctlr->lock);
}

static void mscp_scan_work(struct work_struct *work)
{
	mscp_scan(container_of(work, struct mscp, scan_work));
}

static void mscp_attention(struct uqssp *port, const struct mscp_msg *msg)
{
	struct mscp *ctlr = port_to_mscp(port);

	if (msg->opcode == MSCP_OP_NOW_AVAILABLE && !ctlr->dying)
		schedule_work(&ctlr->scan_work);
	else if (msg->opcode == MSCP_OP_DUPLICATE_UNIT)
		dev_err(port->dev, "there are two drives with number %u\n",
			le16_to_cpu(msg->unit));
}

/* ---- the controller ---- */

static bool mscp_cancel(struct request *rq, void *data)
{
	struct mscp_request *req = blk_mq_rq_to_pdu(rq);

	if (blk_mq_request_started(rq) && !blk_mq_request_completed(rq)) {
		req->again = true;
		req->status = 0;
		blk_mq_complete_request(rq);
	}
	return true;
}

static void mscp_reset_work(struct work_struct *work)
{
	struct mscp *ctlr = container_of(work, struct mscp, reset_work);
	struct mscp_unit *unit;
	int err, try;

	mutex_lock(&ctlr->lock);
	uqssp_stop(&ctlr->port);
	if (!ctlr->tags.tags)
		goto unlock;		/* mscp_probe() has failed */

	/* First the requests that have an answer, then the rest */
	blk_mq_quiesce_tagset(&ctlr->tags);
	flush_work(&ctlr->done_work);
	blk_mq_tagset_busy_iter(&ctlr->tags, mscp_cancel, NULL);
	blk_mq_tagset_wait_completed_request(&ctlr->tags);

	/* The system may live on these disks, so do not give up soon. */
	for (try = 0; try < MSCP_START_TRIES; try++) {
		err = ctlr->dying ? -ENODEV : uqssp_start(&ctlr->port);
		if (!err || ctlr->dying)
			break;
		msleep(1000 * try);
	}
	list_for_each_entry(unit, &ctlr->units, list) {
		if (!err) {
			mscp_unit_lost(unit);
		} else {
			unit->online = false;
			unit->error = err;
		}
	}
	blk_mq_unquiesce_tagset(&ctlr->tags);
	mutex_unlock(&ctlr->lock);
	if (!err)
		return;

	/* A file system waits for its requests here: now they can fail. */
	dev_err(ctlr->port.dev, "controller is not working: %d\n", err);
	list_for_each_entry(unit, &ctlr->units, list)
		blk_mark_disk_dead(unit->disk);
	return;
unlock:
	mutex_unlock(&ctlr->lock);
}

static void mscp_failed(struct uqssp *port)
{
	schedule_work(&port_to_mscp(port)->reset_work);
}

static const struct uqssp_ops mscp_port_ops = {
	.end		= mscp_end,
	.attention	= mscp_attention,
	.failed		= mscp_failed,
};

static int mscp_probe(struct qbus_device *qdev)
{
	struct mscp *ctlr;
	unsigned int i;
	int err;

	ctlr = kzalloc(sizeof(*ctlr), GFP_KERNEL);
	if (!ctlr)
		return -ENOMEM;
	mutex_init(&ctlr->lock);
	INIT_LIST_HEAD(&ctlr->units);
	INIT_LIST_HEAD(&ctlr->done);
	INIT_WORK(&ctlr->scan_work, mscp_scan_work);
	INIT_WORK(&ctlr->reset_work, mscp_reset_work);
	INIT_WORK(&ctlr->done_work, mscp_done_work);
	dma_set_max_seg_size(&qdev->dev, MSCP_MAX_SECTORS * 512);

	err = uqssp_init(&ctlr->port, qdev, &mscp_port_ops, UQSSP_CONN_DISK);
	if (err)
		goto free;
	/* A reset has to wait until we are done. */
	mutex_lock(&ctlr->lock);
	err = uqssp_start(&ctlr->port);
	if (err)
		goto exit_port;

	ctlr->tags.ops = &mscp_mq_ops;
	ctlr->tags.nr_hw_queues = 1;
	/* One credit is for immediate commands. */
	ctlr->tags.queue_depth = clamp(ctlr->port.credits - 1, 1, 14);
	ctlr->tags.numa_node = NUMA_NO_NODE;
	ctlr->tags.cmd_size = sizeof(struct mscp_request);
	ctlr->tags.timeout = MSCP_POLL_SECONDS * HZ;
	ctlr->tags.driver_data = ctlr;

	ctlr->sg = vmalloc_array(ctlr->tags.queue_depth * MSCP_MAX_SEGMENTS,
				 sizeof(*ctlr->sg));
	if (!ctlr->sg) {
		err = -ENOMEM;
		goto stop_port;
	}
	for (i = 0; i < ctlr->tags.queue_depth; i++)
		sg_init_table(ctlr->sg + i * MSCP_MAX_SEGMENTS,
			      MSCP_MAX_SEGMENTS);

	err = blk_mq_alloc_tag_set(&ctlr->tags);
	if (err)
		goto free_sg;

	mutex_unlock(&ctlr->lock);
	qbus_set_drvdata(qdev, ctlr);
	/* Now and not in a worker, for a root file system without rootwait */
	mscp_scan(ctlr);
	return 0;

free_sg:
	vfree(ctlr->sg);
stop_port:
	uqssp_stop(&ctlr->port);
exit_port:
	mutex_unlock(&ctlr->lock);
	cancel_work_sync(&ctlr->reset_work);
	uqssp_exit(&ctlr->port);
free:
	kfree(ctlr);
	return err;
}

/* After this the port does nothing any more, and is not started again. */
static void mscp_stop(struct mscp *ctlr)
{
	mutex_lock(&ctlr->lock);
	ctlr->dying = true;
	uqssp_shutdown(&ctlr->port);
	mutex_unlock(&ctlr->lock);
	cancel_work_sync(&ctlr->scan_work);
	cancel_work_sync(&ctlr->reset_work);
	flush_work(&ctlr->done_work);
}

static void mscp_remove(struct qbus_device *qdev)
{
	struct mscp *ctlr = qbus_get_drvdata(qdev);
	struct mscp_unit *unit, *next;

	ctlr->dying = true;
	cancel_work_sync(&ctlr->scan_work);

	list_for_each_entry(unit, &ctlr->units, list) {
		del_gendisk(unit->disk);
		cancel_work_sync(&unit->online_work);
	}
	mscp_stop(ctlr);
	uqssp_exit(&ctlr->port);

	list_for_each_entry_safe(unit, next, &ctlr->units, list) {
		put_disk(unit->disk);
		ida_free(&mscp_ida, unit->id);
		kfree(unit);
	}
	blk_mq_free_tag_set(&ctlr->tags);
	vfree(ctlr->sg);
	kfree(ctlr);
}

static void mscp_shutdown(struct qbus_device *qdev)
{
	struct mscp *ctlr = qbus_get_drvdata(qdev);

	blk_mq_quiesce_tagset(&ctlr->tags);
	mscp_stop(ctlr);
}

static struct qbus_driver mscp_driver = {
	.type		= "mscp",
	.probe		= mscp_probe,
	.remove		= mscp_remove,
	.shutdown	= mscp_shutdown,
	.driver.name	= "mscp",
};
module_qbus_driver(mscp_driver);

MODULE_DESCRIPTION("Disks on DEC MSCP controllers");
MODULE_LICENSE("GPL");
MODULE_ALIAS("qbus:mscp");
