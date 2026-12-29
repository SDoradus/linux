/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_STACKTRACE_H
#define _ASM_VAX_STACKTRACE_H

#include <linux/sched.h>
#include <linux/sched/task_stack.h>

/* What CALLS pushes, above it the saved registers and the arguments */
struct call_frame {
	unsigned long	handler;	/* condition handler: 0 */
	unsigned long	psw   : 16;
	unsigned long	mask  : 12;	/* registers that were saved, r0 to r11 */
	unsigned long	mbz   : 1;
	unsigned long	calls : 1;	/* CALLS, not CALLG: RET removes the arguments */
	unsigned long	align : 2;	/* bytes skipped to align the stack */
	unsigned long	ap;
	unsigned long	fp;
	unsigned long	pc;
	unsigned long	saved[];
};

extern unsigned long irq_stack[IRQ_STACK_SIZE / sizeof(unsigned long)];

static inline bool on_irq_stack(unsigned long sp)
{
	return sp - (unsigned long)irq_stack < IRQ_STACK_SIZE;
}

static __always_inline bool on_thread_stack(void)
{
	return (unsigned long)__builtin_frame_address(0) -
	       (unsigned long)current->stack < THREAD_SIZE;
}

/* C calling through entry.S */
void call_on_stack(void (*func)(void *arg), void *arg, void *top);

#endif /* _ASM_VAX_STACKTRACE_H */
