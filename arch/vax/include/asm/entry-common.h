/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_ENTRY_COMMON_H
#define _ASM_VAX_ENTRY_COMMON_H

#include <asm/ptrace.h>
#include <asm/stacktrace.h>
#include <asm/user_page.h>

static __always_inline void arch_exit_to_user_mode_prepare(struct pt_regs *regs,
							   unsigned long ti_work)
{
	restart_user_cmpxchg(regs);
}
#define arch_exit_to_user_mode_prepare arch_exit_to_user_mode_prepare

#endif /* _ASM_VAX_ENTRY_COMMON_H */
