// SPDX-License-Identifier: GPL-2.0
/*
 * The Q22-bus as a bus type of the driver model.
 *
 * Nothing on this bus can be enumerated. At boot, the addresses where DEC's
 * boards are by convention are read once; where something answers, there is a
 * device. More can be given on the kernel command line, all numbers in octal
 * as in DEC's documents:
 *
 *	qbus=TYPE:CSR[:VECTOR][,...]	as in qbus=mscp:760334,dzq:760110:310
 *
 * Most boards take their interrupt vector from software. Those get one from
 * the top of the vector space, down from 774. Boards with switches for the
 * vector have it in the table below.
 */
#define pr_fmt(fmt) "qbus: " fmt

#include <linux/bitmap.h>
#include <linux/dma-map-ops.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/log2.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <asm/irq.h>
#include <asm/qbus.h>

#include "qbus.h"

#define VECTOR_END	01000
#define VECTOR_FIRST	0300		/* below are the fixed ones */

struct qbus_board {
	const char	*type;
	unsigned int	csr;
	unsigned int	size;
	unsigned int	probe;		/* a register that is safe to read */
	unsigned int	vector;		/* 0 if software sets it */
	unsigned int	vectors;	/* how many it uses, 4 bytes apart */
};

static const struct qbus_board boards[] __initconst = {
	{ "mscp",  017772150,  4,  2,    0, 1 },
	{ "tmscp", 017774500,  4,  2,    0, 1 },
	{ "delqa", 017774440, 16, 14,    0, 1 },
	{ "delqa", 017774460, 16, 14,    0, 1 },
	{ "dzq",   017760100,  8,  0, 0300, 2 },
	{ "dzq",   017760110,  8,  0, 0310, 2 },
	{ "vcb02", 017777400,  2,  0,    0, 3 },
};

static void __iomem *iopage;
static DECLARE_BITMAP(vectors, VECTOR_END / 4);
static char extra[80] __initdata;

static int __init qbus_setup(char *str)
{
	strscpy(extra, str, sizeof(extra));
	return 1;
}
__setup("qbus=", qbus_setup);

/* ---- driver model ---- */

static int qbus_match(struct device *dev, const struct device_driver *drv)
{
	return !strcmp(to_qbus_device(dev)->type, to_qbus_driver(drv)->type);
}

static int qbus_uevent(const struct device *dev, struct kobj_uevent_env *env)
{
	const struct qbus_device *qdev = container_of_const(dev,
						struct qbus_device, dev);

	return add_uevent_var(env, "MODALIAS=qbus:%s", qdev->type);
}

static int qbus_probe(struct device *dev)
{
	return to_qbus_driver(dev->driver)->probe(to_qbus_device(dev));
}

static void qbus_remove(struct device *dev)
{
	const struct qbus_driver *drv = to_qbus_driver(dev->driver);

	if (drv->remove)
		drv->remove(to_qbus_device(dev));
}

/* Drivers make their device stop writing to memory here. */
static void qbus_shutdown(struct device *dev)
{
	if (dev->driver) {
		const struct qbus_driver *drv = to_qbus_driver(dev->driver);

		if (drv->shutdown)
			drv->shutdown(to_qbus_device(dev));
	}
}

static const struct bus_type qbus_bus_type = {
	.name		= "qbus",
	.match		= qbus_match,
	.uevent		= qbus_uevent,
	.probe		= qbus_probe,
	.remove		= qbus_remove,
	.shutdown	= qbus_shutdown,
};

int __qbus_register_driver(struct qbus_driver *drv, struct module *owner)
{
	drv->driver.owner = owner;
	drv->driver.bus = &qbus_bus_type;
	return driver_register(&drv->driver);
}
EXPORT_SYMBOL(__qbus_register_driver);

void qbus_unregister_driver(struct qbus_driver *drv)
{
	driver_unregister(&drv->driver);
}
EXPORT_SYMBOL(qbus_unregister_driver);

static void qbus_release(struct device *dev)
{
	kfree(to_qbus_device(dev));
}

/* ---- finding devices ---- */

/*
 * The highest free vector, or 0. A board that uses several is told the first
 * and puts the number of the others in the low bits, which must be 0 for that.
 */
