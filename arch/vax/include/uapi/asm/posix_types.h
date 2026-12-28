/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_POSIX_TYPES_H
#define _UAPI_ASM_VAX_POSIX_TYPES_H

/* GCC for the VAX makes size_t an unsigned long, not an unsigned int. */
typedef unsigned long	__kernel_size_t;
typedef long		__kernel_ssize_t;
typedef long		__kernel_ptrdiff_t;
#define __kernel_size_t __kernel_size_t

#include <asm-generic/posix_types.h>

#endif /* _UAPI_ASM_VAX_POSIX_TYPES_H */
