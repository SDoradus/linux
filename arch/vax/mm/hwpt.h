/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _VAX_MM_HWPT_H
#define _VAX_MM_HWPT_H

/* The process control block as LDPCTX wants it */
struct pcb {
	unsigned long	ksp, esp, ssp, usp;
	unsigned long	r[12];
	unsigned long	ap;
	unsigned long	fp;
	unsigned long	pc;
	unsigned long	psl;
	unsigned long	p0br;
	unsigned long	p0lr;		/* with ASTLVL in bits 24 to 26 */
	unsigned long	p1br;
	unsigned long	p1lr;
};

/* entry.S */
void load_process_space(struct pcb *pcb, unsigned long pcb_phys);

#endif /* _VAX_MM_HWPT_H */
