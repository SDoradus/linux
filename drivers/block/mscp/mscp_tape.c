// SPDX-License-Identifier: GPL-2.0
/*
 * Tapes on TMSCP controllers: /dev/mt0, which is rewound on close, and
 * /dev/nmt0, which is not.
 *
 * To programs they are like the SCSI tapes of the st driver:
 * - A write() makes one record and a read() returns one, or part of one: then
 *   it fails with ENOMEM, and the rest of the record is lost. With a block size
 *   set by MTSETBLK, reads and writes are for any number of such records.
 * - A read() at a tape mark returns 0. The next one reads on after the mark.
 * - The first write() after the end of tape marker fails with ENOSPC. Those
 *   after it work for as long as there is tape, to write what a volume ends
 *   with.
 * - After writing, close() writes two tape marks, the end of the tape by
 *   convention, and goes back over the second: more files may follow.
 *
 * All commands are synchronous. A TK50 will not stream like that.
 */
#include <linux/cdev.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/module.h>
#include <linux/mtio.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include <asm/qbus.h>

#include "uqssp.h"

#define TAPE_UNITS		16
#define TAPE_MINORS		(2 * TAPE_UNITS)	/* odd: no rewinding */
#define TAPE_MAX_RECORD		SZ_128K

/* A TK50 needs minutes for things that are not even errors. */
#define TAPE_IO_TIMEOUT		(900 * HZ)
#define TAPE_LONG_TIMEOUT	(14000 * HZ)

struct tape_ctlr {
	struct uqssp		port;
	struct mutex		lock;		/* starting the port */
	struct list_head	units;
};

struct tape_unit {
	struct tape_ctlr	*ctlr;
	struct list_head	list;
	unsigned int		number;
	int			id;
	struct mutex		lock;
	bool			open;

	bool			online;
	bool			read_only;
	u32			max_record;
	u32			block_size;	/* 0: whatever is asked for */

	bool			writing;	/* no tape mark yet after data */
	bool			at_mark;	/* read() has to return 0 */
	bool			at_end;		/* nothing is recorded here */
	enum { EOT_NO, EOT_SEEN, EOT_TOLD } eot;

	int			file;		/* -1 if not known */
	int			block;
	u32			position;	/* in records and marks */

	void			*buf;
	size_t			buf_size;
	struct page		**pages;
};

static dev_t tape_devt;
static struct cdev tape_cdev;
static const struct class tape_class = { .name = "tape" };
static DEFINE_IDR(tape_idr);
static DEFINE_MUTEX(tape_idr_lock);

#define port_to_tape(p)	container_of(p, struct tape_ctlr, port)

/* ---- commands ---- */

/*
 * Carries out a command that may move the tape, and keeps track of what the
 * answer says about it. Returns the status, or a negative error.
 */
static int tape_command(struct tape_unit *unit, struct mscp_msg *msg,
			unsigned long timeout)
{
	int status, err;
	u8 flags;

	msg->unit = cpu_to_le16(unit->number);
	/*
	 * After a tape mark, for example, the controller wants to know that
	 * the host has seen it before it goes on.
	 */
	msg->modifiers |= cpu_to_le16(MSCP_MD_CLEAR_EXCEPTION);
	err = uqssp_exec(&unit->ctlr->port, msg, timeout);
	if (err) {
		unit->online = false;
		return err;
	}

	status = le16_to_cpu(msg->status);
	flags = msg->flags;
	switch (status & MSCP_ST_MASK) {
	case MSCP_ST_OFFLINE:
	case MSCP_ST_AVAILABLE:
		dev_warn(unit->ctlr->port.dev, "mt%d: went offline\n",
			 unit->id);
		unit->online = false;
		break;
	case MSCP_ST_SUCCESS:
	case MSCP_ST_BOT:
	case MSCP_ST_TAPE_MARK:
	case MSCP_ST_TRUNCATED:
	case MSCP_ST_LEOT:
	case MSCP_ST_PROTECTED:
		break;
	default:
		if (status == MSCP_ST_LONG_GAP)
			break;
		dev_err_ratelimited(unit->ctlr->port.dev,
				    "mt%d: command %u failed, status %#06x, flags %#04x\n",
				    unit->id, msg->opcode & ~MSCP_OP_END,
				    status, flags);
		if (flags & MSCP_EF_POSITION_LOST) {
			unit->file = -1;
			unit->block = -1;
		}
		break;
	}
	return status;
}

