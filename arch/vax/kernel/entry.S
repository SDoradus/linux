/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Ways into the kernel, and between its stacks.
 *
 * The processor pushes PSL and PC on the kernel stack, and one or two
 * parameters for some exceptions. The code here completes that to a struct
 * pt_regs, with interrupts off, and calls C.
 */
#include <linux/export.h>
#include <linux/linkage.h>
#include <asm/asm-offsets.h>
#include <asm/setup.h>
#include <asm/thread_info.h>
#include <asm/unistd.h>
#include <asm/vaxregs.h>

#define ALL_REGS	0x3fff		/* r0 to r11, AP, FP: for PUSHR and POPR */

	.section .entry.text,"ax"

.globl __entry_text_start
__entry_text_start:

/* The stack has: vector, code, param, PC, PSL. Call C with the registers. */
.macro CALL_WITH_REGS handler
	mfpr	$PR_USP,-(%sp)
	pushr	$ALL_REGS
	pushl	%sp
	calls	$1,\handler
.endm

.macro EXCEPTION name, vector, params, handler
SYM_CODE_START(\name)
	mtpr	$IPL_DISABLED,$PR_IPL
	.if	\params == 0
	clrq	-(%sp)
	.elseif	\params == 1
	clrl	-(%sp)
	.endif
	pushl	$\vector
	CALL_WITH_REGS \handler
	brw	ret_from_exception
SYM_CODE_END(\name)
.endm

EXCEPTION exc_access_violation, SCB_ACV, 2, do_page_fault
EXCEPTION exc_not_valid, SCB_TNV, 2, do_page_fault
EXCEPTION exc_reserved_instruction, SCB_RESINSTR, 0, do_trap
EXCEPTION exc_customer_instruction, SCB_XFC, 0, do_trap
EXCEPTION exc_reserved_operand, SCB_RESOP, 0, do_trap
EXCEPTION exc_reserved_address, SCB_RESADDR, 0, do_trap
EXCEPTION exc_trace, SCB_TRACE, 0, do_trap
EXCEPTION exc_breakpoint, SCB_BPT, 0, do_trap
EXCEPTION exc_compatibility, SCB_COMPAT, 1, do_trap
EXCEPTION exc_arithmetic, SCB_ARITH, 1, do_trap

/* A system call: CHMK pushed its operand. The number is in r0. */
SYM_CODE_START(exc_system_call)
	mtpr	$IPL_DISABLED,$PR_IPL
	pushl	%r0
	pushl	$SCB_CHMK
	CALL_WITH_REGS do_syscall
SYM_INNER_LABEL(ret_from_exception, SYM_L_GLOBAL)
	popr	$ALL_REGS
	mtpr	(%sp)+,$PR_USP
	addl2	$12,%sp
	rei
SYM_CODE_END(exc_system_call)

/*
 * A new task starts here, returning from __switch_to() with the task before it
 * in r0. copy_thread() made the frame: r6 is a kernel thread's function
 * and r7 its argument.
 */
SYM_CODE_START(ret_from_fork)
	pushl	%r0
	calls	$1,schedule_tail
	tstl	%r6
	beql	1f
	pushl	%r7
	calls	$1,(%r6)
1:	pushl	%sp
	calls	$1,return_to_user
	brw	ret_from_exception
SYM_CODE_END(ret_from_fork)

/*
 * Interrupts, one stub of four bytes for each vector. The address that BSBW
 * pushes says which it was.
 */
	.balign	4
SYM_CODE_START(irq_stubs)
	.rept	SCB_SIZE / 4
	bsbw	irq_common
	nop
	.endr
SYM_CODE_END(irq_stubs)

SYM_CODE_START(irq_common)
	mtpr	$IPL_DISABLED,$PR_IPL
	clrl	-(%sp)
	subl3	$irq_stubs + 3,4(%sp),-(%sp)
	CALL_WITH_REGS do_interrupt
	brw	ret_from_exception
SYM_CODE_END(irq_common)

/*
 * Errors that the processor reports on the interrupt stack, because the kernel
 * stack may not be there. The SP saved is that of the kernel.
 */
.macro SEVERE name, vector
SYM_CODE_START(\name)
	clrq	-(%sp)
	pushl	$\vector
	brw	severe_common
SYM_CODE_END(\name)
.endm

SEVERE exc_stack_not_valid, SCB_KSNV
SEVERE exc_power_failure, SCB_POWER
SEVERE exc_corrected_read, SCB_CRD
SEVERE exc_memory_error, SCB_MEMERR

/* CVAX: length 16, code, address, two longwords of internal state, PC, PSL */
SYM_CODE_START(exc_machine_check)
	movq	12(%sp),machine_check_state
	movq	4(%sp),12(%sp)
	addl2	$12,%sp
	pushl	$SCB_MCHK
SYM_INNER_LABEL(severe_common, SYM_L_LOCAL)
	mfpr	$PR_KSP,-(%sp)
	pushr	$ALL_REGS
	pushl	%sp
	calls	$1,do_severe
	popr	$ALL_REGS
	addl2	$16,%sp
	rei
SYM_CODE_END(exc_machine_check)

.globl __entry_text_end
__entry_text_end:

	.text

/*
 * struct task_struct *__switch_to(prev, next)
 *
 * CALLS has saved all that the C code of prev wants to find again, and FP
 * points to it. RET restores the same for next.
 */
PROC(__switch_to, 0x0fc0)
	movl	4(%ap),%r0
	movl	8(%ap),%r1
	movl	%fp,TASK_THREAD_FP(%r0)
	movl	%r1,current_task
	movl	TASK_THREAD_FP(%r1),%fp
	ret
SYM_FUNC_END(__switch_to)

/*
 * void call_on_stack(void (*func)(void *), void *arg, void *top)
 *
 * RET takes the stack pointer from FP, so it comes back by itself.
 */
PROC(call_on_stack, 0)
	movl	4(%ap),%r0
	movl	8(%ap),%r1
	movl	12(%ap),%sp
	pushl	%r1
	calls	$1,(%r0)
	ret
SYM_FUNC_END(call_on_stack)

/*
 * void load_process_space(struct pcb *pcb, unsigned long pcb_phys)
 *
 * Change P0 and P1 to those in the process control block. LDPCTX is the one
 * instruction that empties only the process half of the translation buffer.
 * It loads all registers too, but here only the stack counts; and it changes
 * USP, which every return to a program sets again.
 */
PROC(load_process_space, 0x0fc0)
	movl	4(%ap),%r0
	movl	%sp,PCB_KSP(%r0)
	movl	%fp,PCB_FP(%r0)
	movpsl	PCB_PSL(%r0)
	movab	1f,PCB_PC(%r0)
	mtpr	8(%ap),$PR_PCBB
	ldpctx
	rei
1:	ret
SYM_FUNC_END(load_process_space)

/* void flush_icache_range(start, end): REI empties the instruction buffer. */
PROC(flush_icache_range, 0)
	movpsl	-(%sp)
	pushab	1f
	rei
1:	ret
SYM_FUNC_END(flush_icache_range)
EXPORT_SYMBOL(flush_icache_range)
