// SPDX-License-Identifier: GPL-2.0
/*
 * Stack traces. CALLS links every frame to its caller's and says what is in
 * it, so there is nothing to guess: the PC, the registers saved, and the
 * arguments with their number.
 */
#include <linux/kallsyms.h>
#include <linux/sched/debug.h>
#include <linux/stacktrace.h>
#include <linux/uaccess.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/stacktrace.h>
#include <asm/traps.h>

struct walk {
	unsigned long pc;
	unsigned long fp;
	struct task_struct *task;
	struct pt_regs *regs;		/* interrupted here, or NULL */
};

static bool on_kernel_stack(struct task_struct *task, unsigned long addr, size_t size)
{
	unsigned long base = (unsigned long)task->stack;

	if (addr & 3)
		return false;
	if (addr >= base && addr + size <= base + THREAD_SIZE)
		return true;
	base = (unsigned long)irq_stack;
	if (addr >= base && addr + size <= base + IRQ_STACK_SIZE)
		return true;
	/* The interrupt stack is above the system control block. */
	return addr >= SCB_VIRT + SCB_SIZE && addr + size <= ISTACK_TOP;
}

static unsigned long *frame_arguments(const struct call_frame *frame)
{
	return (unsigned long *)&frame->saved[hweight16(frame->mask)];
}

/* Go to the caller. False at the end. */
static bool walk_next(struct walk *w)
{
	const struct call_frame *frame;
	struct pt_regs *regs;

	if (w->regs) {
		/* The function interrupted has its frame in FP. */
		w->regs = NULL;
	}
	frame = (const struct call_frame *)w->fp;
	if (!on_kernel_stack(w->task, w->fp, sizeof(*frame)))
		return false;
	w->pc = READ_ONCE_NOCHECK(frame->pc);
	w->fp = READ_ONCE_NOCHECK(frame->fp);
	if (w->pc < (unsigned long)__entry_text_start ||
	    w->pc >= (unsigned long)__entry_text_end)
		return __kernel_text_address(w->pc);

	/* Called from entry.S, with the registers as the only argument */
	if (!frame->calls)
		return false;
	regs = (struct pt_regs *)frame_arguments(frame)[1];
	if (!on_kernel_stack(w->task, (unsigned long)regs, sizeof(*regs)) ||
	    user_mode(regs))
		return false;
	w->regs = regs;
	w->pc = regs->pc;
	w->fp = regs->fp;
	return __kernel_text_address(w->pc);
}

static bool walk_start(struct walk *w, struct task_struct *task, struct pt_regs *regs)
{
	const struct call_frame *frame;

	w->task = task ? : current;
	w->regs = regs;
	if (regs) {
		if (user_mode(regs))
			return false;
		w->pc = regs->pc;
		w->fp = regs->fp;
		return true;
	}
	if (w->task == current)
		w->fp = (unsigned long)__builtin_frame_address(0);
	else
		w->fp = w->task->thread.fp;
	frame = (const struct call_frame *)w->fp;
	if (!on_kernel_stack(w->task, w->fp, sizeof(*frame)))
		return false;
	return walk_next(w);
}

noinline void arch_stack_walk(stack_trace_consume_fn consume, void *cookie,
			      struct task_struct *task, struct pt_regs *regs)
{
	struct walk w;

	if (!walk_start(&w, task, regs))
		return;
	do {
		if (!consume(cookie, w.pc))
			break;
	} while (walk_next(&w));
}

/* The arguments of the function that a frame belongs to */
static void show_arguments(struct walk *w, const char *loglvl)
{
	const struct call_frame *frame = (const struct call_frame *)w->fp;
	unsigned long *args;
	unsigned int i, n;

	if (!on_kernel_stack(w->task, w->fp, sizeof(*frame)) || !frame->calls)
		return;
	args = frame_arguments(frame);
	if (!on_kernel_stack(w->task, (unsigned long)args, 4))
		return;
	n = min_t(unsigned int, args[0] & 0xff, 6);
	if (!on_kernel_stack(w->task, (unsigned long)args, 4 * (n + 1)))
		return;
	for (i = 1; i <= n; i++)
		printk("%s%s%lx", KERN_CONT, i > 1 ? ", " : "", args[i]);
}

noinline void show_call_trace(struct task_struct *task, struct pt_regs *regs,
			      const char *loglvl)
{
	struct walk w;
	int count = 0;

	printk("%sCall trace:\n", loglvl);
	if (!walk_start(&w, task, regs))
		return;
	do {
		if (w.regs && w.regs != regs)
			printk("%s --- vector %02lx, PSL %08lx ---\n", loglvl,
			       w.regs->vector, w.regs->psl);
		printk("%s [%08lx] %pS (", loglvl, w.pc, (void *)w.pc);
		show_arguments(&w, loglvl);
		printk("%s)\n", KERN_CONT);
	} while (walk_next(&w) && ++count < 40);
}

void show_stack(struct task_struct *task, unsigned long *sp, const char *loglvl)
{
	show_call_trace(task, NULL, loglvl);
}

static bool save_wchan(void *arg, unsigned long pc)
{
	if (in_sched_functions(pc))
		return true;
	*(unsigned long *)arg = pc;
	return false;
}

unsigned long __get_wchan(struct task_struct *task)
{
	unsigned long pc = 0;

	arch_stack_walk(save_wchan, &pc, task, NULL);
	return pc;
}
