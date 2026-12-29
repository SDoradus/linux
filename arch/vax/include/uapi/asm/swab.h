/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_SWAB_H
#define _UAPI_ASM_VAX_SWAB_H

#include <linux/types.h>
#include <linux/compiler.h>
#include <asm-generic/swab.h>

/* Two rotates and two masks: shifts are slow, and there is no byte swap. */
static __inline__ __attribute_const__ __u32 __arch_swab32(__u32 x)
{
	__u32 left, right;

	__asm__("rotl $8,%1,%0" : "=g" (left) : "g" (x));
	__asm__("rotl $-8,%1,%0" : "=g" (right) : "g" (x));
	return (left & 0x00ff00ff) | (right & 0xff00ff00);
}
#define __arch_swab32 __arch_swab32

#endif /* _UAPI_ASM_VAX_SWAB_H */
