// SPDX-License-Identifier: GPL-2.0
/*
 * UQSSP, the Unibus/Q-bus Storage Systems Port.
 *
 * Disk controllers (UDA50, KDA50, RQDX3) and tape controllers (TUK50, TQK50,
 * TQK70) all have the same two registers. The first, IP, starts the
 * initialisation when written, and makes the controller look for commands when
 * read. The second, SA, leads through four steps of initialisation, and shows
 * a code after a fatal error. Messages travel through two rings of descriptors
 * in our memory, one for commands and one for responses. Each descriptor points
 * to a packet and has a bit that says whose it is.
 *
 * How many commands a controller takes is counted in credits, which come
 * with its responses. The last credit is for "immediate" commands only: those
 * that the controller answers without waiting for a drive.
 *
 * References: UDA50 Unibus Port Description, AA-L621A-TK, and the MSCP
 * specification.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/ktime.h>
#include <linux/module.h>

#include <asm/qbus.h>

#include "uqssp.h"

/* Registers */
#define UQSSP_IP	0
#define UQSSP_SA	2

#define SA_ERROR	0x8000
#define SA_STEP4	0x4000
#define SA_STEP3	0x2000
#define SA_STEP2	0x1000
#define SA_STEP1	0x0800
#define SA_STEPS	(SA_STEP1 | SA_STEP2 | SA_STEP3 | SA_STEP4)
#define SA_CODE		0x07ff

#define STEP1_VALID	0x8000		/* what we answer in step 1 */
#define STEP4_LAST_FAIL	0x0002		/* and in step 4 */
#define STEP4_GO	0x0001

/* Each step may take this long */
#define STEP_TIMEOUT_US	(10 * USEC_PER_SEC)

/* Rings. All of it fits in one page. */
#define RING_BITS	4
#define RING_SIZE	(1 << RING_BITS)
#define RSP_LEN		124		/* bytes of text; at least 60 */

#define DESC_OWN	0x80000000	/* the controller's */
#define DESC_FLAG	0x40000000	/* interrupt when done */

struct uqssp_envelope {
	__le16	len;			/* bytes of text */
	u8	credits;		/* type in the high half */
	u8	connection;
};

/* Types of messages */
#define TYPE_SEQUENTIAL	0
#define TYPE_DATAGRAM	1		/* error log */
#define TYPE_CREDITS	2

struct uqssp_rsp {
	struct uqssp_envelope	env;
	union {
		struct mscp_msg	msg;
		u8		text[RSP_LEN];
	};
};

struct uqssp_cmd {
	struct uqssp_envelope	env;
	struct mscp_msg		msg;
};

struct uqssp_comm {
	/* The controller sets these to say why it interrupts. */
	__le16			reserved;
	__le16			purge;
	__le16			cmd_int;
	__le16			rsp_int;
	/* The ring base address points here. */
	__le32			rsp_desc[RING_SIZE];
	__le32			cmd_desc[RING_SIZE];
	struct uqssp_rsp	rsp[RING_SIZE];
	struct uqssp_cmd	cmd[RING_SIZE];
};

static_assert(sizeof(struct uqssp_envelope) == 4);
static_assert(sizeof(struct uqssp_rsp) == 128);
static_assert(sizeof(struct uqssp_cmd) == 64);
static_assert(offsetof(struct uqssp_comm, rsp_desc) == 8);
static_assert(offsetof(struct uqssp_comm, cmd_desc) == 8 + 4 * RING_SIZE);
static_assert(sizeof(struct uqssp_comm) <= 4096);

static u32 rsp_desc(struct uqssp *port, unsigned int i)
{
	return (u32)port->comm_dma + offsetof(struct uqssp_comm, rsp[i].msg);
}

static u32 cmd_desc(struct uqssp *port, unsigned int i)
{
	return (u32)port->comm_dma + offsetof(struct uqssp_comm, cmd[i].msg);
}

/* ---- failure ---- */

/*
 * We do not talk to the controller any more. That does not mean that it has
 * stopped: until uqssp_stop() it may still transfer data for its commands.
 */
