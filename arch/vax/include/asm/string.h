/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_STRING_H
#define _ASM_VAX_STRING_H

/*
 * The compiler uses MOVC3 by itself for small copies of a known size. These
 * use it, and its relatives, for any size.
 */
#define __HAVE_ARCH_MEMCPY
void *memcpy(void *to, const void *from, __kernel_size_t n);
#define __HAVE_ARCH_MEMMOVE
void *memmove(void *to, const void *from, __kernel_size_t n);
#define __HAVE_ARCH_MEMSET
void *memset(void *to, int c, __kernel_size_t n);
#define __HAVE_ARCH_MEMCMP
int memcmp(const void *a, const void *b, __kernel_size_t n);

#endif /* _ASM_VAX_STRING_H */
