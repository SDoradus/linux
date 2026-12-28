/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_LINKAGE_H
#define _ASM_VAX_LINKAGE_H

#define __ALIGN		.balign 4
#define __ALIGN_STR	".balign 4"

#ifdef __ASSEMBLER__

/*
 * A procedure for CALLS. It begins with a mask of the registers to save: what
 * C expects to survive is r6 to r11. AP, FP, SP and PC take care of
 * themselves.
 */
#define PROC(name, mask) \
	SYM_FUNC_START(name) ASM_NL \
	.word mask

#endif

#endif /* _ASM_VAX_LINKAGE_H */
