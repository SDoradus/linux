/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_PTRACE_H
#define _UAPI_ASM_VAX_PTRACE_H

#ifndef __ASSEMBLER__

#define PTRACE_SYSEMU			31
#define PTRACE_SYSEMU_SINGLESTEP	32

/*
 * The registers as debuggers and core dumps see them (NT_PRSTATUS), in the
 * order of their numbers. orig_r0 is the number of the system call that the
 * program is in, or -1. If a signal interrupted one that is to be repeated, a
 * debugger that makes the program do something else sets it to -1, and later
 * back.
 */
struct user_regs_struct {
	unsigned long r[12];		/* r0 to r11 */
	unsigned long ap;
	unsigned long fp;
	unsigned long sp;
	unsigned long pc;
	unsigned long psl;
	unsigned long orig_r0;
};

#endif /* __ASSEMBLER__ */

#endif /* _UAPI_ASM_VAX_PTRACE_H */
