/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The page in system space that programs can read and execute. The offsets of
 * cmpxchg32, the thread pointer and the version are ABI.
 */
#ifndef _ASM_VAX_USER_PAGE_H
#define _ASM_VAX_USER_PAGE_H

#include <asm/page.h>

#define USER_PAGE_CMPXCHG	(USER_PAGE + 0x000)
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

struct pt_regs;

/* In between, others may have changed the value. */
#define inside_user_cmpxchg(regs)					\
	((regs)->pc - (unsigned long)user_cmpxchg_begun <		\
	 user_cmpxchg_done - user_cmpxchg_begun)

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_USER_PAGE_H */