static void tape_at_start(struct tape_unit *unit)
{
	unit->file = 0;
	unit->block = 0;
	unit->position = 0;
	unit->eot = EOT_NO;
	unit->at_mark = false;
	unit->at_end = false;
	unit->writing = false;
}

/* Moves the tape. The answer is in msg. Returns the status or an error. */
static int tape_reposition(struct tape_unit *unit, struct mscp_msg *msg,
			   unsigned int modifiers, u32 records, u32 marks)
{
	int status;

	memset(msg, 0, sizeof(*msg));
	msg->opcode = MSCP_OP_REPOSITION;
	msg->modifiers = cpu_to_le16(modifiers);
	msg->pos.records = cpu_to_le32(records);
	msg->pos.marks = cpu_to_le32(marks);
	status = tape_command(unit, msg, TAPE_LONG_TIMEOUT);
	if (status >= 0)
		unit->position = le32_to_cpu(msg->pos.position);
	return status;
}

static int tape_error(int status)
{
	if (status < 0)
		return status;
	switch (status & MSCP_ST_MASK) {
	case MSCP_ST_SUCCESS:
		return 0;
	case MSCP_ST_PROTECTED:
		return -EROFS;
	case MSCP_ST_OFFLINE:
		return status == MSCP_ST_NO_VOLUME ? -ENOMEDIUM : -EIO;
	default:
		return -EIO;
	}
}

static int tape_rewind(struct tape_unit *unit)
{
	struct mscp_msg msg;
	int err;

	err = tape_error(tape_reposition(unit, &msg, MSCP_MD_REWIND, 0, 0));
	if (!err)
		tape_at_start(unit);
	return err;
}

/* Goes over tape marks. The tape stops after the last one. */
static int tape_skip_marks(struct tape_unit *unit, unsigned int count,
			   bool reverse)
{
	unsigned int done;
	struct mscp_msg msg;
	int status;

	if (!count)
		return 0;
	status = tape_reposition(unit, &msg, reverse ? MSCP_MD_REVERSE : 0, 0,
				 count);
	if (status < 0)
		return status;
	if (reverse && (status & MSCP_ST_MASK) == MSCP_ST_BOT) {
		tape_at_start(unit);
		return -EIO;
	}
	unit->at_end = status == MSCP_ST_LONG_GAP;
	done = min(le32_to_cpu(msg.pos.marks), count);
	if (unit->file >= 0) {
		unit->file += reverse ? -(int)done : (int)done;
		unit->block = reverse || done < count ? -1 : 0;
	}
	return tape_error(status);
}

static int tape_skip_records(struct tape_unit *unit, unsigned int count,
			     bool reverse)
{
	unsigned int done;
	struct mscp_msg msg;
	int status;

	if (!count)
		return 0;
	status = tape_reposition(unit, &msg, reverse ? MSCP_MD_REVERSE : 0,
				 count, 0);
	if (status < 0)
		return status;
	unit->at_end = status == MSCP_ST_LONG_GAP;
	done = min(le32_to_cpu(msg.pos.records), count);
	switch (status & MSCP_ST_MASK) {
	case MSCP_ST_BOT:
		tape_at_start(unit);
		break;
	case MSCP_ST_TAPE_MARK:
		if (unit->file >= 0) {
			unit->file += reverse ? -1 : 1;
			unit->block = reverse ? -1 : 0;
		}
		break;
	case MSCP_ST_SUCCESS:
		if (unit->block >= 0)
			unit->block += reverse ? -(int)done : (int)done;
		break;
	default:
		unit->block = -1;
		break;
	}
	return tape_error(status);
}

