/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PTRACE_H
#define _ASM_VAX_PTRACE_H

#include <uapi/asm/ptrace.h>
#include <asm/vaxregs.h>

#ifndef __ASSEMBLER__

/*
 * What is on the stack while the kernel serves an exception, interrupt or
 * system call. The processor pushes PSL and PC and, for some exceptions, one
 * or two parameters; entry.S fills in the rest.
 */
struct pt_regs {
	unsigned long r[12];
	unsigned long ap;
	unsigned long fp;
	unsigned long sp;	/* the user's; if from the kernel see kernel_stack_pointer() */
	unsigned long vector;	/* SCB_*, or 0 once a system call needs no restart */
	unsigned long code;	/* first parameter of a fault; a system call's number */
	unsigned long param;	/* a fault's address; the only parameter otherwise */
	unsigned long pc;
	unsigned long psl;
};

#define user_mode(regs)			(((regs)->psl & PSL_CURMOD) != 0)
#define instruction_pointer(regs)	((regs)->pc)
#define user_stack_pointer(regs)	((regs)->sp)
#define frame_pointer(regs)		((regs)->fp)
#define profile_pc(regs)		instruction_pointer(regs)
#define regs_return_value(regs)		((long)(regs)->r[0])
#define arch_has_single_step()		(1)

static inline void instruction_pointer_set(struct pt_regs *regs, unsigned long pc)
{
	regs->pc = pc;
}

static inline unsigned long kernel_stack_pointer(struct pt_regs *regs)
{
	return (unsigned long)(regs + 1);
}

/* Priority 1 is that of arch_cpu_idle() and does not count. */
static inline bool regs_irqs_disabled(struct pt_regs *regs)
{
	return (regs->psl & PSL_IPL) > (1 << PSL_IPL_SHIFT);
}

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_PTRACE_H */
