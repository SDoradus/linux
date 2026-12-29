// SPDX-License-Identifier: GPL-2.0
#include <linux/cpu.h>
#include <linux/elf.h>
#include <linux/entry-common.h>
#include <linux/export.h>
#include <linux/sched.h>
#include <linux/sched/debug.h>
#include <linux/sched/task.h>
#include <linux/sched/task_stack.h>
#include <asm/stacktrace.h>
#include <asm/switch_to.h>
#include <asm/traps.h>

struct task_struct *current_task = &init_task;
EXPORT_SYMBOL(current_task);

/*
 * The first frame of a new task, as if __switch_to() had been called from
 * ret_from_fork. The registers are for that.
 */
struct fork_frame {
	struct call_frame frame;
	unsigned long r6;		/* function of a kernel thread, or 0 */
	unsigned long r7;		/* its argument */
	struct pt_regs regs;
};

int copy_thread(struct task_struct *p, const struct kernel_clone_args *args)
{
	struct fork_frame *f;

	f = (struct fork_frame *)(task_stack_page(p) + THREAD_SIZE) - 1;
	memset(&f->frame, 0, sizeof(f->frame));
	f->frame.mask = BIT(6) | BIT(7);
	f->frame.pc = (unsigned long)ret_from_fork;
	p->thread.fp = (unsigned long)&f->frame;

	if (args->fn) {
		memset(&f->regs, 0, sizeof(f->regs));
		f->r6 = (unsigned long)args->fn;
		f->r7 = (unsigned long)args->fn_arg;
		return 0;
	}

	f->r6 = 0;
	f->regs = *current_pt_regs();
	f->regs.r[0] = 0;
	if (args->stack)
		f->regs.sp = args->stack;
	if (args->flags & CLONE_SETTLS)
		p->thread.tp = args->tls;
	return 0;
}

void start_thread(struct pt_regs *regs, unsigned long pc, unsigned long sp)
{
	memset(regs, 0, sizeof(*regs));
	regs->pc = pc;
	regs->sp = sp;
	regs->psl = PSL_USER;
}

void flush_thread(void)
{
	current->thread.tp = 0;
	*user_page_tp = 0;
}

/*
 * The processor has no instruction to wait. At an interrupt priority of 1
 * nothing is different from 0 for us, but simulators take setting it as a sign
 * that the system is idle, and sleep.
 */
void arch_cpu_idle(void)
{
	mtpr(1, PR_IPL);
	mtpr(IPL_DISABLED, PR_IPL);
}
