/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_UACCESS_H
#define _ASM_VAX_UACCESS_H

#include <linux/string.h>
#include <asm/page.h>
#include <asm/processor.h>
#include <asm/extable.h>
#include <asm-generic/access_ok.h>

/*
 * The kernel reaches a program's memory with plain instructions: a page that
 * the program may read or write is so for the kernel too. A fault that cannot
 * be resolved is looked up by the address of the instruction, which the
 * processor reports exactly, and goes on at the fixup.
 */
#define EX_TABLE(insn, fixup)				\
	".pushsection __ex_table,\"a\"\n"		\
	"	.balign 4\n"				\
	"	.long " insn "," fixup "\n"		\
	".popsection\n"

#define __put_user_asm(insn, constraint, x, ptr, label)			\
	asm goto("1:	" insn " %0,%1\n"				\
		 EX_TABLE("1b", "%l2")					\
		 : : constraint (x), "m" (*(ptr)) : "cc", "memory" : label)

#define __put_user_size(x, ptr, size, label)				\
do {									\
	switch (size) {							\
	case 1: {							\
		u8 __pu_v = (u8)(unsigned long)(x);			\
		__put_user_asm("movb", "g", __pu_v, (u8 __force *)(ptr), label); \
		break;							\
	}								\
	case 2: {							\
		u16 __pu_v = (u16)(unsigned long)(x);			\
		__put_user_asm("movw", "g", __pu_v, (u16 __force *)(ptr), label); \
		break;							\
	}								\
	case 4: {							\
		u32 __pu_v = (u32)(unsigned long)(x);			\
		__put_user_asm("movl", "g", __pu_v, (u32 __force *)(ptr), label); \
		break;							\
	}								\
	case 8: {							\
		u64 __pu_v = (u64)(__typeof__((x) - (x)))(x);					\
		__put_user_asm("movq", "r", __pu_v, (u64 __force *)(ptr), label); \
		break;							\
	}								\
	default:							\
		BUILD_BUG();						\
	}								\
} while (0)

/* GCC has no asm goto with outputs for the VAX, so reads need a fixup. */
#define __get_user_asm(insn, x, ptr, err)				\
	asm volatile("1:	" insn " %2,%1\n"			\
		     "2:\n"						\
		     ".pushsection .fixup,\"ax\"\n"			\
		     "3:	movl %3,%0\n"				\
		     "	jmp 2b\n"					\
		     ".popsection\n"					\
		     EX_TABLE("1b", "3b")				\
		     : "=r" (err), "=r" (x)				\
		     : "m" (*(ptr)), "i" (-EFAULT), "0" (0),		\
		       "1" ((__typeof__(x))0)				\
		     : "cc")

#define __get_user_size(x, ptr, size, err)				\
do {									\
	switch (size) {							\
	case 1: {							\
		u32 __gu_v;						\
		__get_user_asm("movzbl", __gu_v, (const u8 __force *)(ptr), err); \
		(x) = (__force __typeof__(*(ptr)))(unsigned long)(u8)__gu_v;		\
		break;							\
	}								\
	case 2: {							\
		u32 __gu_v;						\
		__get_user_asm("movzwl", __gu_v, (const u16 __force *)(ptr), err); \
		(x) = (__force __typeof__(*(ptr)))(unsigned long)(u16)__gu_v;		\
		break;							\
	}								\
	case 4: {							\
		u32 __gu_v;						\
		__get_user_asm("movl", __gu_v, (const u32 __force *)(ptr), err); \
		(x) = (__force __typeof__(*(ptr)))__gu_v;		\
		break;							\
	}								\
	case 8: {							\
		u64 __gu_v;						\
		__get_user_asm("movq", __gu_v, (const u64 __force *)(ptr), err); \
		(x) = (__force __typeof__(*(ptr)))(__typeof__((x) - (x)))__gu_v; \
		break;							\
	}								\
	default:							\
		BUILD_BUG();						\
	}								\
} while (0)

#define __put_user(x, ptr)						\
({									\
	__label__ __pu_failed;						\
	int __pu_err = -EFAULT;						\
	__typeof__(*(ptr)) __user *__pu_ptr = (ptr);			\
	__typeof__(*(ptr)) __pu_val = (x);				\
									\
	__chk_user_ptr(__pu_ptr);					\
	__put_user_size(__pu_val, __pu_ptr, sizeof(*(ptr)), __pu_failed); \
	__pu_err = 0;							\
__pu_failed:								\
	__pu_err;							\
})

#define __get_user(x, ptr)						\
({									\
	int __gu_err;							\
	const __typeof__(*(ptr)) __user *__gu_ptr = (ptr);		\
									\
	__chk_user_ptr(__gu_ptr);					\
	__get_user_size(x, __gu_ptr, sizeof(*(ptr)), __gu_err);		\
	__gu_err;							\
})

#define put_user(x, ptr)						\
({									\
	__typeof__(*(ptr)) __user *__p = (ptr);				\
	might_fault();							\
	access_ok(__p, sizeof(*__p)) ? __put_user(x, __p) : -EFAULT;	\
})

#define get_user(x, ptr)						\
({									\
	const __typeof__(*(ptr)) __user *__p = (ptr);			\
	might_fault();							\
	access_ok(__p, sizeof(*__p)) ? __get_user(x, __p) :		\
		((x) = (__force __typeof__(*(ptr)))0, -EFAULT);		\
})

#define __get_kernel_nofault(dst, src, type, label)			\
do {									\
	int __gk_err;							\
	__get_user_size(*(type *)(dst), (__force type __user *)(src),	\
			sizeof(type), __gk_err);			\
	if (unlikely(__gk_err))						\
		goto label;						\
} while (0)

#define __put_kernel_nofault(dst, src, type, label)			\
	__put_user_size(*(type *)(src), (__force type __user *)(dst),	\
			sizeof(type), label)

/* lib/uaccess.S: return the number of bytes left */
unsigned long __copy_user(void *to, const void *from, unsigned long n);
unsigned long __zero_user(void *to, unsigned long n);

static inline __must_check unsigned long
raw_copy_from_user(void *to, const void __user *from, unsigned long n)
{
	return __copy_user(to, (__force const void *)from, n);
}

static inline __must_check unsigned long
raw_copy_to_user(void __user *to, const void *from, unsigned long n)
{
	return __copy_user((__force void *)to, from, n);
}

static inline __must_check unsigned long
__clear_user(void __user *to, unsigned long n)
{
	return __zero_user((__force void *)to, n);
}

static inline __must_check unsigned long
clear_user(void __user *to, unsigned long n)
{
	might_fault();
	return access_ok(to, n) ? __clear_user(to, n) : n;
}

long strncpy_from_user(char *dst, const char __user *src, long count);
long strnlen_user(const char __user *str, long n);

#endif /* _ASM_VAX_UACCESS_H */
