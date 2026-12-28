/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _VAX_QBUS_PRIVATE_H
#define _VAX_QBUS_PRIVATE_H

#include <linux/dma-map-ops.h>

extern const struct dma_map_ops qbus_dma_ops;
int qbus_dma_init(void);

#endif
