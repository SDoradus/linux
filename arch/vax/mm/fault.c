// SPDX-License-Identifier: GPL-2.0
/*
 * Access control violations and translation faults. The processor says which
 * address, and whether to write. It has undone what the instruction did to
 * registers, so the program can go on with the same instruction.
 */
#include <linux/entry-common.h>
#include <linux/extable.h>
#include <linux/mm.h>
#include <linux/perf_event.h>
#include <linux/sched/signal.h>
#include <linux/uaccess.h>
#include <asm/bug.h>
#include <asm/traps.h>

static void bad_kernel_access(struct pt_regs *regs, unsigned long addr)
{
	const struct exception_table_entry *entry = search_exception_tables(regs->pc);

	if (entry) {
		regs->pc = entry->fixup;
		/* A string instruction is not to be resumed. */
		regs->psl &= ~PSL_FPD;
		return;
	}
	pr_emerg("Cannot %s address %08lx\n",
		 regs->code & FAULT_WRITE ? "write to" : "read from", addr);
	die(addr < PAGE_SIZE ? "Null pointer" : "Bad address", regs, regs->code);
}

/*
 * Fetch a page for the program, or for the kernel on its behalf. Returns false if
 * that did not work and there is a signal, or an exception that was fixed up.
 */
bool fetch_page(struct pt_regs *regs, unsigned long addr, bool write)
{
	unsigned int flags = FAULT_FLAG_DEFAULT;
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;
	int si_code = SEGV_MAPERR;
	vm_fault_t ret;

	/* The page table windows do not reach what is between P0 and P1. */
	if (addr >= TASK_SIZE || (addr >= p0_end && addr < P1_START))
		goto bad;
	if (faulthandler_disabled() || !mm)
		goto bad;

	perf_sw_event(PERF_COUNT_SW_PAGE_FAULTS, 1, regs, addr);
	if (user_mode(regs))
		flags |= FAULT_FLAG_USER;
	if (write)
		flags |= FAULT_FLAG_WRITE;

retry:
	vma = lock_mm_and_find_vma(mm, addr, regs);
	if (!vma)
		goto bad;

	if (!(vma->vm_flags & (flags & FAULT_FLAG_WRITE ? VM_WRITE : VM_ACCESS_FLAGS))) {
		mmap_read_unlock(mm);
		si_code = SEGV_ACCERR;
		goto bad;
	}

	ret = handle_mm_fault(vma, addr, flags, regs);

	if (fault_signal_pending(ret, regs)) {
		if (!user_mode(regs))
			bad_kernel_access(regs, addr);
		return false;
	}
	if (ret & VM_FAULT_COMPLETED)
		return true;
	if (ret & VM_FAULT_RETRY) {
		flags |= FAULT_FLAG_TRIED;
		goto retry;
	}
	mmap_read_unlock(mm);

	if (likely(!(ret & VM_FAULT_ERROR)))
		return true;
	if (!user_mode(regs)) {
		bad_kernel_access(regs, addr);
		return false;
	}
	if (ret & VM_FAULT_OOM)
		pagefault_out_of_memory();
	else if (ret & (VM_FAULT_SIGBUS | VM_FAULT_HWPOISON))
		force_sig_fault(SIGBUS, BUS_ADRERR, (void __user *)addr);
	else
		force_sig_fault(SIGSEGV, SEGV_ACCERR, (void __user *)addr);
	return false;

bad:
	if (user_mode(regs))
		force_sig_fault(SIGSEGV, si_code, (void __user *)addr);
	else
		bad_kernel_access(regs, addr);
	return false;
}

asmlinkage void noinstr do_page_fault(struct pt_regs *regs)
{
	irqentry_state_t state = irqentry_enter(regs);
	unsigned long addr = regs->param;
	struct mm_struct *mm = current->mm;

	instrumentation_begin();
	if (addr >= TASK_SIZE || !mm ||
	    !hwpt_fault(mm, addr, regs->code & FAULT_WRITE)) {
		if (!regs_irqs_disabled(regs))
			local_irq_enable();
		fetch_page(regs, addr, regs->code & FAULT_WRITE);
		local_irq_disable();
	}
	instrumentation_end();

	irqentry_exit(regs, state);
}