/* Goes to where the next file is to be written. */
static int tape_skip_to_end(struct tape_unit *unit)
{
	struct mscp_msg msg;
	int status, marks;

	status = tape_reposition(unit, &msg, MSCP_MD_DETECT_LEOT, 0, INT_MAX);
	if (status < 0)
		return status;
	marks = le32_to_cpu(msg.pos.marks);
	if (status == MSCP_ST_LONG_GAP) {
		/*
		 * There is only one mark at the end, or none. We are somewhere
		 * after what was recorded last, so go back to that.
		 */
		status = tape_reposition(unit, &msg,
					 MSCP_MD_OBJECTS | MSCP_MD_REVERSE,
					 1, 0);
		if (!status)
			status = tape_reposition(unit, &msg, MSCP_MD_OBJECTS,
						 1, 0);
		else if (status > 0 &&
			 (status & MSCP_ST_MASK) == MSCP_ST_BOT)
			status = 0;	/* an empty tape */
	} else if ((status & MSCP_ST_MASK) == MSCP_ST_LEOT) {
		status = 0;
	}
	if (status)
		return tape_error(status);
	if (unit->file >= 0)
		unit->file += marks;
	unit->block = unit->position ? -1 : 0;
	unit->at_end = true;
	return 0;
}

static int tape_seek(struct tape_unit *unit, u32 position)
{
	struct mscp_msg msg;
	int err;

	err = tape_error(tape_reposition(unit, &msg,
					 MSCP_MD_REWIND | MSCP_MD_OBJECTS,
					 position, 0));
	position = unit->position;
	tape_at_start(unit);
	if (position) {
		unit->position = position;
		unit->file = -1;
		unit->block = -1;
	}
	return err;
}

static int tape_write_marks(struct tape_unit *unit, unsigned int count)
{
	struct mscp_msg msg;
	int status;

	while (count--) {
		memset(&msg, 0, sizeof(msg));
		msg.opcode = MSCP_OP_TAPE_MARK;
		status = tape_command(unit, &msg, TAPE_IO_TIMEOUT);
		if (status)
			return tape_error(status);
		unit->position = le32_to_cpu(msg.xfer.position);
		unit->at_end = true;
		unit->writing = false;
		if (unit->file >= 0)
			unit->file++;
		unit->block = 0;
		if (msg.flags & MSCP_EF_EOT && unit->eot == EOT_NO)
			unit->eot = EOT_SEEN;
	}
	return 0;
}

static int tape_erase(struct tape_unit *unit)
{
	struct mscp_msg msg = { .opcode = MSCP_OP_ERASE };
	int err;

	err = tape_error(tape_command(unit, &msg, TAPE_LONG_TIMEOUT));
	if (!err)
		err = tape_rewind(unit);
	return err;
}

static int tape_unload(struct tape_unit *unit)
{
	struct mscp_msg msg = {
		.opcode		= MSCP_OP_AVAILABLE,
		.modifiers	= cpu_to_le16(MSCP_MD_UNLOAD),
	};
	int err;

	err = tape_error(tape_command(unit, &msg, TAPE_LONG_TIMEOUT));
	unit->online = false;
	return err;
}

static int tape_online(struct tape_unit *unit)
{
	struct mscp_msg msg = {
		.opcode	= MSCP_OP_ONLINE,
		.unit	= cpu_to_le16(unit->number),
	};
	int status, err;

	err = uqssp_exec(&unit->ctlr->port, &msg, TAPE_IO_TIMEOUT);
	if (err)
		return err;
	status = le16_to_cpu(msg.status);
	if (status & MSCP_ST_MASK) {
		unit->online = false;
		if (status != MSCP_ST_NO_VOLUME)
			dev_err(unit->ctlr->port.dev,
				"mt%d: not online, status %#06x\n", unit->id,
				status);
		return tape_error(status);
	}
	unit->read_only = le16_to_cpu(msg.info.flags) & MSCP_UF_WP;
	unit->max_record = le32_to_cpu(msg.info.tape.max_record);
	if (!unit->max_record || unit->max_record > TAPE_MAX_RECORD)
		unit->max_record = TAPE_MAX_RECORD;

	/*
	 * If the unit was not online, the tape is at its start now. If the
	 * controller has more to say than we know, there was another tape.
	 */
	if (!unit->online || !(status & MSCP_ST_ALREADY)) {
		unit->online = true;
		return tape_rewind(unit);
	}
	return 0;
}

