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
	.long	1
SYM_DATA_END_LABEL(user_page_start, SYM_L_GLOBAL, user_page_end)
