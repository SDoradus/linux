/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_IO_H
#define _ASM_VAX_IO_H

#include <linux/types.h>
#include <asm/page.h>
#include <asm/pgtable.h>

/*
 * Registers on the Q-bus must be read and written in the width that was asked
 * for, and once. The compiler could merge volatile accesses into bit field or
 * read-modify-write instructions, so these are single instructions of ours.
 */
#define __VAX_RAW_READ(name, type, insn)				\
static __always_inline type name(const volatile void __iomem *addr)	\
{									\
	type v;								\
	asm volatile(insn " %1,%0" : "=r" (v)				\
		     : "m" (*(const volatile type __force *)addr) : "cc"); \
	return v;							\
}

#define __VAX_RAW_WRITE(name, type, insn)				\
static __always_inline void name(type v, volatile void __iomem *addr)	\
{									\
	asm volatile(insn " %1,%0"					\
		     : "=m" (*(volatile type __force *)addr)		\
		     : "g" (v) : "cc");					\
}

__VAX_RAW_READ(__raw_readb, u8, "movb")
#define __raw_readb __raw_readb
__VAX_RAW_READ(__raw_readw, u16, "movw")
#define __raw_readw __raw_readw
__VAX_RAW_READ(__raw_readl, u32, "movl")
#define __raw_readl __raw_readl

__VAX_RAW_WRITE(__raw_writeb, u8, "movb")
#define __raw_writeb __raw_writeb
__VAX_RAW_WRITE(__raw_writew, u16, "movw")
#define __raw_writew __raw_writew
__VAX_RAW_WRITE(__raw_writel, u32, "movl")
#define __raw_writel __raw_writel

/*
 * Read a register that may not exist: 0, or -ENXIO if nothing answers and the
 * processor took a machine check. Do not look for devices with writes; a
 * write that fails comes back as an interrupt later.
 */
int vax_probe_readw(const volatile void __iomem *addr, u16 *val);
int vax_probe_readl(const volatile void __iomem *addr, u32 *val);

#include <asm-generic/io.h>

#endif /* _ASM_VAX_IO_H */