/* ---- data ---- */

static void tape_free_buffer(struct tape_unit *unit)
{
	vfree(unit->buf);
	kfree(unit->pages);
	unit->buf = NULL;
	unit->pages = NULL;
	unit->buf_size = 0;
}

static int tape_get_buffer(struct tape_unit *unit, size_t size)
{
	unsigned int i, n = DIV_ROUND_UP(size, PAGE_SIZE);

	if (size <= unit->buf_size)
		return 0;
	tape_free_buffer(unit);
	unit->buf = vmalloc(n * PAGE_SIZE);
	unit->pages = kmalloc_array(n, sizeof(*unit->pages), GFP_KERNEL);
	if (!unit->buf || !unit->pages) {
		tape_free_buffer(unit);
		return -ENOMEM;
	}
	for (i = 0; i < n; i++)
		unit->pages[i] = vmalloc_to_page(unit->buf + i * PAGE_SIZE);
	unit->buf_size = n * PAGE_SIZE;
	return 0;
}

/* Reads or writes one record. Returns the status or an error. */
static int tape_transfer(struct tape_unit *unit, u8 opcode, u32 count,
			 struct mscp_msg *msg)
{
	enum dma_data_direction dir = opcode == MSCP_OP_READ ? DMA_FROM_DEVICE :
							       DMA_TO_DEVICE;
	struct device *dev = unit->ctlr->port.dev;
	struct sg_table sgt;
	int status, err;

	err = sg_alloc_table_from_pages(&sgt, unit->pages,
					DIV_ROUND_UP(count, PAGE_SIZE), 0,
					count, GFP_KERNEL);
	if (err)
		return err;
	err = dma_map_sgtable(dev, &sgt, dir, 0);
	if (err)
		goto free;
	/* Whole pages always come together to one bus address. */
	if (WARN_ON_ONCE(sgt.nents != 1)) {
		status = -EIO;
		goto unmap;
	}

	memset(msg, 0, sizeof(*msg));
	msg->opcode = opcode;
	msg->xfer.count = cpu_to_le32(count);
	msg->xfer.buffer = cpu_to_le32(sg_dma_address(sgt.sgl));
	status = tape_command(unit, msg, TAPE_IO_TIMEOUT);
	if (status >= 0)
		unit->position = le32_to_cpu(msg->xfer.position);
unmap:
	dma_unmap_sgtable(dev, &sgt, dir, 0);
	err = status;
free:
	sg_free_table(&sgt);
	return err;
}

/*
 * Reads a record into the buffer. Returns its length, 0 at a tape mark or at
 * the end of what is recorded, or an error.
 */
static ssize_t tape_read_record(struct tape_unit *unit, u32 size)
{
	struct mscp_msg msg;
	int status;

	if (unit->at_mark) {
		unit->at_mark = false;
		return 0;
	}
	/* The first time this was an end of file. */
	if (unit->at_end)
		return -EIO;

	status = tape_transfer(unit, MSCP_OP_READ, size, &msg);
	if (status < 0)
		return status;
	switch (status & MSCP_ST_MASK) {
	case MSCP_ST_SUCCESS:
	case MSCP_ST_TRUNCATED:
		if (unit->block >= 0)
			unit->block++;
		if (status)
			return -ENOMEM;
		return min(le32_to_cpu(msg.xfer.count), size);
	case MSCP_ST_TAPE_MARK:
		if (unit->file >= 0)
			unit->file++;
		unit->block = 0;
		return 0;
	}
	if (status == MSCP_ST_LONG_GAP) {
		unit->at_end = true;
		return 0;
	}
	/* A bad record: the tape is behind it. */
	if (unit->block >= 0)
		unit->block++;
	return tape_error(status);
}

