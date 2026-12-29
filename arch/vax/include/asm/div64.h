/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_DIV64_H
#define _ASM_VAX_DIV64_H

#include <linux/types.h>

/* lib/div64.c: divides *n in place and returns the remainder */
#define __div64_32 __div64_32
uint32_t __div64_32(uint64_t *n, uint32_t base);

#include <asm-generic/div64.h>

#endif /* _ASM_VAX_DIV64_H */
