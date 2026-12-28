/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The page in system space that programs can read and execute. The offsets of
 * cmpxchg32, cmpxchg64, the thread pointer and the version are ABI.
 */
#ifndef _ASM_VAX_USER_PAGE_H
#define _ASM_VAX_USER_PAGE_H

#include <asm/page.h>
#include <asm/ptrace.h>

#define USER_PAGE_CMPXCHG	(USER_PAGE + 0x000)
#define USER_PAGE_CMPXCHG64	(USER_PAGE + 0x080)
#define USER_PAGE_SIGTRAMP	(USER_PAGE + 0x100)
#define USER_PAGE_EMULATE	(USER_PAGE + 0x200)
#define USER_PAGE_RESUME	(USER_PAGE + 0x210)
#define USER_PAGE_TP		(USER_PAGE + 0xff0)
#define USER_PAGE_VERSION	(USER_PAGE + 0xffc)

#ifndef __ASSEMBLER__

#define user_page_tp	((unsigned long *)USER_PAGE_TP)

extern const char user_page_start[], user_page_end[];

/* In cmpxchg32: after its first instruction, and after the one that stores */
extern const char user_cmpxchg_begun[], user_cmpxchg_done[];
/* The same in cmpxchg64, where "done" is after the one that loads on failure */
extern const char user_cmpxchg64_begun[], user_cmpxchg64_stored[],
		  user_cmpxchg64_done[];

/*
 * In between, others may have changed the value. If pc is there, return where
 * the function begins, else 0.
 */
static inline unsigned long inside_user_cmpxchg(unsigned long pc)
{
	if (likely(pc - USER_PAGE >= USER_PAGE_SIGTRAMP - USER_PAGE))
		return 0;
	if (pc - (unsigned long)user_cmpxchg_begun <
	    user_cmpxchg_done - user_cmpxchg_begun)
		return USER_PAGE_CMPXCHG;
	if (pc - (unsigned long)user_cmpxchg64_begun <
	    user_cmpxchg64_done - user_cmpxchg64_begun &&
	    pc != (unsigned long)user_cmpxchg64_stored)
		return USER_PAGE_CMPXCHG64;
	return 0;
}

/*
 * A program that was interrupted there starts the function again: another thread,
 * another process or a signal handler may have changed the value.
 */
static __always_inline void restart_user_cmpxchg(struct pt_regs *regs)
{
	unsigned long begin = inside_user_cmpxchg(regs->pc);

	if (unlikely(begin))
		regs->pc = begin;
}

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_USER_PAGE_H */
