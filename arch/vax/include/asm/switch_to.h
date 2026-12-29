/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_SWITCH_TO_H
#define _ASM_VAX_SWITCH_TO_H

#include <linux/thread_info.h>
#include <asm/user_page.h>

struct task_struct *__switch_to(struct task_struct *prev, struct task_struct *next);

#define switch_to(prev, next, last)				\
do {								\
	*user_page_tp = (next)->thread.tp;			\
	(last) = __switch_to(prev, next);			\
} while (0)

#endif /* _ASM_VAX_SWITCH_TO_H */