static ssize_t tape_read(struct file *file, char __user *ubuf, size_t count,
			 loff_t *ppos)
{
	struct tape_unit *unit = file->private_data;
	size_t size, done = 0;
	ssize_t ret;

	if (mutex_lock_interruptible(&unit->lock))
		return -ERESTARTSYS;
	ret = -EIO;
	if (!unit->online)
		goto out;
	/* What was written needs an end before the tape is used otherwise. */
	if (unit->writing) {
		ret = tape_write_marks(unit, 1);
		if (ret)
			goto out;
	}
	ret = -EINVAL;
	if (unit->block_size && count % unit->block_size)
		goto out;
	ret = 0;
	if (!count)
		goto out;

	size = unit->block_size ?: min_t(size_t, count, unit->max_record);
	ret = tape_get_buffer(unit, size);
	if (ret)
		goto out;

	do {
		ret = tape_read_record(unit, size);
		if (ret == 0 && done)
			unit->at_mark = true;	/* for the next read() */
		if (ret <= 0)
			break;
		if (unit->block_size && ret != size) {
			ret = -EIO;
			break;
		}
		if (copy_to_user(ubuf + done, unit->buf, ret)) {
			ret = -EFAULT;
			break;
		}
		done += ret;
	} while (unit->block_size && done < count && !signal_pending(current));
	if (done)
		ret = done;
out:
	mutex_unlock(&unit->lock);
	return ret;
}

static ssize_t tape_write(struct file *file, const char __user *ubuf,
			  size_t count, loff_t *ppos)
{
	struct tape_unit *unit = file->private_data;
	struct mscp_msg msg;
	size_t size, done = 0;
	ssize_t ret;
	int status;

	if (mutex_lock_interruptible(&unit->lock))
		return -ERESTARTSYS;
	ret = -EIO;
	if (!unit->online)
		goto out;
	ret = -EROFS;
	if (unit->read_only)
		goto out;
	ret = -EINVAL;
	size = unit->block_size ?: count;
	if (size > unit->max_record || (size && count % size))
		goto out;
	ret = 0;
	if (!count)
		goto out;
	ret = tape_get_buffer(unit, size);
	if (ret)
		goto out;
	unit->at_mark = false;

	do {
		if (unit->eot == EOT_SEEN) {
			unit->eot = EOT_TOLD;
			ret = -ENOSPC;
			break;
		}
		if (copy_from_user(unit->buf, ubuf + done, size)) {
			ret = -EFAULT;
			break;
		}
		status = tape_transfer(unit, MSCP_OP_WRITE, size, &msg);
		if (status) {
			ret = tape_error(status);
			if (ret == -EIO && unit->eot != EOT_NO)
				ret = -ENOSPC;
			break;
		}
		done += size;
		unit->writing = true;
		unit->at_end = true;
		if (unit->block >= 0)
			unit->block++;
		if (msg.flags & MSCP_EF_EOT && unit->eot == EOT_NO)
			unit->eot = EOT_SEEN;
	} while (done < count && !signal_pending(current));
	if (done)
		ret = done;
out:
	mutex_unlock(&unit->lock);
	return ret;
}

/* ---- control ---- */

