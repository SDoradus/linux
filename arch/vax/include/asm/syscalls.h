/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_SYSCALLS_H
#define _ASM_VAX_SYSCALLS_H

#include <asm-generic/syscalls.h>

asmlinkage long sys_set_thread_area(unsigned long tp);
asmlinkage long sys_cacheflush(unsigned long addr, unsigned long len, int flags);

#endif /* _ASM_VAX_SYSCALLS_H */
