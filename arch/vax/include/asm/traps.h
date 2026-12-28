/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_TRAPS_H
#define _ASM_VAX_TRAPS_H

#include <linux/linkage.h>
#include <linux/types.h>

struct pt_regs;
struct task_struct;

/* entry.S */
void exc_access_violation(void);
void exc_not_valid(void);
void exc_reserved_instruction(void);
void exc_customer_instruction(void);
void exc_reserved_operand(void);
void exc_reserved_address(void);
void exc_trace(void);
void exc_breakpoint(void);
void exc_compatibility(void);
void exc_arithmetic(void);
void exc_system_call(void);
void exc_stack_not_valid(void);
void exc_power_failure(void);
void exc_corrected_read(void);
void exc_memory_error(void);
void exc_machine_check(void);
void ret_from_fork(void);
extern const char irq_stubs[];

/* called from there */
asmlinkage void do_page_fault(struct pt_regs *regs);
asmlinkage void do_trap(struct pt_regs *regs);
asmlinkage void do_syscall(struct pt_regs *regs);
asmlinkage void do_severe(struct pt_regs *regs);
asmlinkage void do_interrupt(struct pt_regs *regs);
asmlinkage void return_to_user(struct pt_regs *regs);

void show_call_trace(struct task_struct *task, struct pt_regs *regs, const char *loglvl);

/* fault.c */
bool fetch_page(struct pt_regs *regs, unsigned long addr, bool write);

/* emulate.c */
void emulate_instruction(struct pt_regs *regs);

/* board.c */
void board_show_errors(void);
void board_clear_errors(void);

#endif /* _ASM_VAX_TRAPS_H */
