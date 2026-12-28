/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The contents of the page at 0x80001000, which setup_arch() copies there.
 * Programs can read and execute it. The offsets are ABI, except for that of
 * the signal trampoline.
 */
#include <linux/init.h>
#include <linux/linkage.h>
#include <asm/user_page.h>
#include <asm/vaxregs.h>
#include <asm/unistd.h>

	.section .init.rodata,"a"
	.balign 4
SYM_DATA_START(user_page_start)

	/*
	 * cmpxchg32, called with JSB. r0: address, r1: old, r2: new. Returns
	 * the previous value in r0 and changes r3. If the program is
	 * interrupted between "begun" and "done", it starts again.
	 */
1:	movl	(%r0),%r3
2:	cmpl	%r3,%r1
	bneq	4f
	movl	%r2,(%r0)
3:
4:	movl	%r3,%r0
	rsb

	.globl	user_cmpxchg_begun, user_cmpxchg_done
	.set	user_cmpxchg_begun, USER_PAGE + (2b - 1b)
	.set	user_cmpxchg_done, USER_PAGE + (3b - 1b)

	/*
	 * cmpxchg64, called with JSB. r0: address, r2 and r3: old, r4 and r5:
	 * new. C is clear if it stored; else C is set, and r2 and r3 are the
	 * present value. It starts again if the program is interrupted between
	 * "begun" and "done", except at "stored". MOVQ is never half done: the
	 * processor tests both pages first if there are two, and interrupts
	 * come between instructions. If it loads and there is a page fault, r2
	 * and r3 are still the old value.
	 */
	.org	user_page_start + USER_PAGE_CMPXCHG64 - USER_PAGE
1:	cmpl	(%r0),%r2
2:	bneq	4f
	cmpl	4(%r0),%r3
	bneq	4f
	movq	%r4,(%r0)		/* C stays clear */
3:	rsb
4:	movq	(%r0),%r2
5:	bispsw	$PSL_C
	rsb

	.globl	user_cmpxchg64_begun, user_cmpxchg64_stored, user_cmpxchg64_done
	.set	user_cmpxchg64_begun, USER_PAGE_CMPXCHG64 + (2b - 1b)
	.set	user_cmpxchg64_stored, USER_PAGE_CMPXCHG64 + (3b - 1b)
	.set	user_cmpxchg64_done, USER_PAGE_CMPXCHG64 + (5b - 1b)

	/*
	 * Signal delivery. The stack pointer is at the three arguments of the
	 * handler, with its address in r0. RET removes them, and the rest of
	 * the frame is above.
	 */
	.org	user_page_start + USER_PAGE_SIGTRAMP - USER_PAGE
	calls	$3,(%r0)
	movl	$__NR_rt_sigreturn,%r0
	chmk	$0

	/*
	 * Instructions that this processor leaves to software: packed decimal,
	 * EDITPC, CRC and more. It decodes them, pushes 12 longwords on the
	 * program's stack, and comes here in the program's mode. The kernel does
	 * the rest, see left_to_software().
	 */
	.org	user_page_start + USER_PAGE_EMULATE - USER_PAGE
	chmk	$SCB_EMULATE
	halt
	/* The same if "first part done" was set */
	.org	user_page_start + USER_PAGE_RESUME - USER_PAGE
	chmk	$SCB_EMULATE_FPD
	halt

	.org	user_page_start + USER_PAGE_TP - USER_PAGE
	.long	0

	.org	user_page_start + USER_PAGE_VERSION - USER_PAGE
	.long	2			/* 2: cmpxchg64 */
SYM_DATA_END_LABEL(user_page_start, SYM_L_GLOBAL, user_page_end)
