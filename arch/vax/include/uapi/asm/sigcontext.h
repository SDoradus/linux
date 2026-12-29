/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_SIGCONTEXT_H
#define _UAPI_ASM_VAX_SIGCONTEXT_H

/* The same layout as struct user_regs_struct. */
struct sigcontext {
	unsigned long sc_r[12];		/* r0 to r11 */
	unsigned long sc_ap;
	unsigned long sc_fp;
	unsigned long sc_sp;
	unsigned long sc_pc;
	unsigned long sc_psl;
};

#endif /* _UAPI_ASM_VAX_SIGCONTEXT_H */
