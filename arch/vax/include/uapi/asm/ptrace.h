/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_PTRACE_H
#define _UAPI_ASM_VAX_PTRACE_H

#ifndef __ASSEMBLER__

#define PTRACE_SYSEMU			31
#define PTRACE_SYSEMU_SINGLESTEP	32

/*
 * The registers as debuggers and core dumps see them (NT_PRSTATUS), in the
 * order of their numbers.
 */
struct user_regs_struct {
	unsigned long r[12];		/* r0 to r11 */
	unsigned long ap;
	unsigned long fp;
	unsigned long sp;
	unsigned long pc;
	unsigned long psl;
};

#endif /* __ASSEMBLER__ */

#endif /* _UAPI_ASM_VAX_PTRACE_H */
