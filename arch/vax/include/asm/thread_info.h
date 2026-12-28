/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_THREAD_INFO_H
#define _ASM_VAX_THREAD_INFO_H

#include <asm/page.h>

/*
 * Interrupts and softirqs have a stack of their own, see irq.c. Kernel stacks
 * are in a part of the vmalloc area, with an invalid page below them. Running
 * into it is a fault that the processor cannot push, so it takes the vector
 * "kernel stack not valid" on the interrupt stack, and we can say what happened.
 */
#define THREAD_SIZE_ORDER	1
#define THREAD_SIZE		(PAGE_SIZE << THREAD_SIZE_ORDER)
#define THREAD_ALIGN		PAGE_SIZE
#define IRQ_STACK_SIZE		THREAD_SIZE

#ifndef __ASSEMBLER__

struct thread_info {
	unsigned long	flags;		/* TIF_ */
	unsigned long	syscall_work;	/* SYSCALL_WORK_ */
	int		preempt_count;
	unsigned int	cpu;
};

#define INIT_THREAD_INFO(tsk)			\
{						\
	.preempt_count	= INIT_PREEMPT_COUNT,	\
}

#endif /* !__ASSEMBLER__ */

#include <asm-generic/thread_info_tif.h>

#endif /* _ASM_VAX_THREAD_INFO_H */
