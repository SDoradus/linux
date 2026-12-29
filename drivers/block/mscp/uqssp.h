/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The port between a host and DEC's storage controllers: the class drivers
 * for disk and tape see it as a way to send commands and get answers.
 */
#ifndef _UQSSP_H
#define _UQSSP_H

#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>

#include "mscp.h"

struct qbus_device;
struct uqssp;
struct uqssp_comm;

/* Connection numbers: which protocol the messages are for */
#define UQSSP_CONN_DISK		0
#define UQSSP_CONN_TAPE		1

/*
 * Command references with this bit belong to uqssp_exec(), all others to the
 * class driver.
 */
#define UQSSP_REF_EXEC		0x80000000

/*
 * Called with the port's lock held and interrupts off. The message is in the
 * ring and only valid until the function returns.
 */
struct uqssp_ops {
	/* the answer to a command from uqssp_cmd_begin() */
	void (*end)(struct uqssp *port, const struct mscp_msg *msg);
	void (*attention)(struct uqssp *port, const struct mscp_msg *msg);
	/* the controller has stopped by itself; it must be started again */
	void (*failed)(struct uqssp *port);
};

struct uqssp {
	struct qbus_device	*qdev;
	struct device		*dev;
	const struct uqssp_ops	*ops;
	void __iomem		*regs;
	u8			connection;

	spinlock_t		lock;
	bool			up;		/* it takes commands */
	bool			started;	/* uqssp_start() is through */
	unsigned int		cmd_next;
	unsigned int		rsp_next;
	int			credits;	/* commands we may send */
	int			active;		/* commands without an answer */
	struct uqssp_comm	*comm;
	dma_addr_t		comm_dma;

	/* uqssp_exec(): one at a time */
	struct mutex		exec_lock;
	struct completion	exec_done;
	struct mscp_msg		*exec_msg;	/* NULL when the command is over */
	int			exec_err;	/* 0: with an answer */
	u32			exec_ref;
	struct mutex		stop_lock;	/* taken by who stops the controller */

	/* found out by uqssp_start() */
	unsigned int		model;
	unsigned int		timeout;	/* seconds */
	u32			max_count;	/* bytes, 0 for no limit */
};

int uqssp_init(struct uqssp *port, struct qbus_device *qdev,
	       const struct uqssp_ops *ops, u8 connection);
void uqssp_exit(struct uqssp *port);

int uqssp_start(struct uqssp *port);
void uqssp_stop(struct uqssp *port);
void uqssp_shutdown(struct uqssp *port);

struct mscp_msg *uqssp_cmd_begin(struct uqssp *port, bool immediate,
				 unsigned long *flags);
void uqssp_cmd_end(struct uqssp *port, unsigned long flags, bool kick);
void uqssp_kick(struct uqssp *port);

int uqssp_exec(struct uqssp *port, struct mscp_msg *msg, unsigned long timeout);
bool uqssp_next_unit(struct uqssp *port, unsigned int number,
		     struct mscp_msg *msg);
bool uqssp_poll(struct uqssp *port);

#endif /* _UQSSP_H */
