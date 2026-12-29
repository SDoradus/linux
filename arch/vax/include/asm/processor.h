/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PROCESSOR_H
#define _ASM_VAX_PROCESSOR_H

#include <asm/page.h>
#include <asm/ptrace.h>

/*
 * A program has the two halves of the space below 0x80000000: P0, which grows
 * up from 0, and P1, which ends at the top and holds the stack. How much of
 * each can be used depends on the size of the page table windows, see
 * mm/hwpt.c. The rest cannot be mapped.
 */
#define TASK_SIZE		PAGE_OFFSET
#define STACK_TOP		TASK_SIZE
#define STACK_TOP_MAX		STACK_TOP

#define P1_SIZE			_AC(0x01000000, UL)
#define P1_START		(TASK_SIZE - P1_SIZE)

#ifndef __ASSEMBLER__

extern unsigned long p0_end;

/* New mappings go up from here, the heap goes up to here. */
#define TASK_UNMAPPED_BASE	PAGE_ALIGN(p0_end / 4)

#define arch_get_mmap_end(addr, len, flags)	(p0_end)

struct task_struct;

struct thread_struct {
	unsigned long	fp;		/* the frame __switch_to() returns from */
	unsigned long	tp;		/* thread pointer, shown in the user page */
};

#define INIT_THREAD	{ }

#define task_pt_regs(task) \
	((struct pt_regs *)(task_stack_page(task) + THREAD_SIZE) - 1)

#define KSTK_EIP(task)	(task_pt_regs(task)->pc)
#define KSTK_ESP(task)	(task_pt_regs(task)->sp)

void start_thread(struct pt_regs *regs, unsigned long pc, unsigned long sp);
unsigned long __get_wchan(struct task_struct *p);

#define cpu_relax()	barrier()

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_PROCESSOR_H */
