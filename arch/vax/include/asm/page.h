/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PAGE_H
#define _ASM_VAX_PAGE_H

#include <linux/const.h>
#include <vdso/page.h>

/*
 * System space: all of memory, from its beginning, then the vmalloc area, then
 * the windows for process page tables. See mm/hwpt.c.
 */
#define PAGE_OFFSET		_AC(0x80000000, UL)

/* The page that every program can read, see kernel/user_page.S. */
#define USER_PAGE		(PAGE_OFFSET + 0x1000)

/* The processor's own pages: eight of them make one of ours. */
#define HWPAGE_SHIFT		9
#define HWPAGE_SIZE		(_AC(1, UL) << HWPAGE_SHIFT)
#define HWPAGES_PER_PAGE	(1 << (PAGE_SHIFT - HWPAGE_SHIFT))

#ifndef __ASSEMBLER__

/* One instruction each, whatever the size. It uses r0 to r5. */
static inline void clear_page(void *to)
{
	asm volatile("movc5 $0,(%%sp),$0,%1,(%0)"
		     : : "r" (to), "n" (PAGE_SIZE)
		     : "r0", "r1", "r2", "r3", "r4", "r5", "cc", "memory");
}

static inline void copy_page(void *to, const void *from)
{
	asm volatile("movc3 %2,(%1),(%0)"
		     : : "r" (to), "r" (from), "n" (PAGE_SIZE)
		     : "r0", "r1", "r2", "r3", "r4", "r5", "cc", "memory");
}

#define clear_user_page(page, vaddr, pg)	clear_page(page)
#define copy_user_page(to, from, vaddr, pg)	copy_page(to, from)

typedef struct { unsigned long pte; } pte_t;
typedef struct { unsigned long pgd; } pgd_t;
typedef struct { unsigned long pgprot; } pgprot_t;
typedef struct page *pgtable_t;

#define pte_val(x)	((x).pte)
#define pgd_val(x)	((x).pgd)
#define pgprot_val(x)	((x).pgprot)

#define __pte(x)	((pte_t) { (x) })
#define __pgd(x)	((pgd_t) { (x) })
#define __pgprot(x)	((pgprot_t) { (x) })

#define ARCH_PFN_OFFSET		0UL

#define __pa(x)			((unsigned long)(x) - PAGE_OFFSET)
#define __va(x)			((void *)((unsigned long)(x) + PAGE_OFFSET))

#define virt_to_pfn(kaddr)	(__pa(kaddr) >> PAGE_SHIFT)
#define pfn_to_virt(pfn)	__va((pfn) << PAGE_SHIFT)
#define virt_to_page(addr)	pfn_to_page(virt_to_pfn(addr))
#define page_to_virt(page)	pfn_to_virt(page_to_pfn(page))

#define virt_addr_valid(kaddr)						\
	((unsigned long)(kaddr) >= PAGE_OFFSET &&			\
	 (unsigned long)(kaddr) < (unsigned long)high_memory)

#endif /* !__ASSEMBLER__ */

#include <asm-generic/memory_model.h>
#include <asm-generic/getorder.h>

#endif /* _ASM_VAX_PAGE_H */
