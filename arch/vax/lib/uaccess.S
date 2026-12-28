/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copying between the kernel and a program. MOVC3 goes on after a page fault
 * where it was. If the fault cannot be resolved there is no telling how far it
 * came, and it may have started at the end; so the page is copied again by
 * bytes, up to the one that is not there.
 */
#include <linux/export.h>
#include <linux/linkage.h>

#define CHUNK	0x1000

.macro EX insn, operands:vararg
9:	\insn	\operands
	.pushsection __ex_table,"a"
	.balign	4
	.long	9b,8f
	.popsection
.endm

	.text
/* unsigned long __copy_user(void *to, const void *from, unsigned long n) */
PROC(__copy_user, 0x0040)
	movl	12(%ap),%r6
	movl	8(%ap),%r1
	movl	4(%ap),%r3
1:	cmpl	%r6,$CHUNK
	bgtru	3f
	movl	%r1,8(%ap)
	movl	%r3,4(%ap)
	EX	movc3, %r6,(%r1),(%r3)
	clrl	%r0
	ret
3:	movl	%r1,8(%ap)
	movl	%r3,4(%ap)
	EX	movc3, $CHUNK,(%r1),(%r3)
	subl2	$CHUNK,%r6
	brb	1b

8:	movl	8(%ap),%r1
	movl	4(%ap),%r3
4:	EX	movb, (%r1)+,(%r3)+
	sobgtr	%r6,4b
8:	movl	%r6,%r0
	ret
SYM_FUNC_END(__copy_user)
EXPORT_SYMBOL(__copy_user)

/* unsigned long __zero_user(void *to, unsigned long n) */
PROC(__zero_user, 0x0040)
	movl	8(%ap),%r6
	movl	4(%ap),%r3
1:	cmpl	%r6,$CHUNK
	bgtru	3f
	movl	%r3,4(%ap)
	EX	movc5, $0,(%sp),$0,%r6,(%r3)
	clrl	%r0
	ret
3:	movl	%r3,4(%ap)
	EX	movc5, $0,(%sp),$0,$CHUNK,(%r3)
	subl2	$CHUNK,%r6
	brb	1b

8:	movl	4(%ap),%r3
4:	EX	clrb, (%r3)+
	sobgtr	%r6,4b
8:	movl	%r6,%r0
	ret
SYM_FUNC_END(__zero_user)
EXPORT_SYMBOL(__zero_user)
