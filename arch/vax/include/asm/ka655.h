/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The KA655 processor board of the MicroVAX 3900 around its CVAX processor.
 * Reference: KA655 CPU Module Technical Manual, EK-KA655-TM.
 */
#ifndef _ASM_VAX_KA655_H
#define _ASM_VAX_KA655_H

/* CQBIC, the Q-bus adapter: physical address, and offsets */
#define CQBIC_PHYS	0x20080000
#define CQBIC_SCR	0x00		/* system configuration */
#define CQBIC_DSER	0x04		/* DMA system error; write ones to clear */
#define  DSER_ERRORS	0xc0bd
#define CQBIC_MEAR	0x08		/* address of a failed access to the bus, */
#define CQBIC_SEAR	0x0c		/* and of one from it */
#define CQBIC_MBR	0x10		/* where the 32 KB of the map are in memory */
#define  MBR_ADDRESS	0x1fff8000
#define QBUS_MAP_SIZE	0x8000

/* SSC, the system support chip */
#define SSC_PHYS	0x20140000
#define SSC_CBTCR	0x20		/* bus timeout; the top two bits say it happened */
#define  CBTCR_ERRORS	0xc0000000
#define SSC_TIMER(n)	(0x100 + 0x10 * (n))	/* two interval timers */
#define TIMER_CSR	0x0
#define  TCSR_RUN	0x01
#define  TCSR_STOP	0x04		/* stop when the count reaches zero */
#define  TCSR_LOAD	0x10		/* begin with the next interval */
#define  TCSR_IE	0x40
#define  TCSR_DONE	0x80		/* write ones to clear these two */
#define  TCSR_ERROR	0x80000000
#define TIMER_COUNT	0x4		/* microseconds, counting up */
#define TIMER_NEXT	0x8
#define TIMER_VECTOR	0xc
#define SSC_RAM		0x400		/* 1 KB with a battery */
#define SSC_RAM_USER	0x7fc		/* the last longword is not the ROM's */

/* The console program looks at the first byte of the RAM after a halt. */
#define CPMBX_HALT_ACTION	0x03
#define  CPMBX_RESTART		1
#define  CPMBX_BOOT		2
#define  CPMBX_HALT		3
#define CPMBX_BOOTING		0x04	/* it is doing one of these: do not repeat */
#define CPMBX_RESTARTING	0x08

#ifndef __ASSEMBLER__

#include <linux/io.h>

extern void __iomem *cqbic;
extern void __iomem *ssc;

/* The free-running microsecond counter */
static inline u32 ssc_microseconds(void)
{
	return __raw_readl(ssc + SSC_TIMER(1) + TIMER_COUNT);
}

/* Map the board's registers at two pages of system space. */
#define BOARD_PAGES	2
void board_map(unsigned long addr);

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_KA655_H */
