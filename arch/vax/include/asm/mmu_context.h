/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_MMU_CONTEXT_H
#define _ASM_VAX_MMU_CONTEXT_H

#include <linux/mm_types.h>
#include <asm-generic/mm_hooks.h>

static inline int init_new_context(struct task_struct *tsk, struct mm_struct *mm)
{
	mm->context.window = NULL;
	return 0;
}
#define init_new_context init_new_context

void destroy_context(struct mm_struct *mm);
#define destroy_context destroy_context

void switch_mm(struct mm_struct *prev, struct mm_struct *next, struct task_struct *tsk);

#include <asm-generic/mmu_context.h>

#endif /* _ASM_VAX_MMU_CONTEXT_H */
