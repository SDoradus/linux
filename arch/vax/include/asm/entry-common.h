/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_ENTRY_COMMON_H
#define _ASM_VAX_ENTRY_COMMON_H

#include <asm/ptrace.h>
#include <asm/stacktrace.h>
#include <asm/user_page.h>

/*
 * A program that was interrupted inside cmpxchg32 in the user page starts it
 * again: another thread or a signal handler may have changed the value.
 */
static __always_inline void arch_exit_to_user_mode_prepare(struct pt_regs *regs,
							   unsigned long ti_work)
{
	if (regs->pc - (unsigned long)user_cmpxchg_begun <
	    user_cmpxchg_done - user_cmpxchg_begun)
		regs->pc = USER_PAGE_CMPXCHG;
}
#define arch_exit_to_user_mode_prepare arch_exit_to_user_mode_prepare

#endif /* _ASM_VAX_ENTRY_COMMON_H */
