/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_IRQ_H
#define _ASM_VAX_IRQ_H

#include <asm/vaxregs.h>

/*
 * An interrupt's number is that of its vector in the system control block.
 * The processor fetches the vector from the device, and that is all the
 * acknowledgment there is.
 */
#define NR_IRQS			(SCB_SIZE / 4)
#define SCB_TO_IRQ(offset)	((offset) / 4)

/*
 * Make an interrupt known before request_irq(). Repeating it does no harm.
 * Returns 0 or an error.
 */
int vax_map_irq(unsigned int irq);

#include <asm-generic/irq.h>

#endif /* _ASM_VAX_IRQ_H */