static void uqssp_fail(struct uqssp *port)
{
	lockdep_assert_held(&port->lock);
	port->up = false;
	/* uqssp_exec() has to stop the controller before it returns. */
	if (port->exec_msg)
		complete(&port->exec_done);
	/* While it starts, uqssp_start() takes care of errors. */
	if (port->started)
		port->ops->failed(port);
}

static void uqssp_check_sa(struct uqssp *port)
{
	unsigned int sa = readw(port->regs + UQSSP_SA);

	if (!port->up || !(sa & (SA_ERROR | SA_STEP1)))
		return;
	if (sa & SA_ERROR)
		dev_err(port->dev, "controller failed with error %u\n",
			sa & SA_CODE);
	else
		dev_err(port->dev, "controller was reset, SA %#06x\n", sa);
	uqssp_fail(port);
}

static void __uqssp_stop(struct uqssp *port)
{
	unsigned long flags;
	unsigned int sa;

	lockdep_assert_held(&port->stop_lock);
	spin_lock_irqsave(&port->lock, flags);
	port->up = false;
	port->started = false;
	spin_unlock_irqrestore(&port->lock, flags);

	/* This starts an initialisation, which then waits for us. */
	writew(0, port->regs + UQSSP_IP);
	if (read_poll_timeout(readw, sa, sa & (SA_STEP1 | SA_ERROR), 100,
			      STEP_TIMEOUT_US, false, port->regs + UQSSP_SA))
		dev_err(port->dev, "controller does not stop, SA %#06x\n", sa);

	/* Only now the command of uqssp_exec() is over. */
	spin_lock_irqsave(&port->lock, flags);
	if (port->exec_msg) {
		port->exec_msg = NULL;
		port->exec_err = -EIO;
		complete(&port->exec_done);
	}
	spin_unlock_irqrestore(&port->lock, flags);
}

/* ---- commands ---- */

/**
 * uqssp_cmd_begin - get a packet for a command
 * @port: the port
 * @immediate: the command is an immediate one, which may use the last credit
 * @flags: for uqssp_cmd_end()
 *
 * Returns the packet, all zeros, with the port locked, or NULL if no command
 * can be sent now. Fill it in and call uqssp_cmd_end().
 */
struct mscp_msg *uqssp_cmd_begin(struct uqssp *port, bool immediate,
				 unsigned long *flags)
{
	struct uqssp_comm *comm = port->comm;
	unsigned int i;

	spin_lock_irqsave(&port->lock, *flags);
	i = port->cmd_next;
	if (!port->up || port->credits < (immediate ? 1 : 2) ||
	    le32_to_cpu(READ_ONCE(comm->cmd_desc[i])) & DESC_OWN) {
		spin_unlock_irqrestore(&port->lock, *flags);
		return NULL;
	}
	memset(&comm->cmd[i].msg, 0, sizeof(comm->cmd[i].msg));
	return &comm->cmd[i].msg;
}
EXPORT_SYMBOL_GPL(uqssp_cmd_begin);

/**
 * uqssp_kick - make the controller look for commands
 * @port: the port
 */
void uqssp_kick(struct uqssp *port)
{
	readw(port->regs + UQSSP_IP);
}
EXPORT_SYMBOL_GPL(uqssp_kick);

/**
 * uqssp_cmd_end - send the command
 * @port: the port
 * @flags: from uqssp_cmd_begin()
 * @kick: false if more commands follow, the last of them with true
 */
void uqssp_cmd_end(struct uqssp *port, unsigned long flags, bool kick)
{
	struct uqssp_comm *comm = port->comm;
	unsigned int i = port->cmd_next;

	port->cmd_next = (i + 1) % RING_SIZE;
	port->credits--;
	port->active++;

	comm->cmd[i].env.len = cpu_to_le16(MSCP_CMD_LEN);
	comm->cmd[i].env.credits = TYPE_SEQUENTIAL << 4;
	comm->cmd[i].env.connection = port->connection;
	/* The packet must be complete when the controller sees it. */
	dma_wmb();
	WRITE_ONCE(comm->cmd_desc[i], cpu_to_le32(cmd_desc(port, i) | DESC_OWN));
	if (kick) {
		dma_wmb();
		uqssp_kick(port);
	}
	spin_unlock_irqrestore(&port->lock, flags);
}
EXPORT_SYMBOL_GPL(uqssp_cmd_end);

