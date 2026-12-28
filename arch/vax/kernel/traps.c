// SPDX-License-Identifier: GPL-2.0
/*
 * Exceptions other than page faults, system calls, and what the kernel says
 * when it cannot go on.
 */
#include <linux/bug.h>
#include <linux/entry-common.h>
#include <linux/extable.h>
#include <linux/kallsyms.h>
#include <linux/kdebug.h>
#include <linux/kexec.h>
#include <linux/panic_notifier.h>
#include <linux/ptrace.h>
#include <linux/sched/debug.h>
#include <linux/sched/signal.h>
#include <linux/sched/task_stack.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <asm/setup.h>
#include <asm/stacktrace.h>
#include <asm/syscall.h>
#include <asm/traps.h>
#include <asm/user_page.h>

static unsigned long * const scb = (unsigned long *)SCB_VIRT;

/* The low bits of a vector: use the interrupt stack */
#define ON_ISTACK	1

static const struct {
	unsigned short vector;
	void (*entry)(void);
} vectors[] __initconst = {
	{ SCB_RESINSTR,	exc_reserved_instruction },
	{ SCB_XFC,	exc_customer_instruction },
	{ SCB_RESOP,	exc_reserved_operand },
	{ SCB_RESADDR,	exc_reserved_address },
	{ SCB_ACV,	exc_access_violation },
	{ SCB_TNV,	exc_not_valid },
	{ SCB_TRACE,	exc_trace },
	{ SCB_BPT,	exc_breakpoint },
	{ SCB_COMPAT,	exc_compatibility },
	{ SCB_ARITH,	exc_arithmetic },
	{ SCB_CHMK,	exc_system_call },
};

/* Before this, any exception stops the machine. */
void __init trap_init_early(void)
{
	int i;

	for (i = 0; i < SCB_SIZE / 4; i++)
		scb[i] = (unsigned long)irq_stubs + 4 * i;
	for (i = 0; i < ARRAY_SIZE(vectors); i++)
		scb[vectors[i].vector / 4] = (unsigned long)vectors[i].entry;

	scb[SCB_MCHK / 4]   = (unsigned long)exc_machine_check + ON_ISTACK;
	scb[SCB_KSNV / 4]   = (unsigned long)exc_stack_not_valid + ON_ISTACK;
	scb[SCB_POWER / 4]  = (unsigned long)exc_power_failure + ON_ISTACK;
	scb[SCB_CRD / 4]    = (unsigned long)exc_corrected_read + ON_ISTACK;
	scb[SCB_MEMERR / 4] = (unsigned long)exc_memory_error + ON_ISTACK;

	scb[SCB_EMULATE / 4] = USER_PAGE_EMULATE;
	scb[SCB_EMULATE_FPD / 4] = USER_PAGE_RESUME;

	mtpr(__pa(SCB_VIRT), PR_SCBB);
}

void __init trap_init(void)
{
}

/* ---- reports ---- */

/* An error that came on the interrupt stack has the kernel's SP saved. */
static unsigned long regs_sp(struct pt_regs *regs)
{
	if (user_mode(regs) || regs->vector == SCB_KSNV || regs->vector == SCB_MCHK ||
	    regs->vector == SCB_MEMERR || regs->vector == SCB_POWER)
		return regs->sp;
	return kernel_stack_pointer(regs);
}

static void show_code(struct pt_regs *regs)
{
	u8 code[24];
	int i;

	if (user_mode(regs)) {
		if (copy_from_user_nofault(code, (void __user *)regs->pc, sizeof(code)))
			return;
	} else if (copy_from_kernel_nofault(code, (void *)regs->pc, sizeof(code))) {
		return;
	}
	printk(KERN_DEFAULT "Code:");
	for (i = 0; i < sizeof(code); i++)
		printk(KERN_CONT " %02x", code[i]);
	printk(KERN_CONT "\n");
}

void show_regs(struct pt_regs *regs)
{
	int i;

	show_regs_print_info(KERN_DEFAULT);
	printk(KERN_DEFAULT "PC %08lx PSL %08lx vector %02lx %08lx %08lx\n",
	       regs->pc, regs->psl, regs->vector, regs->code, regs->param);
	if (!user_mode(regs))
		printk(KERN_DEFAULT "PC is at %pS\n", (void *)regs->pc);
	for (i = 0; i < 12; i += 6)
		printk(KERN_DEFAULT "r%-2d %08lx %08lx %08lx %08lx %08lx %08lx\n", i,
		       regs->r[i], regs->r[i + 1], regs->r[i + 2],
		       regs->r[i + 3], regs->r[i + 4], regs->r[i + 5]);
	printk(KERN_DEFAULT "ap  %08lx fp %08lx sp %08lx\n",
	       regs->ap, regs->fp, regs_sp(regs));
	show_code(regs);
	if (!user_mode(regs))
		show_call_trace(NULL, regs, KERN_DEFAULT);
}

