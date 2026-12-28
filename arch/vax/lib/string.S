/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Memory functions by the string instructions, which take lengths below 64 KB
 * and leave their final addresses in r1 and r3.
 */
#include <linux/export.h>
#include <linux/linkage.h>

#define CHUNK	0x8000

/*
 * void *memcpy(void *to, const void *from, size_t n)
 * void *memmove(void *to, const void *from, size_t n)
 *
 * MOVC3 itself takes care of a source and a target that overlap. Longer ones
 * go in pieces, from the end if the target is above the source.
 */
	.text
PROC(memcpy, 0x01c0)
SYM_INNER_LABEL(memcpy_body, SYM_L_LOCAL)
	movl	12(%ap),%r6
	cmpl	%r6,$CHUNK
	bgtru	1f
	movc3	%r6,*8(%ap),*4(%ap)
	movl	4(%ap),%r0
	ret

1:	movl	8(%ap),%r7
	movl	4(%ap),%r8
	cmpl	%r7,%r8
	blssu	3f
	/* up */
	movl	%r7,%r1
	movl	%r8,%r3
2:	movc3	$CHUNK,(%r1),(%r3)
	subl2	$CHUNK,%r6
	cmpl	%r6,$CHUNK
	bgtru	2b
	movc3	%r6,(%r1),(%r3)
	movl	4(%ap),%r0
	ret
	/* down */
3:	subl2	$CHUNK,%r6
	addl3	%r6,%r7,%r1
	addl3	%r6,%r8,%r3
	movc3	$CHUNK,(%r1),(%r3)
	cmpl	%r6,$CHUNK
	bgtru	3b
	movc3	%r6,(%r7),(%r8)
	movl	4(%ap),%r0
	ret
SYM_FUNC_END(memcpy)
SYM_FUNC_ALIAS(memmove, memcpy)
EXPORT_SYMBOL(memcpy)
EXPORT_SYMBOL(memmove)

/* void *memset(void *to, int c, size_t n) */
PROC(memset, 0x0040)
	movl	12(%ap),%r6
	movl	4(%ap),%r3
1:	cmpl	%r6,$CHUNK
	bgtru	2f
	movc5	$0,(%sp),8(%ap),%r6,(%r3)
	movl	4(%ap),%r0
	ret
2:	movc5	$0,(%sp),8(%ap),$CHUNK,(%r3)
	subl2	$CHUNK,%r6
	brb	1b
SYM_FUNC_END(memset)
EXPORT_SYMBOL(memset)

/* int memcmp(const void *a, const void *b, size_t n) */
PROC(memcmp, 0x0040)
	movl	12(%ap),%r6
	movl	4(%ap),%r1
	movl	8(%ap),%r3
1:	cmpl	%r6,$CHUNK
	bgtru	3f
	cmpc3	%r6,(%r1),(%r3)
	beql	4f
	/* They point to the bytes that differ. */
2:	movzbl	(%r1),%r0
	movzbl	(%r3),%r1
	subl2	%r1,%r0
	ret
3:	cmpc3	$CHUNK,(%r1),(%r3)
	bneq	2b
	subl2	$CHUNK,%r6
	brb	1b
4:	clrl	%r0
	ret
SYM_FUNC_END(memcmp)
EXPORT_SYMBOL(memcmp)