/**
 * uqssp_exec - carry out a command and wait for the answer
 * @port: the port
 * @msg: the command, except for the reference number; then the answer
 * @timeout: in jiffies
 *
 * Returns 0 if there is an answer, whose status may still be an error. A
 * controller that does not answer in time has failed.
 *
 * Without an answer, the controller has been stopped when this returns. So the
 * caller can always unmap the buffer of the command.
 */
int uqssp_exec(struct uqssp *port, struct mscp_msg *msg, unsigned long timeout)
{
	unsigned long end = jiffies + timeout, wait = HZ / 20, flags;
	u8 cmd_op = msg->opcode;
	bool immediate = cmd_op <= MSCP_OP_SET_CTLR;
	struct mscp_msg *cmd;
	int err = 0;

	mutex_lock(&port->exec_lock);
	reinit_completion(&port->exec_done);

	while (!(cmd = uqssp_cmd_begin(port, immediate, &flags))) {
		if (!READ_ONCE(port->up)) {
			err = -EIO;
			goto out;
		}
		if (time_after(jiffies, end)) {
			err = -ETIMEDOUT;
			goto out;
		}
		msleep(10);
	}
	port->exec_ref = (port->exec_ref + 1) | UQSSP_REF_EXEC;
	port->exec_msg = msg;
	msg->ref = cpu_to_le32(port->exec_ref);
	memcpy(cmd, msg, MSCP_CMD_LEN);
	uqssp_cmd_end(port, flags, true);

	/* A dead controller does not always interrupt, so ask it. */
	while (!wait_for_completion_timeout(&port->exec_done, wait)) {
		wait = min(2 * wait, 2UL * HZ);
		if (!uqssp_poll(port) || time_after_eq(jiffies, end))
			break;
	}

	spin_lock_irqsave(&port->lock, flags);
	if (!port->exec_msg) {
		err = port->exec_err;
	} else if (port->up) {
		dev_err(port->dev, "no answer to command %u\n", cmd_op);
		uqssp_fail(port);
		err = -ETIMEDOUT;
	} else {
		err = -EIO;
	}
	spin_unlock_irqrestore(&port->lock, flags);

	if (err) {
		/* If somebody else has stopped it, it may be running again. */
		mutex_lock(&port->stop_lock);
		if (READ_ONCE(port->exec_msg))
			__uqssp_stop(port);
		mutex_unlock(&port->stop_lock);
	}
out:
	mutex_unlock(&port->exec_lock);
	return err;
}
EXPORT_SYMBOL_GPL(uqssp_exec);

/**
 * uqssp_next_unit - find the units of a controller
 * @port: the port
 * @number: the lowest unit number that is of interest
 * @msg: returns the answer to GET UNIT STATUS
 *
 * Returns false if there are no more units.
 */
bool uqssp_next_unit(struct uqssp *port, unsigned int number,
		     struct mscp_msg *msg)
{
	if (number > U16_MAX)
		return false;
	memset(msg, 0, sizeof(*msg));
	msg->opcode = MSCP_OP_GET_UNIT;
	msg->modifiers = cpu_to_le16(MSCP_MD_NEXT_UNIT);
	msg->unit = cpu_to_le16(number);
	if (uqssp_exec(port, msg, 30 * HZ))
		return false;
	/* After the last unit comes unit 0, which need not exist. */
	return le16_to_cpu(msg->unit) >= number &&
	       le16_to_cpu(msg->status) != MSCP_ST_UNKNOWN_UNIT;
}
EXPORT_SYMBOL_GPL(uqssp_next_unit);

/* ---- responses ---- */

