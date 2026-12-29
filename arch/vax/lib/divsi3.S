/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Arithmetic that the compiler calls and the processor does not have.
 *
 * Unsigned division: EDIV divides a signed quadword by a signed longword; with a divisor
 * from 2 to 2^31 - 1, everything fits.
 *
 * Long multiplication: EMUL is signed, so a factor with the top bit set counts
 * 2^32 too little. Long shifts: ASHQ to the right copies the sign.
 */
#include <linux/export.h>
#include <linux/linkage.h>

	.text
/* unsigned __udivsi3(unsigned n, unsigned d) */
PROC(__udivsi3, 0)
	movl	4(%ap),%r0
	movl	8(%ap),%r2
	cmpl	%r2,$1
	bleq	1f
	clrl	%r1
	ediv	%r2,%r0,%r0,%r1
	ret
1:	beql	3f			/* n / 1 */
	tstl	%r2
	beql	4f
	cmpl	%r0,%r2			/* the quotient is 0 or 1 */
	bgequ	2f
	clrl	%r0
	ret
2:	movl	$1,%r0
3:	ret
4:	divl2	%r2,%r0			/* the trap for division by zero */
	ret
SYM_FUNC_END(__udivsi3)
EXPORT_SYMBOL(__udivsi3)

/* unsigned __umodsi3(unsigned n, unsigned d) */
PROC(__umodsi3, 0)
	movl	4(%ap),%r0
	movl	8(%ap),%r2
	cmpl	%r2,$1
	bleq	1f
	clrl	%r1
	ediv	%r2,%r0,%r1,%r0
	ret
1:	beql	3f			/* n % 1 */
	tstl	%r2
	beql	4f
	cmpl	%r0,%r2
	blssu	2f
	subl2	%r2,%r0
2:	ret
3:	clrl	%r0
	ret
4:	divl2	%r2,%r0
	ret
SYM_FUNC_END(__umodsi3)
EXPORT_SYMBOL(__umodsi3)

/* u64 __muldi3(u64 a, u64 b) */
PROC(__muldi3, 0)
	mull3	8(%ap),12(%ap),%r2
	mull3	4(%ap),16(%ap),%r3
	addl2	%r3,%r2
	emul	4(%ap),12(%ap),$0,%r0
	addl2	%r2,%r1
	tstl	4(%ap)
	bgeq	1f
	addl2	12(%ap),%r1
1:	tstl	12(%ap)
	bgeq	2f
	addl2	4(%ap),%r1
2:	ret
SYM_FUNC_END(__muldi3)
EXPORT_SYMBOL(__muldi3)

/* u64 __lshrdi3(u64 a, int n) */
PROC(__lshrdi3, 0)
	movl	12(%ap),%r2
	beql	2f
	subl3	%r2,$32,%r3
	bleq	1f
	mnegl	%r2,%r1
	ashq	%r1,4(%ap),%r0
	insv	$0,%r3,%r2,%r1
	ret
1:	subl2	$32,%r2			/* 0 to 31 */
	subl3	%r2,$32,%r3
	extzv	%r2,%r3,8(%ap),%r0
	clrl	%r1
	ret
2:	movq	4(%ap),%r0
	ret
SYM_FUNC_END(__lshrdi3)
EXPORT_SYMBOL(__lshrdi3)
