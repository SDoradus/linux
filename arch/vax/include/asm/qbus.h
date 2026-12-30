/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The Q22-bus of the MicroVAX: devices, drivers, vectors.
 *
 * Devices live in the 8 KB I/O page and are named by their CSR address, for
 * which DEC's documents use octal numbers such as 17772150. Here a CSR is the
 * offset in the I/O page: the low 13 bits of that.
 */
#ifndef _ASM_VAX_QBUS_H
#define _ASM_VAX_QBUS_H

#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>

#define QBUS_IOPAGE_PHYS	0x20000000
#define QBUS_IOPAGE_SIZE	0x2000
#define QBUS_CSR(octal)		((octal) & (QBUS_IOPAGE_SIZE - 1))

/* The processor sees the 4 MB of the bus here. */
#define QBUS_MEM_PHYS		0x30000000

/* The bus address of a CSR, as DEC writes it */
#define QBUS_IOPAGE_ADDR	017760000

/* A Q-bus device interrupts through SCB offset 0x200 | vector. */
#define qbus_vector_to_irq(v)	((0x200 | (v)) >> 2)

struct qbus_device {
	struct device	dev;
	const char	*type;		/* what a driver matches */
	unsigned int	csr;		/* offset in the I/O page */
	unsigned int	size;		/* bytes of registers */
	void __iomem	*regs;
	unsigned int	vector;
	int		irq;
	u64		dma_mask;
	struct device_dma_parameters dma_parms;
};

struct qbus_driver {
	const char	*type;
	int		(*probe)(struct qbus_device *qdev);
	void		(*remove)(struct qbus_device *qdev);
	void		(*shutdown)(struct qbus_device *qdev);
	struct device_driver driver;
};

#define to_qbus_device(d)	container_of(d, struct qbus_device, dev)
#define to_qbus_driver(d)	container_of_const(d, struct qbus_driver, driver)

static inline void *qbus_get_drvdata(struct qbus_device *qdev)
{
	return dev_get_drvdata(&qdev->dev);
}

static inline void qbus_set_drvdata(struct qbus_device *qdev, void *data)
{
	dev_set_drvdata(&qdev->dev, data);
}

int __qbus_register_driver(struct qbus_driver *drv, struct module *owner);
#define qbus_register_driver(drv) __qbus_register_driver(drv, THIS_MODULE)
void qbus_unregister_driver(struct qbus_driver *drv);

/* For boards with memory of their own on the bus */
int qbus_claim_window(u32 addr, u32 size);
void qbus_release_window(u32 addr, u32 size);

#define module_qbus_driver(drv) \
	module_driver(drv, qbus_register_driver, qbus_unregister_driver)

#endif /* _ASM_VAX_QBUS_H */