static void uqssp_error_log(struct uqssp *port, const struct uqssp_rsp *rsp)
{
	unsigned int len = min_t(unsigned int, le16_to_cpu(rsp->env.len),
				 RSP_LEN);
	unsigned int format = rsp->msg.opcode;
	unsigned int event = le16_to_cpu(rsp->msg.status);

	if (!printk_ratelimit())
		return;
	dev_warn(port->dev,
		 "error log: unit %u, format %u, flags %#04x, event %#06x (code %u, subcode %u)\n",
		 le16_to_cpu(rsp->msg.unit), format, rsp->msg.flags, event,
		 event & MSCP_ST_MASK, event >> 5);
	/* What follows the common part depends on the format. */
	if (len > 12)
		dev_warn(port->dev, "error log: %*ph\n",
			 min_t(int, len - 12, 64), rsp->text + 12);
}

static void uqssp_response(struct uqssp *port, const struct uqssp_rsp *rsp)
{
	const struct mscp_msg *msg = &rsp->msg;

	switch (rsp->env.credits >> 4) {
	case TYPE_SEQUENTIAL:
		port->credits += rsp->env.credits & 15;
		if (!(msg->opcode & MSCP_OP_END)) {
			port->ops->attention(port, msg);
			break;
		}
		port->active--;
		if (!(le32_to_cpu(msg->ref) & UQSSP_REF_EXEC)) {
			port->ops->end(port, msg);
		} else if (port->exec_msg &&
			   le32_to_cpu(msg->ref) == port->exec_ref) {
			memcpy(port->exec_msg, msg, sizeof(*msg));
			port->exec_msg = NULL;
			port->exec_err = 0;
			complete(&port->exec_done);
		}
		break;
	case TYPE_DATAGRAM:
		uqssp_error_log(port, rsp);
		break;
	case TYPE_CREDITS:
		port->credits += rsp->env.credits & 15;
		break;
	default:
		dev_warn_ratelimited(port->dev, "message of unknown type %u\n",
				     rsp->env.credits >> 4);
		break;
	}
}

/* Takes all responses there are. Returns how many. */
static int uqssp_responses(struct uqssp *port)
{
	struct uqssp_comm *comm = port->comm;
	int count = 0;

	while (port->up) {
		unsigned int i = port->rsp_next;

		if (le32_to_cpu(READ_ONCE(comm->rsp_desc[i])) & DESC_OWN)
			break;
		dma_rmb();
		uqssp_response(port, &comm->rsp[i]);

		/*
		 * Give the packet back. The controller interrupts when it
		 * fills one after having found all of them empty, so look at
		 * the next one only after that.
		 */
		comm->rsp[i].env.len = cpu_to_le16(RSP_LEN);
		dma_wmb();
		WRITE_ONCE(comm->rsp_desc[i],
			   cpu_to_le32(rsp_desc(port, i) | DESC_OWN | DESC_FLAG));
		mb();	/* see above */
		port->rsp_next = (i + 1) % RING_SIZE;
		count++;
	}
	return count;
}

static irqreturn_t uqssp_interrupt(int irq, void *data)
{
	struct uqssp *port = data;

	spin_lock(&port->lock);
	if (port->up) {
		port->comm->cmd_int = 0;
		port->comm->rsp_int = 0;
		if (!uqssp_responses(port))
			uqssp_check_sa(port);
	}
	spin_unlock(&port->lock);
	return IRQ_HANDLED;
}

/**
 * uqssp_poll - look for responses and errors without an interrupt
 * @port: the port
 *
 * Returns false if the controller is not working.
 */
bool uqssp_poll(struct uqssp *port)
{
	unsigned long flags;
	unsigned int last;
	bool up;

	spin_lock_irqsave(&port->lock, flags);
	last = (port->cmd_next + RING_SIZE - 1) % RING_SIZE;
	if (port->up) {
		if (uqssp_responses(port))
			dev_dbg(port->dev, "missed an interrupt\n");
		uqssp_check_sa(port);
		/* Has it not yet seen the last command? */
		if (le32_to_cpu(READ_ONCE(port->comm->cmd_desc[last])) &
		    DESC_OWN)
			uqssp_kick(port);
	}
	up = port->up;
	spin_unlock_irqrestore(&port->lock, flags);
	return up;
}
EXPORT_SYMBOL_GPL(uqssp_poll);

/* ---- initialisation ---- */

