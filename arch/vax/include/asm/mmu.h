/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_MMU_H
#define _ASM_VAX_MMU_H

struct hwpt_window;

typedef struct {
	struct hwpt_window *window;	/* hardware page tables, or NULL */
} mm_context_t;

#endif /* _ASM_VAX_MMU_H */