static int tape_operation(struct tape_unit *unit, int op, int count)
{
	int err;

	if (count < 0)
		return -EINVAL;

	/* These do not need a tape, or do not move it. */
	switch (op) {
	case MTNOP:
	case MTRESET:
		return 0;
	case MTSETBLK:
		if (count > unit->max_record)
			return -EINVAL;
		unit->block_size = count;
		return 0;
	case MTLOAD:
		return tape_online(unit);
	}
	if (!unit->online)
		return -EIO;

	switch (op) {
	case MTWEOF:
	case MTWEOFI:
		if (unit->read_only)
			return -EROFS;
		unit->at_mark = false;
		return tape_write_marks(unit, count);
	case MTFSF:
	case MTFSFM:
	case MTBSF:
	case MTBSFM:
	case MTFSR:
	case MTBSR:
	case MTREW:
	case MTOFFL:
	case MTUNLOAD:
	case MTEOM:
	case MTERASE:
	case MTSEEK:
		break;
	default:
		return -EINVAL;
	}

	/* What was written needs an end before the tape moves elsewhere. */
	if (unit->writing) {
		err = tape_write_marks(unit, 1);
		if (err)
			return err;
	}
	unit->at_mark = false;
	unit->at_end = false;
	if (op != MTFSF && op != MTFSFM && op != MTFSR && op != MTEOM)
		unit->eot = EOT_NO;

	switch (op) {
	case MTFSF:
		return tape_skip_marks(unit, count, false);
	case MTFSFM:
		err = tape_skip_marks(unit, count, false);
		return err ?: tape_skip_marks(unit, 1, true);
	case MTBSF:
		return tape_skip_marks(unit, count, true);
	case MTBSFM:
		err = tape_skip_marks(unit, count, true);
		return err ?: tape_skip_marks(unit, 1, false);
	case MTFSR:
		return tape_skip_records(unit, count, false);
	case MTBSR:
		return tape_skip_records(unit, count, true);
	case MTREW:
		return tape_rewind(unit);
	case MTOFFL:
	case MTUNLOAD:
		return tape_unload(unit);
	case MTEOM:
		return tape_skip_to_end(unit);
	case MTERASE:
		return unit->read_only ? -EROFS : tape_erase(unit);
	case MTSEEK:
		return tape_seek(unit, count);
	}
	return -EINVAL;
}

static void tape_get_status(struct tape_unit *unit, struct mtget *get)
{
	memset(get, 0, sizeof(*get));
	get->mt_type = MT_ISUNKNOWN;
	get->mt_dsreg = unit->block_size;
	get->mt_fileno = unit->file;
	get->mt_blkno = unit->block;
	if (!unit->online) {
		get->mt_fileno = -1;
		get->mt_blkno = -1;
		get->mt_gstat = GMT_DR_OPEN(~0);
		return;
	}
	get->mt_gstat = GMT_ONLINE(~0);
	if (!unit->position)
		get->mt_gstat |= GMT_BOT(~0);
	else if (unit->file > 0 && !unit->block)
		get->mt_gstat |= GMT_EOF(~0);
	if (unit->at_end)
		get->mt_gstat |= GMT_EOD(~0);
	if (unit->eot != EOT_NO)
		get->mt_gstat |= GMT_EOT(~0);
	if (unit->read_only)
		get->mt_gstat |= GMT_WR_PROT(~0);
}

static long tape_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tape_unit *unit = file->private_data;
	void __user *user = (void __user *)arg;
	struct mtget get;
	struct mtpos pos;
	struct mtop op;
	long ret;

	if (mutex_lock_interruptible(&unit->lock))
		return -ERESTARTSYS;
	switch (cmd) {
	case MTIOCTOP:
		ret = -EFAULT;
		if (!copy_from_user(&op, user, sizeof(op)))
			ret = tape_operation(unit, op.mt_op, op.mt_count);
		break;
	case MTIOCGET:
		tape_get_status(unit, &get);
		ret = copy_to_user(user, &get, sizeof(get)) ? -EFAULT : 0;
		break;
	case MTIOCPOS:
		ret = -EIO;
		if (!unit->online)
			break;
		pos.mt_blkno = unit->position;
		ret = copy_to_user(user, &pos, sizeof(pos)) ? -EFAULT : 0;
		break;
	default:
		ret = -ENOTTY;
		break;
	}
	mutex_unlock(&unit->lock);
	return ret;
}