void __noreturn die(const char *what, struct pt_regs *regs, long code)
{
	static int count;

	oops_enter();
	console_verbose();
	bust_spinlocks(1);
	pr_emerg("%s: %04lx [#%d]\n", what, code, ++count);
	show_regs(regs);
	notify_die(DIE_OOPS, what, regs, code, regs->vector, SIGSEGV);
	bust_spinlocks(0);
	add_taint(TAINT_DIE, LOCKDEP_NOW_UNRELIABLE);
	oops_exit();
	if (regs->vector == SCB_KSNV)
		panic("kernel stack overflow");
	if (in_interrupt())
		panic("Fatal exception in interrupt");
	if (panic_on_oops)
		panic("Fatal exception");
	make_task_dead(SIGSEGV);
}

/* ---- exceptions on the interrupt stack ---- */

unsigned long machine_check_state[2];

struct severe {
	const char *what;
	struct pt_regs *regs;
};

static void severe_die(void *arg)
{
	struct severe *s = arg;

	die(s->what, s->regs, s->regs->code);
}

/*
 * Not much fits on the interrupt stack. Use a kernel stack that is not in the
 * way: that for interrupts, unless it is the one in trouble.
 */
static void __noreturn die_severe(const char *what, struct pt_regs *regs)
{
	struct severe s = { what, regs };

	if (on_irq_stack(regs->sp))
		severe_die(&s);
	call_on_stack(severe_die, &s, irq_stack + ARRAY_SIZE(irq_stack));
	unreachable();
}

asmlinkage void do_severe(struct pt_regs *regs)
{
	const struct exception_table_entry *entry;

	switch (regs->vector) {
	case SCB_MCHK:
		/* A bus that did not answer; see vax_probe_readw(). */
		board_clear_errors();
		entry = search_exception_tables(regs->pc);
		if (entry && !user_mode(regs)) {
			regs->pc = entry->fixup;
			return;
		}
		pr_emerg("Machine check, code %02lx at %08lx, state %08lx %08lx\n",
			 regs->code, regs->param, machine_check_state[0],
			 machine_check_state[1]);
		die_severe("Machine check", regs);
	case SCB_MEMERR:
		/* A write that failed, some time ago */
		board_show_errors();
		board_clear_errors();
		return;
	case SCB_CRD:
		pr_warn_ratelimited("Memory error corrected\n");
		board_clear_errors();
		return;
	case SCB_POWER:
		die_severe("Power failure", regs);
	default:
		die_severe("Kernel stack not valid", regs);
	}
}

/* ---- exceptions on the kernel stack ---- */

static const struct {
	unsigned char signal;
	unsigned char code;
} arithmetic[] = {
	[1]  = { SIGFPE, FPE_INTOVF },	/* integer overflow */
	[2]  = { SIGFPE, FPE_INTDIV },
	[3]  = { SIGFPE, FPE_FLTOVF },	/* 3 to 5 were traps on early VAXen */
	[4]  = { SIGFPE, FPE_FLTDIV },
	[5]  = { SIGFPE, FPE_FLTUND },
	[6]  = { SIGFPE, FPE_INTOVF },	/* decimal overflow */
	[7]  = { SIGFPE, FPE_FLTSUB },	/* subscript of INDEX */
	[8]  = { SIGFPE, FPE_FLTOVF },	/* and these are faults */
	[9]  = { SIGFPE, FPE_FLTDIV },
	[10] = { SIGFPE, FPE_FLTUND },
};

#ifdef CONFIG_GENERIC_BUG
int is_valid_bugaddr(unsigned long addr)
{
	return addr >= PAGE_OFFSET;
}
#endif

static void trap_kernel(struct pt_regs *regs)
{
	const struct exception_table_entry *entry;

	if (regs->vector == SCB_BPT &&
	    report_bug(regs->pc, regs) == BUG_TRAP_TYPE_WARN) {
		regs->pc += 1;		/* the instruction has one byte */
		return;
	}
	entry = search_exception_tables(regs->pc);
	if (entry) {
		regs->pc = entry->fixup;
		regs->psl &= ~PSL_FPD;
		return;
	}
	die("Exception in the kernel", regs, regs->vector);
}

/* No other program runs in these two, as no page is fetched. */
static int try_user_cmpxchg32(struct pt_regs *regs, bool *equal)
{
	u32 __user *p = (u32 __user *)regs->r[0];
	u32 value;

	if (get_user(value, p))
		return -EFAULT;
	*equal = value == regs->r[1];
	if (*equal && put_user(regs->r[2], p))
		return -EFAULT;
	regs->r[3] = value;
	regs->pc = (unsigned long)user_cmpxchg_done;
	return 0;
}

static int try_user_cmpxchg64(struct pt_regs *regs, bool *equal)
{
	u64 __user *p = (u64 __user *)regs->r[0];
	u64 *old = (u64 *)&regs->r[2], *new = (u64 *)&regs->r[4], value;

	if (get_user(value, p))
		return -EFAULT;
	*equal = value == *old;
	if (*equal && put_user(*new, p))
		return -EFAULT;
	if (*equal) {
		regs->psl &= ~PSL_C;
		regs->pc = (unsigned long)user_cmpxchg64_stored;
	} else {
		*old = value;
		regs->pc = (unsigned long)user_cmpxchg64_done;
	}
	return 0;
}

