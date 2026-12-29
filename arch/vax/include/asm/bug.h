/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_BUG_H
#define _ASM_VAX_BUG_H

#ifdef CONFIG_BUG

#ifdef CONFIG_DEBUG_BUGVERBOSE
#define __BUG_ENTRY_LINE	"	.long %c0\n	.word %c1\n"
#else
#define __BUG_ENTRY_LINE
#endif

/* A breakpoint instruction, which kernel code does not have otherwise */
#define __BUG_FLAGS(flags)					\
do {									\
	asm volatile("1:	bpt\n"					\
		     ".pushsection __bug_table,\"aw\"\n"		\
		     "2:	.long 1b\n"				\
		     __BUG_ENTRY_LINE					\
		     "	.word %c2\n"					\
		     "	.org 2b+%c3\n"					\
		     ".popsection"					\
		     : : "i" (__FILE__), "i" (__LINE__), "i" (flags),	\
			 "i" (sizeof(struct bug_entry)));		\
} while (0)

#define BUG()								\
do {									\
	__BUG_FLAGS(0);							\
	unreachable();							\
} while (0)
#define HAVE_ARCH_BUG

#define __WARN_FLAGS(flags)	__BUG_FLAGS(BUGFLAG_WARNING | (flags))

#endif /* CONFIG_BUG */

#include <asm-generic/bug.h>

struct pt_regs;
void __noreturn die(const char *what, struct pt_regs *regs, long code);

#endif /* _ASM_VAX_BUG_H */
