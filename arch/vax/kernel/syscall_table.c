// SPDX-License-Identifier: GPL-2.0
#include <linux/syscalls.h>
#include <asm/syscall.h>
#include <asm/syscalls.h>
#include <asm/unistd.h>

#define sys_mmap2 sys_mmap_pgoff

#define __SYSCALL_WITH_COMPAT(nr, native, compat)	__SYSCALL(nr, native)
#define __SYSCALL(nr, call)				[nr] = (syscall_fn_t)(void *)(call),

const syscall_fn_t sys_call_table[__NR_syscalls] = {
	[0 ... __NR_syscalls - 1] = (syscall_fn_t)(void *)sys_ni_syscall,
#include <asm/syscall_table_32.h>
};
