/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_IRQFLAGS_H
#define _ASM_VAX_IRQFLAGS_H

#include <asm/vaxregs.h>

/* The flags are the interrupt priority level. */
#define ARCH_IRQ_ENABLED	IPL_ENABLED
#define ARCH_IRQ_DISABLED	IPL_DISABLED

static __always_inline unsigned long arch_local_save_flags(void)
{
	return mfpr(PR_IPL);
}
#define arch_local_save_flags arch_local_save_flags

static __always_inline void arch_local_irq_restore(unsigned long flags)
{
	mtpr(flags, PR_IPL);
}
#define arch_local_irq_restore arch_local_irq_restore

static __always_inline int arch_irqs_disabled_flags(unsigned long flags)
{
	return flags != ARCH_IRQ_ENABLED;
}
#define arch_irqs_disabled_flags arch_irqs_disabled_flags

#include <asm-generic/irqflags.h>

#endif /* _ASM_VAX_IRQFLAGS_H */
