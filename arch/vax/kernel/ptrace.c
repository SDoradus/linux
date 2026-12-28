// SPDX-License-Identifier: GPL-2.0
#include <linux/elf.h>
#include <linux/ptrace.h>
#include <linux/regset.h>
#include <linux/sched/task_stack.h>

static int genregs_get(struct task_struct *target, const struct user_regset *regset,
		       struct membuf to)
{
	const struct pt_regs *regs = task_pt_regs(target);

	/* r0 to r11, AP, FP and SP lie as in struct user_regs_struct. */
	membuf_write(&to, regs->r, 15 * sizeof(unsigned long));
	membuf_store(&to, regs->pc);
	return membuf_store(&to, regs->psl);
}

static int genregs_set(struct task_struct *target, const struct user_regset *regset,
		       unsigned int pos, unsigned int count,
		       const void *kbuf, const void __user *ubuf)
{
	struct pt_regs *regs = task_pt_regs(target);
	struct user_regs_struct u;
	int ret;

	memcpy(&u, regs->r, 15 * sizeof(unsigned long));
	u.pc = regs->pc;
	u.psl = regs->psl;
	ret = user_regset_copyin(&pos, &count, &kbuf, &ubuf, &u, 0, sizeof(u));
	if (ret)
		return ret;
	memcpy(regs->r, &u, 15 * sizeof(unsigned long));
	regs->pc = u.pc;
	regs->psl = (u.psl & PSL_USER_MASK) | PSL_USER;
	return 0;
}

static const struct user_regset regsets[] = {
	{
		USER_REGSET_NOTE_TYPE(PRSTATUS),
		.n		= ELF_NGREG,
		.size		= sizeof(long),
		.align		= sizeof(long),
		.regset_get	= genregs_get,
		.set		= genregs_set,
	},
};

static const struct user_regset_view user_view = {
	.name		= "vax",
	.e_machine	= EM_VAX,
	.regsets	= regsets,
	.n		= ARRAY_SIZE(regsets),
};

const struct user_regset_view *task_user_regset_view(struct task_struct *task)
{
	return &user_view;
}

void user_enable_single_step(struct task_struct *child)
{
	task_pt_regs(child)->psl |= PSL_T;
}

void user_disable_single_step(struct task_struct *child)
{
	task_pt_regs(child)->psl &= ~PSL_T;
}

void ptrace_disable(struct task_struct *child)
{
	user_disable_single_step(child);
}

long arch_ptrace(struct task_struct *child, long request,
		 unsigned long addr, unsigned long data)
{
	return ptrace_request(child, request, addr, data);
}