static int tape_open(struct inode *inode, struct file *file)
{
	struct tape_ctlr *ctlr;
	struct tape_unit *unit;
	int err = 0;

	mutex_lock(&tape_idr_lock);
	unit = idr_find(&tape_idr, iminor(inode) / 2);
	mutex_unlock(&tape_idr_lock);
	if (!unit)
		return -ENXIO;
	ctlr = unit->ctlr;

	if (mutex_lock_interruptible(&unit->lock))
		return -ERESTARTSYS;
	if (unit->open) {
		err = -EBUSY;
		goto out;
	}

	mutex_lock(&ctlr->lock);
	if (!ctlr->port.up) {
		uqssp_stop(&ctlr->port);
		err = uqssp_start(&ctlr->port);
	}
	mutex_unlock(&ctlr->lock);

	if (!err)
		err = tape_online(unit);
	if (!err && file->f_mode & FMODE_WRITE && unit->read_only)
		err = -EROFS;
	if (err && err != -EROFS && file->f_flags & O_NONBLOCK)
		err = 0;
	if (err)
		goto out;
	unit->open = true;
	unit->writing = false;
	unit->at_end = false;
	file->private_data = unit;
	stream_open(inode, file);
out:
	mutex_unlock(&unit->lock);
	return err;
}

/* On close, where errors can still be told */
static int tape_flush(struct file *file, fl_owner_t id)
{
	struct tape_unit *unit = file->private_data;
	bool rewind = !(iminor(file_inode(file)) & 1);
	int err = 0;

	if (file_count(file) > 1)
		return 0;

	mutex_lock(&unit->lock);
	if (unit->online && unit->writing) {
		err = tape_write_marks(unit, 2);
		if (!err && !rewind)
			err = tape_skip_marks(unit, 1, true);
		/* We know the number of the file: nothing is in it yet. */
		if (!err && !rewind) {
			unit->block = 0;
			unit->at_end = true;
		}
	}
	mutex_unlock(&unit->lock);
	return err;
}

static int tape_release(struct inode *inode, struct file *file)
{
	struct tape_unit *unit = file->private_data;

	mutex_lock(&unit->lock);
	if (unit->online && !(iminor(inode) & 1) && unit->position)
		tape_rewind(unit);
	unit->writing = false;
	tape_free_buffer(unit);
	unit->open = false;
	mutex_unlock(&unit->lock);
	return 0;
}

static const struct file_operations tape_fops = {
	.owner		= THIS_MODULE,
	.open		= tape_open,
	.flush		= tape_flush,
	.release	= tape_release,
	.read		= tape_read,
	.write		= tape_write,
	.unlocked_ioctl	= tape_ioctl,
	.llseek		= noop_llseek,
};

/* ---- controllers and units ---- */

static int tape_add_unit(struct tape_ctlr *ctlr, unsigned int number,
			 const struct mscp_msg *msg)
{
	struct device *dev = ctlr->port.dev;
	struct tape_unit *unit;
	char name[8];

	unit = kzalloc(sizeof(*unit), GFP_KERNEL);
	if (!unit)
		return -ENOMEM;
	unit->ctlr = ctlr;
	unit->number = number;
	unit->max_record = TAPE_MAX_RECORD;
	mutex_init(&unit->lock);

	mutex_lock(&tape_idr_lock);
	unit->id = idr_alloc(&tape_idr, unit, number, TAPE_UNITS, GFP_KERNEL);
	if (unit->id < 0)
		unit->id = idr_alloc(&tape_idr, unit, 0, TAPE_UNITS, GFP_KERNEL);
	mutex_unlock(&tape_idr_lock);
	if (unit->id < 0) {
		kfree(unit);
		return -ENOSPC;
	}
	list_add_tail(&unit->list, &ctlr->units);

	device_create(&tape_class, dev, tape_devt + 2 * unit->id, unit, "mt%d",
		      unit->id);
	device_create(&tape_class, dev, tape_devt + 2 * unit->id + 1, unit,
		      "nmt%d", unit->id);
	dev_info(dev, "mt%d: unit %u, %s\n", unit->id, number,
		 mscp_media_name(le32_to_cpu(msg->info.media), name));
	return 0;
}

/*
 * Nothing but messages: a unit has a new tape. That is found out when it is
 * opened, because it is no longer online then.
 */
static void tape_attention(struct uqssp *port, const struct mscp_msg *msg)
{
	dev_dbg(port->dev, "attention %u from unit %u\n", msg->opcode,
		le16_to_cpu(msg->unit));
}

static void tape_end(struct uqssp *port, const struct mscp_msg *msg)
{
	dev_err_ratelimited(port->dev, "answer to no command, %#x\n",
			    le32_to_cpu(msg->ref));
}

