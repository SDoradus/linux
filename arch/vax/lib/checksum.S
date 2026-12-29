/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The Internet checksum. ADWC adds with the carry of the last addition, and
 * neither SOBGTR nor autoincrement touch the carry in between.
 */
#include <linux/linkage.h>

	.text
/*
 * unsigned int do_csum(const unsigned char *p, int len): the sum of the words
 * of 16 bits, folded into 16. The address may be odd.
 */
PROC(do_csum, 0)
	clrl	%r0
	movl	4(%ap),%r1
	movl	8(%ap),%r2
	bleq	7f
	ashl	$-5,%r2,%r3		/* pieces of 32 bytes */
	bleq	2f
	bicpsw	$1
1:	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	adwc	(%r1)+,%r0
	sobgtr	%r3,1b
	adwc	$0,%r0
	adwc	$0,%r0			/* the carry can make another */
2:	extzv	$2,$3,%r2,%r3		/* longwords */
	beql	4f
	bicpsw	$1
3:	adwc	(%r1)+,%r0
	sobgtr	%r3,3b
	adwc	$0,%r0
	adwc	$0,%r0
4:	bbc	$1,%r2,5f
	movzwl	(%r1)+,%r3
	addl2	%r3,%r0
	adwc	$0,%r0
5:	blbc	%r2,6f
	movzbl	(%r1),%r3
	addl2	%r3,%r0
	adwc	$0,%r0
6:	rotl	$16,%r0,%r1		/* both halves, with the carry */
	addl2	%r1,%r0			/* of the lower into the upper */
	extzv	$16,$16,%r0,%r0
7:	ret
SYM_FUNC_END(do_csum)
