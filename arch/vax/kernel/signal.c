// SPDX-License-Identifier: GPL-2.0
/*
 * Signal delivery. The kernel sends the program to a few instructions in the
 * user page, which call the handler as an ordinary procedure and then do
 * rt_sigreturn.
 */
#include <linux/entry-common.h>
#include <linux/ptrace.h>
#include <linux/signal.h>
#include <linux/syscalls.h>
#include <linux/uaccess.h>
#include <asm/syscall.h>
#include <asm/ucontext.h>
#include <asm/user_page.h>

/* The length of CHMK $0 */
#define SYSCALL_SIZE	2

struct rt_sigframe {
	/* the arguments of the handler, which its RET removes */
	unsigned long sig;
	struct siginfo __user *pinfo;
	struct ucontext __user *puc;
	/* the stack pointer is here in rt_sigreturn */
	struct siginfo info;
	struct ucontext uc;
};

static int restore_sigcontext(struct pt_regs *regs, struct sigcontext __user *usc)
{
	unsigned long trace = PSL_TP;
	struct sigcontext sc;

	if (__copy_from_user(&sc, usc, sizeof(sc)))
		return -EFAULT;
	memcpy(regs->r, sc.sc_r, sizeof(regs->r));
	regs->ap = sc.sc_ap;
	regs->fp = sc.sc_fp;
	regs->sp = sc.sc_sp;
	regs->pc = sc.sc_pc;
	/*
	 * A trap can be pending from before the signal, or for this system
	 * call. And a debugger may have asked for a step since the call began.
	 */
	if (current->ptrace)
		trace |= PSL_T;
	regs->psl = (sc.sc_psl & (PSL_USER_MASK | PSL_TP)) | PSL_USER |
		    (regs->psl & trace);
	return 0;
}

static int setup_sigcontext(struct sigcontext __user *usc, struct pt_regs *regs)
{
	struct sigcontext sc;

	memcpy(sc.sc_r, regs->r, sizeof(sc.sc_r));
	sc.sc_ap = regs->ap;
	sc.sc_fp = regs->fp;
	sc.sc_sp = regs->sp;
	sc.sc_pc = regs->pc;
	sc.sc_psl = regs->psl;
	return __copy_to_user(usc, &sc, sizeof(sc));
}

SYSCALL_DEFINE0(rt_sigreturn)
{
	struct pt_regs *regs = current_pt_regs();
	struct rt_sigframe __user *frame;
	sigset_t set;

	/* Always make any pending restarted system calls return -EINTR */
	current->restart_block.fn = do_no_restart_syscall;

	frame = (struct rt_sigframe __user *)
		(regs->sp - offsetof(struct rt_sigframe, info));
	if (!access_ok(frame, sizeof(*frame)))
		goto bad;
	if (__copy_from_user(&set, &frame->uc.uc_sigmask, sizeof(set)))
		goto bad;
	set_current_blocked(&set);
	if (restore_sigcontext(regs, &frame->uc.uc_mcontext))
		goto bad;
	if (restore_altstack(&frame->uc.uc_stack))
		goto bad;

	/* No restart: this is where the signal came, not a system call. */
	forget_syscall(regs);
	return regs->r[0];

bad:
	force_sig(SIGSEGV);
	return 0;
}

static struct rt_sigframe __user *get_sigframe(struct ksignal *ksig, struct pt_regs *regs)
{
	unsigned long sp = sigsp(regs->sp, ksig);

	return (struct rt_sigframe __user *)((sp - sizeof(struct rt_sigframe)) & ~3UL);
}

static int setup_rt_frame(struct ksignal *ksig, sigset_t *set, struct pt_regs *regs)
{
	struct rt_sigframe __user *frame = get_sigframe(ksig, regs);
	int err = 0;

	if (!access_ok(frame, sizeof(*frame)))
		return -EFAULT;

	err |= __put_user(ksig->sig, &frame->sig);
	err |= __put_user(&frame->info, &frame->pinfo);
	err |= __put_user(&frame->uc, &frame->puc);
	err |= copy_siginfo_to_user(&frame->info, &ksig->info);
	err |= __put_user(0, &frame->uc.uc_flags);
	err |= __put_user(NULL, &frame->uc.uc_link);
	err |= __save_altstack(&frame->uc.uc_stack, regs->sp);
	err |= setup_sigcontext(&frame->uc.uc_mcontext, regs);
	err |= __copy_to_user(&frame->uc.uc_sigmask, set, sizeof(*set));
	if (err)
		return -EFAULT;

	regs->sp = (unsigned long)frame;
	regs->r[0] = (unsigned long)ksig->ka.sa.sa_handler;
	regs->pc = USER_PAGE_SIGTRAMP;
	regs->psl = PSL_USER;
	return 0;
}

static void handle_signal(struct ksignal *ksig, struct pt_regs *regs)
{
	sigset_t *oldset = sigmask_to_save();
	bool stepping = regs->psl & PSL_T;

	/* That was the debugger, and it may not want steps after the handler. */
	if (stepping && current->ptrace)
		user_disable_single_step(current);
	/* The handler may go on with the context by itself, without rt_sigreturn. */
	restart_user_cmpxchg(regs);
	signal_setup_done(setup_rt_frame(ksig, oldset, regs), ksig, stepping);
}

static void repeat_syscall(struct pt_regs *regs, unsigned long nr)
{
	regs->r[0] = nr;
	regs->pc -= SYSCALL_SIZE;
}

void arch_do_signal_or_restart(struct pt_regs *regs)
{
	struct ksignal ksig;
	bool handler = get_signal(&ksig);

	if (in_syscall(regs)) {
		switch ((long)regs->r[0]) {
		case -ERESTART_RESTARTBLOCK:
			if (handler)
				regs->r[0] = -EINTR;
			else
				repeat_syscall(regs, __NR_restart_syscall);
			break;
		case -ERESTARTNOHAND:
			if (handler)
				regs->r[0] = -EINTR;
			else
				repeat_syscall(regs, regs->code);
			break;
		case -ERESTARTSYS:
			if (handler && !(ksig.ka.sa.sa_flags & SA_RESTART))
				regs->r[0] = -EINTR;
			else
				repeat_syscall(regs, regs->code);
			break;
		case -ERESTARTNOINTR:
			repeat_syscall(regs, regs->code);
			break;
		}
		forget_syscall(regs);
	}

	if (handler)
		handle_signal(&ksig, regs);
	else
		restore_saved_sigmask();
}
