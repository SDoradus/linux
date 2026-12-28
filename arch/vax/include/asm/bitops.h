/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_BITOPS_H
#define _ASM_VAX_BITOPS_H

#ifndef _LINUX_BITOPS_H
#error only <linux/bitops.h> can be included directly
#endif

#include <linux/compiler.h>
#include <linux/irqflags.h>
#include <asm/barrier.h>

/*
 * BBSS and its relatives test a bit, change it and branch, in one instruction
 * that interrupts cannot divide. The bit's number may be any longword: it
 * counts from the base address, so there is no word to find first. The base
 * needs the constraint Q, an address without an index, because the assembler
 * scales an index here by one and the compiler expects it to be by four.
 */
#define __BIT_BASE(addr) "Q" (*(volatile unsigned long *)(addr))

static __always_inline void arch_set_bit(unsigned int nr, volatile unsigned long *addr)
{
	asm volatile("bbss %0,%1,1f\n1:" : : "g" (nr), __BIT_BASE(addr) : "cc", "memory");
}

static __always_inline void arch_clear_bit(unsigned int nr, volatile unsigned long *addr)
{
	asm volatile("bbcc %0,%1,1f\n1:" : : "g" (nr), __BIT_BASE(addr) : "cc", "memory");
}

static __always_inline void arch_change_bit(unsigned int nr, volatile unsigned long *addr)
{
	asm volatile("xorl2 %1,%0" : "+m" (addr[BIT_WORD(nr)]) : "g" (BIT_MASK(nr)) : "cc");
}

static __always_inline int arch_test_and_set_bit(unsigned int nr, volatile unsigned long *addr)
{
	asm goto("jbss %0,%1,%l2" : : "g" (nr), __BIT_BASE(addr) : "cc", "memory" : was_set);
	return 0;
was_set:
	return 1;
}

static __always_inline int arch_test_and_clear_bit(unsigned int nr, volatile unsigned long *addr)
{
	asm goto("jbcc %0,%1,%l2" : : "g" (nr), __BIT_BASE(addr) : "cc", "memory" : was_clear);
	return 1;
was_clear:
	return 0;
}

static __always_inline int arch_test_and_change_bit(unsigned int nr, volatile unsigned long *addr)
{
	unsigned long flags;
	unsigned long old;

	raw_local_irq_save(flags);
	old = addr[BIT_WORD(nr)];
	addr[BIT_WORD(nr)] = old ^ BIT_MASK(nr);
	raw_local_irq_restore(flags);
	return !!(old & BIT_MASK(nr));
}

#include <asm-generic/bitops/instrumented-atomic.h>
#include <asm-generic/bitops/non-atomic.h>
#include <asm-generic/bitops/lock.h>

#include <asm-generic/bitops/builtin-__ffs.h>
#include <asm-generic/bitops/builtin-ffs.h>
#include <asm-generic/bitops/ffz.h>

/*
 * The last bit set: the exponent of the number in floating point, which needs
 * no registers of its own on this machine. D-floating has 56 bits of
 * fraction, so nothing is rounded.
 */
static __always_inline __attribute_const__ int fls(unsigned int x)
{
	unsigned long long real;
	unsigned int exponent;

	if (__builtin_constant_p(x))
		return x ? 32 - __builtin_clz(x) : 0;
	if ((int)x <= 0)
		return x ? 32 : 0;
	asm("cvtld %1,%0" : "=r" (real) : "g" (x) : "cc");
	asm("extzv $7,$8,%1,%0" : "=g" (exponent) : "r" (real) : "cc");
	return exponent - 128;
}

static __always_inline __attribute_const__ unsigned long __fls(unsigned long x)
{
	return fls(x) - 1;
}

#include <asm-generic/bitops/fls64.h>
#include <asm-generic/bitops/sched.h>
#include <asm-generic/bitops/hweight.h>
#include <asm-generic/bitops/le.h>
#include <asm-generic/bitops/ext2-atomic.h>

#endif /* _ASM_VAX_BITOPS_H */
