/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The VAX architecture as the kernel sees it: internal processor registers,
 * the processor status longword, and the vectors in the system control block.
 */
#ifndef _ASM_VAX_VAXREGS_H
#define _ASM_VAX_VAXREGS_H

/* Internal processor registers, for MTPR and MFPR */
#define PR_KSP		0	/* kernel stack pointer */
#define PR_USP		3	/* user stack pointer */
#define PR_ISP		4	/* interrupt stack pointer */
#define PR_P0BR		8	/* P0 page table: base, a virtual address, and length */
#define PR_P0LR		9
#define PR_P1BR		10	/* the same for P1 */
#define PR_P1LR		11
#define PR_SBR		12	/* system page table: physical base, and length */
#define PR_SLR		13
#define PR_PCBB		16	/* process control block, physical */
#define PR_SCBB		17	/* system control block, physical */
#define PR_IPL		18	/* interrupt priority level */
#define PR_ASTLVL	19
#define PR_SIRR		20	/* software interrupt request */
#define PR_SISR		21	/* software interrupt summary */
#define PR_ICCS		24	/* interval clock control and status */
#define PR_TODR		27	/* time of day */
#define PR_RXCS		32	/* console receiver status and data */
#define PR_RXDB		33
#define PR_TXCS		34	/* console transmitter status and data */
#define PR_TXDB		35
#define PR_CADR		37	/* CVAX: cache disable */
#define PR_MSER		39	/* CVAX: memory system error */
#define PR_CONPC	42	/* CVAX: PC and PSL at the last halt */
#define PR_CONPSL	43
#define PR_IORESET	55	/* CVAX: initialize the I/O bus */
#define PR_MAPEN	56	/* memory management enable */
#define PR_TBIA		57	/* translation buffer invalidate all, and single */
#define PR_TBIS		58
#define PR_SID		62	/* system identification */

/* Processor status longword; the low byte is the user's */
#define PSL_C		0x00000001
#define PSL_V		0x00000002
#define PSL_Z		0x00000004
#define PSL_N		0x00000008
#define PSL_T		0x00000010	/* trace trap after each instruction */
#define PSL_IV		0x00000020	/* trap on integer overflow, */
#define PSL_FU		0x00000040	/* floating underflow, */
#define PSL_DV		0x00000080	/* decimal overflow */
#define PSL_IPL		0x001f0000
#define PSL_IPL_SHIFT	16
#define PSL_PRVMOD	0x00c00000	/* previous access mode */
#define PSL_CURMOD	0x03000000	/* current access mode; 0 is kernel */
#define PSL_IS		0x04000000	/* on the interrupt stack */
#define PSL_FPD		0x08000000	/* first part done: resume the instruction */
#define PSL_TP		0x40000000	/* trace trap pending */
#define PSL_CM		0x80000000	/* compatibility mode */

#define PSL_USER	(PSL_CURMOD | PSL_PRVMOD)
/* What a debugger or a signal handler may change of its program's PSL */
#define PSL_USER_MASK	(0xff | PSL_FPD)

/* Interrupt priority levels */
#define IPL_ENABLED	0
#define IPL_DISABLED	0x18	/* above all devices, below memory errors */
#define IPL_HIGH	0x1f

/* Vectors: offsets in the system control block */
#define SCB_MCHK	0x04	/* machine check */
#define SCB_KSNV	0x08	/* kernel stack not valid */
#define SCB_POWER	0x0c	/* power failure */
#define SCB_RESINSTR	0x10	/* reserved or privileged instruction */
#define SCB_XFC		0x14	/* customer reserved instruction */
#define SCB_RESOP	0x18	/* reserved operand */
#define SCB_RESADDR	0x1c	/* reserved addressing mode */
#define SCB_ACV		0x20	/* access control violation */
#define SCB_TNV		0x24	/* translation not valid */
#define SCB_TRACE	0x28	/* trace trap */
#define SCB_BPT		0x2c	/* breakpoint instruction */
#define SCB_COMPAT	0x30	/* compatibility mode */
#define SCB_ARITH	0x34	/* arithmetic trap */
#define SCB_CHMK	0x40	/* change mode to kernel: system calls */
#define SCB_CHME	0x44
#define SCB_CHMS	0x48
#define SCB_CHMU	0x4c
#define SCB_CRD		0x54	/* corrected read data */
#define SCB_MEMERR	0x60	/* memory error, such as a failed write */
#define SCB_SSC_TIMER0	0x78	/* our choice; the timers have vector registers */
#define SCB_SSC_TIMER1	0x7c
#define SCB_SOFTWARE	0x80	/* software interrupts, 4 bytes for each level */
#define SCB_CLOCK	0xc0	/* interval clock */
#define SCB_EMULATE	0xc8	/* emulated instruction, in the user's mode */
#define SCB_EMULATE_FPD	0xcc
#define SCB_CONSOLE_RX	0xf8
#define SCB_CONSOLE_TX	0xfc
#define SCB_QBUS	0x200	/* devices on the Q-bus: this and their vector */
#define SCB_SIZE	0x400

/* The parameter of an access control violation or a translation fault */
#define FAULT_LENGTH	1	/* beyond the end of a page table */
#define FAULT_PTE	2	/* on the way to the page table entry */
#define FAULT_WRITE	4	/* a write or modify */

/* A hardware page table entry, for 512 bytes */
#define HWPTE_V		0x80000000	/* valid */
#define HWPTE_KW	0x10000000	/* kernel may write, user has no access */
#define HWPTE_KR	0x18000000	/* kernel may read, user has no access */
#define HWPTE_UW	0x20000000	/* all may write */
#define HWPTE_URKW	0x70000000	/* user may read, kernel may write */
#define HWPTE_UR	0x78000000	/* all may read */
#define HWPTE_M		0x04000000	/* modified */
#define HWPTE_PFN	0x001fffff

#ifndef __ASSEMBLER__

#define mtpr(value, reg) \
	asm volatile("mtpr %0,%1" : : "g" (value), "n" (reg) : "memory", "cc")

#define mfpr(reg)							\
({									\
	unsigned long __ipr;						\
	asm volatile("mfpr %1,%0" : "=g" (__ipr) : "n" (reg) : "memory", "cc"); \
	__ipr;								\
})

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_VAXREGS_H */
