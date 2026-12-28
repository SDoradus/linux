/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Unsigned division, which the compiler calls and the processor does not
 * have. EDIV divides a signed quadword by a signed longword; with a divisor
 * from 2 to 2^31 - 1, everything fits.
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