/* Waits for the controller to arrive at a step, and returns SA. */
static int uqssp_wait_step(struct uqssp *port, unsigned int step)
{
	unsigned int sa;
	int err;

	err = read_poll_timeout(readw, sa, sa & (step | SA_ERROR), 100,
				STEP_TIMEOUT_US, false, port->regs + UQSSP_SA);
	if (err) {
		dev_err(port->dev, "no answer in initialisation, SA %#06x\n",
			sa);
		return err;
	}
	if (sa & SA_ERROR) {
		dev_err(port->dev, "initialisation failed with error %u\n",
			sa & SA_CODE);
		return -EIO;
	}
	if ((sa & SA_STEPS) != step) {
		dev_err(port->dev, "wrong step in initialisation, SA %#06x\n",
			sa);
		return -EPROTO;
	}
	return sa;
}

static int uqssp_check_echo(struct uqssp *port, int sa, unsigned int wanted)
{
	if (sa < 0)
		return sa;
	if ((sa & 0xff) == wanted)
		return 0;
	dev_err(port->dev, "bad echo in initialisation, SA %#06x\n", sa);
	return -EPROTO;
}

static int uqssp_init_port(struct uqssp *port)
{
	u32 base = (u32)port->comm_dma + offsetof(struct uqssp_comm, rsp_desc);
	struct uqssp_comm *comm = port->comm;
	void __iomem *regs = port->regs;
	unsigned int step1, i;
	int sa, err;

	writew(0, regs + UQSSP_IP);
	sa = uqssp_wait_step(port, SA_STEP1);
	if (sa < 0)
		return sa;

	/* No interrupts for the steps, only for responses */
	step1 = STEP1_VALID | RING_BITS << 11 | RING_BITS << 8 |
		port->qdev->vector >> 2;
	writew(step1, regs + UQSSP_SA);
	sa = uqssp_wait_step(port, SA_STEP2);
	err = uqssp_check_echo(port, sa, step1 >> 8);
	if (err)
		return err;

	writew(base & 0xffff, regs + UQSSP_SA);
	sa = uqssp_wait_step(port, SA_STEP3);
	err = uqssp_check_echo(port, sa, step1 & 0xff);
	if (err)
		return err;

	writew(base >> 16, regs + UQSSP_SA);
	sa = uqssp_wait_step(port, SA_STEP4);
	if (sa < 0)
		return sa;
	port->model = (sa >> 4) & 0x7f;

	/* Now that the controller has cleared the rings, set them up. */
	memset(comm, 0, sizeof(*comm));
	for (i = 0; i < RING_SIZE; i++) {
		comm->rsp[i].env.len = cpu_to_le16(RSP_LEN);
		comm->rsp_desc[i] = cpu_to_le32(rsp_desc(port, i) |
						DESC_OWN | DESC_FLAG);
		comm->cmd_desc[i] = cpu_to_le32(cmd_desc(port, i));
	}
	port->cmd_next = 0;
	port->rsp_next = 0;
	port->credits = 1;		/* for the first command */
	port->active = 0;
	mb();	/* all of that is done when the controller starts */
	port->up = true;
	writew(STEP4_GO | STEP4_LAST_FAIL, regs + UQSSP_SA);

	/*
	 * The specification does not say when the controller begins to look
	 * for commands. If this is not the sign, uqssp_poll() will help.
	 */
	read_poll_timeout(readw, sa, !(sa & SA_STEP4), 100, 100000, false,
			  regs + UQSSP_SA);
	return 0;
}