/* The next tape_open() starts the controller again. */
static void tape_failed(struct uqssp *port)
{
}

static const struct uqssp_ops tape_port_ops = {
	.end		= tape_end,
	.attention	= tape_attention,
	.failed		= tape_failed,
};

static int tape_probe(struct qbus_device *qdev)
{
	struct tape_ctlr *ctlr;
	struct mscp_msg msg;
	unsigned int number;
	int err;

	ctlr = kzalloc(sizeof(*ctlr), GFP_KERNEL);
	if (!ctlr)
		return -ENOMEM;
	mutex_init(&ctlr->lock);
	INIT_LIST_HEAD(&ctlr->units);
	dma_set_max_seg_size(&qdev->dev, TAPE_MAX_RECORD);

	err = uqssp_init(&ctlr->port, qdev, &tape_port_ops, UQSSP_CONN_TAPE);
	if (err)
		goto free;
	err = uqssp_start(&ctlr->port);
	if (err)
		goto exit_port;
	qbus_set_drvdata(qdev, ctlr);

	for (number = 0; uqssp_next_unit(&ctlr->port, number, &msg); number++) {
		number = le16_to_cpu(msg.unit);
		tape_add_unit(ctlr, number, &msg);
	}
	return 0;

exit_port:
	uqssp_exit(&ctlr->port);
free:
	kfree(ctlr);
	return err;
}

/* Only when the module goes, so no unit is open. */
static void tape_remove(struct qbus_device *qdev)
{
	struct tape_ctlr *ctlr = qbus_get_drvdata(qdev);
	struct tape_unit *unit, *next;

	uqssp_shutdown(&ctlr->port);
	uqssp_exit(&ctlr->port);
	list_for_each_entry_safe(unit, next, &ctlr->units, list) {
		device_destroy(&tape_class, tape_devt + 2 * unit->id);
		device_destroy(&tape_class, tape_devt + 2 * unit->id + 1);
		mutex_lock(&tape_idr_lock);
		idr_remove(&tape_idr, unit->id);
		mutex_unlock(&tape_idr_lock);
		kfree(unit);
	}
	kfree(ctlr);
}

static void tape_shutdown(struct qbus_device *qdev)
{
	struct tape_ctlr *ctlr = qbus_get_drvdata(qdev);

	uqssp_shutdown(&ctlr->port);
}

static struct qbus_driver tape_driver = {
	.type		= "tmscp",
	.probe		= tape_probe,
	.remove		= tape_remove,
	.shutdown	= tape_shutdown,
	.driver		= {
		.name			= "tmscp",
		.suppress_bind_attrs	= true,
	},
};

static int __init tape_init(void)
{
	int err;

	err = class_register(&tape_class);
	if (err)
		return err;
	err = alloc_chrdev_region(&tape_devt, 0, TAPE_MINORS, "tmscp");
	if (err)
		goto unregister_class;
	cdev_init(&tape_cdev, &tape_fops);
	tape_cdev.owner = THIS_MODULE;
	err = cdev_add(&tape_cdev, tape_devt, TAPE_MINORS);
	if (err)
		goto unregister_region;
	err = qbus_register_driver(&tape_driver);
	if (err)
		goto delete_cdev;
	return 0;

delete_cdev:
	cdev_del(&tape_cdev);
unregister_region:
	unregister_chrdev_region(tape_devt, TAPE_MINORS);
unregister_class:
	class_unregister(&tape_class);
	return err;
}
module_init(tape_init);

static void __exit tape_exit(void)
{
	qbus_unregister_driver(&tape_driver);
	cdev_del(&tape_cdev);
	unregister_chrdev_region(tape_devt, TAPE_MINORS);
	class_unregister(&tape_class);
	idr_destroy(&tape_idr);
}
module_exit(tape_exit);

MODULE_DESCRIPTION("Tapes on DEC TMSCP controllers");
MODULE_LICENSE("GPL");
MODULE_ALIAS("qbus:tmscp");
