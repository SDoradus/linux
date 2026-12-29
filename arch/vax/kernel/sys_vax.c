// SPDX-License-Identifier: GPL-2.0
#include <linux/sched.h>
#include <linux/syscalls.h>
#include <asm/cacheflush.h>
#include <asm/syscalls.h>
#include <asm/user_page.h>

SYSCALL_DEFINE1(set_thread_area, unsigned long, tp)
{
	current->thread.tp = tp;
	*user_page_tp = tp;
	return 0;
}

/* The REI on the way back to the program empties the instruction buffer. */
SYSCALL_DEFINE3(cacheflush, unsigned long, addr, unsigned long, len, int, flags)
{
	return flags ? -EINVAL : 0;
}
