/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Atomic operations for one processor. Interrupts come between instructions,
 * so any single instruction that changes memory is atomic, together with the
 * condition codes it sets. What needs more than one instruction runs with
 * interrupts off, by the generic code.
 */
#ifndef _ASM_VAX_ATOMIC_H
#define _ASM_VAX_ATOMIC_H

#include <asm-generic/atomic.h>

#undef arch_atomic_add
#undef arch_atomic_sub
#undef arch_atomic_and
#undef arch_atomic_or
#undef arch_atomic_xor

#define ATOMIC_OP(op, insn)						\
static __always_inline void arch_atomic_##op(int i, atomic_t *v)	\
{									\
	asm volatile(insn " %1,%0" : "+m" (v->counter) : "g" (i) : "cc"); \
}									\
static __always_inline bool arch_atomic_##op##_test_zero(int i, atomic_t *v) \
{									\
	asm goto(insn " %1,%0\n\tjeql %l2"				\
		 : : "m" (v->counter), "g" (i) : "cc", "memory" : zero); \
	return false;							\
zero:									\
	return true;							\
}

ATOMIC_OP(add, "addl2")
ATOMIC_OP(sub, "subl2")
ATOMIC_OP(andnot, "bicl2")
ATOMIC_OP(or, "bisl2")
ATOMIC_OP(xor, "xorl2")

#undef ATOMIC_OP

#define arch_atomic_and(i, v)	arch_atomic_andnot(~(i), v)

#define arch_atomic_add		arch_atomic_add
#define arch_atomic_sub		arch_atomic_sub
#define arch_atomic_andnot	arch_atomic_andnot
#define arch_atomic_or		arch_atomic_or
#define arch_atomic_xor		arch_atomic_xor

#define arch_atomic_sub_and_test(i, v)	arch_atomic_sub_test_zero(i, v)
#define arch_atomic_dec_and_test(v)	arch_atomic_sub_test_zero(1, v)
#define arch_atomic_inc_and_test(v)	arch_atomic_add_test_zero(1, v)

static __always_inline bool arch_atomic_add_negative(int i, atomic_t *v)
{
	asm goto("addl2 %1,%0\n\tjlss %l2"
		 : : "m" (v->counter), "g" (i) : "cc", "memory" : negative);
	return false;
negative:
	return true;
}
#define arch_atomic_add_negative arch_atomic_add_negative

#endif /* _ASM_VAX_ATOMIC_H */
