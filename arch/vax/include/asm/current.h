/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_CURRENT_H
#define _ASM_VAX_CURRENT_H

#ifndef __ASSEMBLER__

struct task_struct;

/* There is one processor, so a variable will do. __switch_to() sets it. */
extern struct task_struct *current_task;

#define current current_task

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_CURRENT_H */