static unsigned int __init vector_alloc(unsigned int count)
{
	unsigned int step = roundup_pow_of_two(count);
	unsigned int i;

	for (i = VECTOR_END / 4 - step; i >= VECTOR_FIRST / 4; i -= step) {
		if (find_next_bit(vectors, i + count, i) >= i + count) {
			bitmap_set(vectors, i, count);
			return i * 4;
		}
	}
	return 0;
}

static int __init qbus_add(const struct qbus_board *board)
{
	unsigned int csr = board->csr & (QBUS_IOPAGE_SIZE - 1);
	struct qbus_device *qdev;
	unsigned int i;
	u16 val;
	int err;

	if (vax_probe_readw(iopage + csr + board->probe, &val))
		return -ENODEV;

	qdev = kzalloc(sizeof(*qdev), GFP_KERNEL);
	if (!qdev)
		return -ENOMEM;

	qdev->type = board->type;
	qdev->csr = csr;
	qdev->size = board->size;
	qdev->regs = iopage + csr;
	if (board->vector) {
		qdev->vector = board->vector;
		bitmap_set(vectors, board->vector / 4, board->vectors);
	} else {
		qdev->vector = vector_alloc(board->vectors);
	}
	qdev->irq = qbus_vector_to_irq(qdev->vector);

	device_initialize(&qdev->dev);
	qdev->dev.bus = &qbus_bus_type;
	qdev->dev.release = qbus_release;
	qdev->dma_mask = DMA_BIT_MASK(22);
	qdev->dev.dma_mask = &qdev->dma_mask;
	qdev->dev.coherent_dma_mask = DMA_BIT_MASK(22);
	qdev->dev.dma_parms = &qdev->dma_parms;
	set_dma_ops(&qdev->dev, &qbus_dma_ops);

	err = qdev->vector ? 0 : -ENOSPC;
	for (i = 0; !err && i < board->vectors; i++)
		err = vax_map_irq(qdev->irq + i);
	if (!err)
		err = dev_set_name(&qdev->dev, "%s@%o", qdev->type,
				   QBUS_IOPAGE_ADDR + csr);
	if (!err)
		err = device_add(&qdev->dev);
	if (err) {
		pr_err("cannot add %s at %o: %d\n", board->type,
		       QBUS_IOPAGE_ADDR + csr, err);
		put_device(&qdev->dev);
		return err;
	}
	dev_info(&qdev->dev, "vector %o, irq %d\n", qdev->vector, qdev->irq);
	return 0;
}

/* One device of the qbus= option: TYPE:CSR[:VECTOR] */
static void __init qbus_add_extra(char *arg)
{
	char *type = strsep(&arg, ":");
	char *csr = strsep(&arg, ":");
	struct qbus_board board;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(boards); i++)
		if (!strcmp(boards[i].type, type))
			break;
	if (i == ARRAY_SIZE(boards) || !csr)
		goto bad;

	board = boards[i];
	if (kstrtouint(csr, 8, &board.csr) || board.csr & (board.size - 1))
		goto bad;
	if (arg && (kstrtouint(arg, 8, &board.vector) || board.vector & 3 ||
		    !board.vector ||
		    board.vector + 4 * board.vectors > VECTOR_END))
		goto bad;
	if (qbus_add(&board) == -ENODEV)
		pr_warn("no %s at %s\n", type, csr);
	return;
bad:
	pr_warn("cannot understand %s:%s in the option qbus=\n", type,
		csr ?: "");
}

static int __init qbus_init(void)
{
	char *next = extra, *arg;
	unsigned int i;
	int err;

	/* The core has reset the bus: no device is doing anything. */
	iopage = ioremap(QBUS_IOPAGE_PHYS, QBUS_IOPAGE_SIZE);
	if (!iopage)
		return -ENOMEM;
	err = qbus_dma_init();
	if (err)
		return err;
	err = bus_register(&qbus_bus_type);
	if (err)
		return err;

	/* Vectors set by switches first, so that no other device gets them. */
	for (i = 0; i < ARRAY_SIZE(boards); i++)
		if (boards[i].vector)
			qbus_add(&boards[i]);
	while ((arg = strsep(&next, ",")))
		if (*arg)
			qbus_add_extra(arg);
	for (i = 0; i < ARRAY_SIZE(boards); i++)
		if (!boards[i].vector)
			qbus_add(&boards[i]);
	return 0;
}
subsys_initcall(qbus_init);
