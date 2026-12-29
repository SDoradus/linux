/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PERCPU_H
#define _ASM_VAX_PERCPU_H

/*
 * As in atomic.h, one instruction is enough. The generic code goes to the
 * highest interrupt priority and back for each of these.
 */
#define percpu_op(insn, type, pcp, val)					\
	asm volatile(insn " %1,%0"					\
		     : "+m" (*raw_cpu_ptr(&(pcp))) : "g" ((type)(val)) : "cc")

#define this_cpu_write_1(pcp, val)	WRITE_ONCE(*raw_cpu_ptr(&(pcp)), val)
#define this_cpu_write_2(pcp, val)	WRITE_ONCE(*raw_cpu_ptr(&(pcp)), val)
#define this_cpu_write_4(pcp, val)	WRITE_ONCE(*raw_cpu_ptr(&(pcp)), val)

#define this_cpu_add_1(pcp, val)	percpu_op("addb2", u8, pcp, val)
#define this_cpu_add_2(pcp, val)	percpu_op("addw2", u16, pcp, val)
#define this_cpu_add_4(pcp, val)	percpu_op("addl2", u32, pcp, val)

#define this_cpu_and_1(pcp, val)	percpu_op("bicb2", u8, pcp, ~(val))
#define this_cpu_and_2(pcp, val)	percpu_op("bicw2", u16, pcp, ~(val))
#define this_cpu_and_4(pcp, val)	percpu_op("bicl2", u32, pcp, ~(val))

#define this_cpu_or_1(pcp, val)		percpu_op("bisb2", u8, pcp, val)
#define this_cpu_or_2(pcp, val)		percpu_op("bisw2", u16, pcp, val)
#define this_cpu_or_4(pcp, val)		percpu_op("bisl2", u32, pcp, val)

#include <asm-generic/percpu.h>

#endif /* _ASM_VAX_PERCPU_H */
