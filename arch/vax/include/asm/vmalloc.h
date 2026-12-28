/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_VMALLOC_H
#define _ASM_VAX_VMALLOC_H

/* The part of the vmalloc area for kernel stacks, see paging_init() */
extern unsigned long vmap_stack_start;
#define VMAP_STACK_START	vmap_stack_start
#define VMAP_STACK_END		VMALLOC_START

#endif /* _ASM_VAX_VMALLOC_H */