/*
 * A program that is single-stepped came into cmpxchg32 or cmpxchg64 in the user
 * page. It would start again after each step, see restart_user_cmpxchg(). So
 * this step is the whole operation.
 *
 * Returns false if a page is missing. The program then gets the signal that it
 * gets without steps; or the page is there now, and the program starts again
 * and comes back here before anyone hears of this step.
 */
static bool finish_user_cmpxchg(struct pt_regs *regs)
{
	unsigned long function = inside_user_cmpxchg(regs->pc);
	unsigned long addr = regs->r[0];
	bool equal = false;
	int error, size;

	if (!function)
		return true;

	pagefault_disable();
	if (function == USER_PAGE_CMPXCHG64) {
		size = sizeof(u64);
		error = try_user_cmpxchg64(regs, &equal);
	} else {
		size = sizeof(u32);
		error = try_user_cmpxchg32(regs, &equal);
	}
	pagefault_enable();
	if (!error)
		return true;

	if (fetch_page(regs, addr, equal) && offset_in_page(addr) + size > PAGE_SIZE)
		fetch_page(regs, PAGE_ALIGN(addr), equal);
	return false;
}

static void trap_user(struct pt_regs *regs)
{
	void __user *pc;
	int signal = SIGILL, code = ILL_ILLOPC;

	if (regs->vector == SCB_TRACE && !finish_user_cmpxchg(regs))
		return;
	pc = (void __user *)regs->pc;
	switch (regs->vector) {
	case SCB_RESOP:
		code = ILL_ILLOPN;
		break;
	case SCB_RESADDR:
		code = ILL_ILLADR;
		break;
	case SCB_TRACE:
		signal = SIGTRAP;
		code = TRAP_TRACE;
		break;
	case SCB_BPT:
		signal = SIGTRAP;
		code = TRAP_BRKPT;
		break;
	case SCB_ARITH:
		signal = SIGFPE;
		code = FPE_FLTUNK;
		if (regs->param < ARRAY_SIZE(arithmetic) && regs->param) {
			signal = arithmetic[regs->param].signal;
			code = arithmetic[regs->param].code;
		}
		break;
	}
	force_sig_fault(signal, code, pc);
}

asmlinkage void noinstr do_trap(struct pt_regs *regs)
{
	irqentry_state_t state = irqentry_enter(regs);

	instrumentation_begin();
	if (!regs_irqs_disabled(regs))
		local_irq_enable();
	if (user_mode(regs))
		trap_user(regs);
	else
		trap_kernel(regs);
	local_irq_disable();
	instrumentation_end();

	irqentry_exit(regs, state);
}

/* ---- system calls ---- */

/*
 * The program came to an instruction that is left to software; see
 * user_page.S. On its stack are the opcode, the address of the instruction,
 * and ten longwords more; if it is to be resumed, only the address and PSL.
 * We never leave one half done.
 */
static void left_to_software(struct pt_regs *regs)
{
	bool resume = regs->param == SCB_EMULATE_FPD;
	unsigned long pc;

	if (IS_ENABLED(CONFIG_VAX_EMULATE) && !resume) {
		emulate_instruction(regs);
		return;
	}
	/* Undo what the processor did, to have the signal where it belongs. */
	if (!get_user(pc, (unsigned long __user *)regs->sp + !resume)) {
		regs->pc = pc;
		regs->sp += (resume ? 2 : 12) * sizeof(unsigned long);
	}
	force_sig_fault(SIGILL, ILL_ILLOPC, (void __user *)regs->pc);
}

static __always_inline bool from_emulation_vector(struct pt_regs *regs)
{
	return (regs->param == SCB_EMULATE || regs->param == SCB_EMULATE_FPD) &&
	       regs->pc - USER_PAGE < PAGE_SIZE;
}

asmlinkage void noinstr do_syscall(struct pt_regs *regs)
{
	unsigned long nr = regs->code;

	if (unlikely(regs->param) && from_emulation_vector(regs)) {
		irqentry_enter_from_user_mode(regs);
		instrumentation_begin();
		local_irq_enable();
		forget_syscall(regs);
		left_to_software(regs);
		local_irq_disable();
		instrumentation_end();
		irqentry_exit_to_user_mode(regs);
		return;
	}

	regs->r[0] = -ENOSYS;
	nr = syscall_enter_from_user_mode(regs, nr);

	instrumentation_begin();
	if (unlikely(regs->param)) {
		/* Not a system call */
		forget_syscall(regs);
	} else if (likely(nr < NR_syscalls)) {
		regs->r[0] = sys_call_table[nr](regs->r[1], regs->r[2], regs->r[3],
						regs->r[4], regs->r[5], regs->r[6]);
	}
	instrumentation_end();

	syscall_exit_to_user_mode(regs);
}

/* A new task, or a kernel thread that has become a program */
asmlinkage void noinstr return_to_user(struct pt_regs *regs)
{
	syscall_exit_to_user_mode(regs);
}
