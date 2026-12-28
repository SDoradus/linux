// SPDX-License-Identifier: GPL-2.0
/*
 * Interrupts. The number of an interrupt is that of its vector. They run with
 * all others off, on a stack of their own, as do softirqs.
 */
#include <linux/entry-common.h>
#include <linux/hardirq.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <asm/irq_regs.h>
#include <asm/setup.h>
#include <asm/softirq_stack.h>
#include <asm/stacktrace.h>
#include <asm/traps.h>

unsigned long irq_stack[IRQ_STACK_SIZE / sizeof(unsigned long)] __page_aligned_bss;

/*
 * Devices are told to be quiet in their own registers; the processor cannot do
 * it for them. A vector taken is an interrupt acknowledged.
 */
static void scb_noop(struct irq_data *data)
{
}

static struct irq_chip scb_chip = {
	.name		= "SCB",
	.irq_mask	= scb_noop,
	.irq_unmask	= scb_noop,
};

int vax_map_irq(unsigned int irq)
{
	int ret;

	if (irq >= NR_IRQS)
		return -EINVAL;
	if (irq_to_desc(irq))
		return 0;
	ret = irq_alloc_desc_at(irq, 0);
	if (ret < 0)
		return ret;
	irq_set_chip_and_handler(irq, &scb_chip, handle_simple_irq);
	return 0;
}
EXPORT_SYMBOL(vax_map_irq);

void __init init_IRQ(void)
{
}

int __init arch_probe_nr_irqs(void)
{
	return 0;	/* none before vax_map_irq() */
}

static void handle_irq(void *arg)
{
	struct pt_regs *regs = arg;
	unsigned int irq = regs->vector / 4;

	irq_enter_rcu();
	if (generic_handle_irq(irq))
		pr_warn_ratelimited("Unexpected interrupt, vector %03lx\n", regs->vector);
	irq_exit_rcu();
}

asmlinkage void noinstr do_interrupt(struct pt_regs *regs)
{
	irqentry_state_t state = irqentry_enter(regs);
	struct pt_regs *old_regs;

	instrumentation_begin();
	old_regs = set_irq_regs(regs);
	if (on_irq_stack((unsigned long)regs))
		handle_irq(regs);	/* it interrupted a softirq */
	else
		call_on_stack(handle_irq, regs, irq_stack + ARRAY_SIZE(irq_stack));
	set_irq_regs(old_regs);
	instrumentation_end();

	irqentry_exit(regs, state);
}

static void run_softirq(void *arg)
{
	__do_softirq();
}

/* Not called from an interrupt, so the stack is free. */
void do_softirq_own_stack(void)
{
	call_on_stack(run_softirq, NULL, irq_stack + ARRAY_SIZE(irq_stack));
}