static int uqssp_set_ctlr(struct uqssp *port)
{
	struct mscp_msg msg = {
		.opcode		= MSCP_OP_SET_CTLR,
		.ctlr.flags	= cpu_to_le16(MSCP_CF_ATTENTION |
					      MSCP_CF_MISC_LOG |
					      MSCP_CF_THIS_LOG),
		/* .ctlr.timeout = 0: we may be silent for as long as we like */
	};
	/* VMS time: units of 100 ns since 17 November 1858 */
	u64 now = div_u64(ktime_get_real_ns(), 100) +
		  40587ULL * 86400 * 10000000;
	int err;

	msg.ctlr.time[0] = cpu_to_le32(lower_32_bits(now));
	msg.ctlr.time[1] = cpu_to_le32(upper_32_bits(now));
	err = uqssp_exec(port, &msg, 30 * HZ);
	if (err)
		return err;
	if (le16_to_cpu(msg.status) & MSCP_ST_MASK) {
		dev_err(port->dev, "controller refuses to start, status %#06x\n",
			le16_to_cpu(msg.status));
		return -EIO;
	}
	port->timeout = le16_to_cpu(msg.ctlr.timeout);
	port->max_count = le32_to_cpu(msg.ctlr.max_count);
	dev_info(port->dev,
		 "controller model %u, version %u.%u, %d credits, timeout %u s\n",
		 port->model, msg.ctlr.hw_version, msg.ctlr.sw_version,
		 port->credits, port->timeout);
	return 0;
}

/**
 * uqssp_start - initialise the controller
 * @port: the port
 *
 * May be called again after uqssp_stop() or a failure. It then forgets all
 * commands that were active.
 */
int uqssp_start(struct uqssp *port)
{
	unsigned long flags;
	int try, err = 0;

	/* The specification wants a second try before giving up. */
	for (try = 0; try < 2; try++) {
		err = uqssp_init_port(port);
		if (!err)
			err = uqssp_set_ctlr(port);
		spin_lock_irqsave(&port->lock, flags);
		if (!err && !port->up)
			err = -EIO;
		port->started = !err;
		spin_unlock_irqrestore(&port->lock, flags);
		if (!err)
			return 0;
		uqssp_stop(port);
	}
	return err;
}
EXPORT_SYMBOL_GPL(uqssp_start);

/**
 * uqssp_stop - stop the controller
 * @port: the port
 *
 * After this there are no more responses, and the controller does not access
 * memory. uqssp_exec() returns an error if it was waiting.
 */
void uqssp_stop(struct uqssp *port)
{
	mutex_lock(&port->stop_lock);
	__uqssp_stop(port);
	mutex_unlock(&port->stop_lock);
}
EXPORT_SYMBOL_GPL(uqssp_stop);

/**
 * uqssp_shutdown - let active commands finish, and stop
 * @port: the port
 *
 * The caller makes sure that there are no new ones.
 */
void uqssp_shutdown(struct uqssp *port)
{
	int i;

	for (i = 0; i < 1000 && READ_ONCE(port->active) > 0; i++) {
		if (!uqssp_poll(port))
			break;
		msleep(10);
	}
	uqssp_stop(port);
}
EXPORT_SYMBOL_GPL(uqssp_shutdown);

/**
 * uqssp_init - set up the port of a device, without starting it
 * @port: the port
 * @qdev: the device
 * @ops: what the class driver does with messages
 * @connection: UQSSP_CONN_DISK or UQSSP_CONN_TAPE
 */
int uqssp_init(struct uqssp *port, struct qbus_device *qdev,
	       const struct uqssp_ops *ops, u8 connection)
{
	int err;

	port->qdev = qdev;
	port->dev = &qdev->dev;
	port->regs = qdev->regs;
	port->ops = ops;
	port->connection = connection;
	spin_lock_init(&port->lock);
	mutex_init(&port->exec_lock);
	mutex_init(&port->stop_lock);
	init_completion(&port->exec_done);

	port->comm = dma_alloc_coherent(port->dev, sizeof(*port->comm),
					&port->comm_dma, GFP_KERNEL);
	if (!port->comm)
		return -ENOMEM;
	err = request_irq(qdev->irq, uqssp_interrupt, 0, dev_name(port->dev),
			  port);
	if (err)
		dma_free_coherent(port->dev, sizeof(*port->comm), port->comm,
				  port->comm_dma);
	return err;
}
EXPORT_SYMBOL_GPL(uqssp_init);

void uqssp_exit(struct uqssp *port)
{
	free_irq(port->qdev->irq, port);
	dma_free_coherent(port->dev, sizeof(*port->comm), port->comm,
			  port->comm_dma);
}
EXPORT_SYMBOL_GPL(uqssp_exit);

MODULE_DESCRIPTION("Port of DEC's MSCP and TMSCP storage controllers");
MODULE_LICENSE("GPL");
