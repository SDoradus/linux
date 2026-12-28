/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_SYSCALL_H
#define _ASM_VAX_SYSCALL_H

#include <uapi/linux/audit.h>
#include <linux/err.h>
#include <linux/sched.h>
#include <asm/ptrace.h>

typedef long (*syscall_fn_t)(unsigned long, unsigned long, unsigned long,
			     unsigned long, unsigned long, unsigned long);
extern const syscall_fn_t sys_call_table[];

/* The number is in r0, which gets the result, and the arguments in r1 to r6. */
static inline bool in_syscall(const struct pt_regs *regs)
{
	return regs->vector == SCB_CHMK;
}

static inline void forget_syscall(struct pt_regs *regs)
{
	regs->vector = 0;
}

/* For a debugger that has made it do something else in between */
static inline void resume_syscall(struct pt_regs *regs, int nr)
{
	regs->vector = SCB_CHMK;
	regs->code = nr;
}

static inline int syscall_get_nr(struct task_struct *task, struct pt_regs *regs)
{
	return in_syscall(regs) ? regs->code : -1;
}

static inline void syscall_set_nr(struct task_struct *task, struct pt_regs *regs, int nr)
{
	regs->code = nr;
}

static inline void syscall_rollback(struct task_struct *task, struct pt_regs *regs)
{
	regs->r[0] = regs->code;
}

static inline long syscall_get_error(struct task_struct *task, struct pt_regs *regs)
{
	return IS_ERR_VALUE(regs->r[0]) ? regs->r[0] : 0;
}

static inline long syscall_get_return_value(struct task_struct *task, struct pt_regs *regs)
{
	return regs->r[0];
}

static inline void syscall_set_return_value(struct task_struct *task, struct pt_regs *regs,
					    int error, long val)
{
	regs->r[0] = error ? : val;
}

static inline void syscall_get_arguments(struct task_struct *task, struct pt_regs *regs,
					 unsigned long *args)
{
	memcpy(args, &regs->r[1], 6 * sizeof(args[0]));
}

static inline void syscall_set_arguments(struct task_struct *task, struct pt_regs *regs,
					 const unsigned long *args)
{
	memcpy(&regs->r[1], args, 6 * sizeof(args[0]));
}

static inline int syscall_get_arch(struct task_struct *task)
{
	return AUDIT_ARCH_VAX;
}

static inline bool arch_syscall_is_vdso_sigreturn(struct pt_regs *regs)
{
	return false;
}

#endif /* _ASM_VAX_SYSCALL_H */
