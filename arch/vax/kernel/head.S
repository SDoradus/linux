/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The first instructions. The boot program has read the image to KERNEL_LOAD
 * and jumps to its beginning with memory management off, at IPL 31, on the
 * interrupt stack. R11 is the address of its restart parameter block.
 */
#include <linux/init.h>
#include <linux/linkage.h>
#include <asm/asm-offsets.h>
#include <asm/page.h>
#include <asm/setup.h>
#include <asm/thread_info.h>
#include <asm/vaxregs.h>

	__HEAD
SYM_CODE_START(_start)
	brw	1f

	.org	_start + BOOT_PARAMS_OFFSET
SYM_DATA_START(boot_params)
	.long	BOOT_PARAMS_MAGIC
	.long	1
	.long	image_memory_size
	.long	0
	.long	0
	.space	COMMAND_LINE_SIZE
SYM_DATA_END(boot_params)

	/*
	 * Addresses relative to the PC, which the assembler prefers, are
	 * physical until memory management is on and virtual afterwards.
	 */
1:	mtpr	$IPL_HIGH,$PR_IPL
	movl	%r11,%r9

	/* The BSS: MOVC5 uses r0 to r5 and clears less than 64 KB at a time. */
	movab	__bss_start,%r6
	subl3	%r6,$__bss_stop - PAGE_OFFSET,%r7
2:	movl	$0x8000,%r8
	cmpl	%r7,%r8
	bgequ	3f
	movl	%r7,%r8
3:	movc5	$0,(%r6),$0,%r8,(%r6)
	addl2	%r8,%r6
	subl2	%r8,%r7
	bneq	2b

	/* Map the first 16 MB for the kernel only, to be written. */
	movl	$BOOT_SPT,%r1
	movl	$(HWPTE_V | HWPTE_KW | HWPTE_M),%r0
	movl	$(BOOT_MAPPED >> HWPAGE_SHIFT),%r2
4:	movl	%r0,(%r1)+
	incl	%r0
	sobgtr	%r2,4b
	mtpr	$BOOT_SPT,$PR_SBR
	mtpr	$(BOOT_MAPPED >> HWPAGE_SHIFT),$PR_SLR

	/*
	 * The same table serves P0, so that the next instruction is still
	 * there when memory management is on.
	 */
	mtpr	$(BOOT_SPT + PAGE_OFFSET),$PR_P0BR
	mtpr	$(BOOT_MAPPED >> HWPAGE_SHIFT),$PR_P0LR
	mtpr	$0,$PR_TBIA
	mtpr	$1,$PR_MAPEN
	jmp	*$5f

	/* Leave the interrupt stack for that of the first task. */
5:	movl	$ISTACK_TOP,%sp
	mtpr	$0,$PR_P0LR
	mtpr	$0x200000,$PR_P1LR
	mtpr	$0,$PR_TBIA
	mtpr	$init_stack + INIT_SP_OFFSET,$PR_KSP
	pushl	$(IPL_DISABLED << PSL_IPL_SHIFT)
	pushl	$6f
	rei
6:	mtpr	$ISTACK_TOP,$PR_ISP
	clrl	%fp
	clrl	%ap
	pushl	%r9
	calls	$1,vax_early_init
	calls	$0,start_kernel
	halt
SYM_CODE_END(_start)
