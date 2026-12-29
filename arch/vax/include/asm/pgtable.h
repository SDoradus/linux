/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PGTABLE_H
#define _ASM_VAX_PGTABLE_H

/*
 * Linux keeps its page tables in a form of its own: two levels, 512 * 1024
 * entries for the 2 GB of a program, and as many for system space. The
 * hardware never sees them. mm/hwpt.c makes the VAX's own tables from them.
 */
#include <asm-generic/pgtable-nopmd.h>
#include <asm/vaxregs.h>
#include <asm/page.h>
#include <asm/processor.h>

#define PGDIR_SHIFT	22
#define PGDIR_SIZE	(1UL << PGDIR_SHIFT)
#define PGDIR_MASK	(~(PGDIR_SIZE - 1))

#define PTRS_PER_PTE	1024
#define PTRS_PER_PGD	512
#define USER_PTRS_PER_PGD	PTRS_PER_PGD

/*
 *  31                    12 11      7   6   5   4   3   2   1   0
 * |  physical page address |   0    | S | K | W | R | D | A | P |
 */
#define _PAGE_PRESENT	0x001
#define _PAGE_ACCESSED	0x002
#define _PAGE_DIRTY	0x004
#define _PAGE_READ	0x008	/* the program may read, and the kernel */
#define _PAGE_WRITE	0x010	/* whoever may read may write */
#define _PAGE_KERNEL	0x020	/* only the kernel may use it */
#define _PAGE_SPECIAL	0x040

#define _PAGE_TABLE	_PAGE_PRESENT
#define _PAGE_CHG_MASK	(PAGE_MASK | _PAGE_ACCESSED | _PAGE_DIRTY | _PAGE_SPECIAL)
#define _PAGE_BASE	(_PAGE_PRESENT | _PAGE_ACCESSED)

#define PAGE_NONE	__pgprot(_PAGE_BASE)
#define PAGE_READONLY	__pgprot(_PAGE_BASE | _PAGE_READ)
#define PAGE_SHARED	__pgprot(_PAGE_BASE | _PAGE_READ | _PAGE_WRITE)
#define PAGE_KERNEL_RO	__pgprot(_PAGE_BASE | _PAGE_KERNEL)
#define PAGE_KERNEL	__pgprot(_PAGE_BASE | _PAGE_KERNEL | _PAGE_WRITE | _PAGE_DIRTY)
#define PAGE_KERNEL_EXEC	PAGE_KERNEL

/* Device space is not cached: the address says so. */
#define _PAGE_IOREMAP	pgprot_val(PAGE_KERNEL)
#define pgprot_noncached(prot)	(prot)

#ifndef __ASSEMBLER__

extern pgd_t swapper_pg_dir[PTRS_PER_PGD];
extern unsigned long empty_zero_page[PAGE_SIZE / sizeof(unsigned long)];
#define ZERO_PAGE(vaddr)	virt_to_page(empty_zero_page)

extern unsigned long vmalloc_start, vmalloc_end;
#define VMALLOC_START		vmalloc_start
#define VMALLOC_END		vmalloc_end

void paging_init(void);

struct mm_struct;
struct vm_area_struct;
struct vm_fault;

/* mm/hwpt.c */
void system_page_set(unsigned long addr, pte_t pte);
bool hwpt_fault(struct mm_struct *mm, unsigned long addr, bool write);
void update_mmu_cache_range(struct vm_fault *vmf, struct vm_area_struct *vma,
			    unsigned long addr, pte_t *ptep, unsigned int nr);
#define update_mmu_cache(vma, addr, ptep) \
	update_mmu_cache_range(NULL, vma, addr, ptep, 1)

#define pte_ERROR(e) \
	pr_err("%s:%d: bad pte %08lx.\n", __FILE__, __LINE__, pte_val(e))
#define pgd_ERROR(e) \
	pr_err("%s:%d: bad pgd %08lx.\n", __FILE__, __LINE__, pgd_val(e))

/* Directory entries: the physical address of a table, and _PAGE_TABLE */
#define pmd_none(x)		(!pmd_val(x))
#define pmd_bad(x)		((pmd_val(x) & ~PAGE_MASK) != _PAGE_TABLE)
#define pmd_present(x)		(pmd_val(x) & _PAGE_TABLE)
#define pmd_pfn(x)		(pmd_val(x) >> PAGE_SHIFT)
#define pmd_page(x)		pfn_to_page(pmd_pfn(x))
#define pmd_page_vaddr(x)	((unsigned long)__va(pmd_val(x) & PAGE_MASK))

static inline void set_pmd(pmd_t *pmdp, pmd_t pmd)
{
	*pmdp = pmd;
}

static inline void pmd_clear(pmd_t *pmdp)
{
	set_pmd(pmdp, __pmd(0));
}

/* Entries */
#define PFN_PTE_SHIFT		PAGE_SHIFT
#define pte_none(x)		(!pte_val(x))
#define pte_present(x)		(pte_val(x) & _PAGE_PRESENT)
#define pte_pfn(x)		(pte_val(x) >> PAGE_SHIFT)
#define pte_page(x)		pfn_to_page(pte_pfn(x))
#define pfn_pte(pfn, prot)	__pte(((pfn) << PAGE_SHIFT) | pgprot_val(prot))

static inline int pte_read(pte_t pte)    { return pte_val(pte) & _PAGE_READ; }
static inline int pte_write(pte_t pte)   { return pte_val(pte) & _PAGE_WRITE; }
static inline int pte_dirty(pte_t pte)   { return pte_val(pte) & _PAGE_DIRTY; }
static inline int pte_young(pte_t pte)   { return pte_val(pte) & _PAGE_ACCESSED; }
static inline int pte_special(pte_t pte) { return pte_val(pte) & _PAGE_SPECIAL; }

#define PTE_CHANGE(name, op) \
static inline pte_t name(pte_t pte) { return __pte(pte_val(pte) op); }

PTE_CHANGE(pte_wrprotect, & ~_PAGE_WRITE)
PTE_CHANGE(pte_mkclean, & ~_PAGE_DIRTY)
PTE_CHANGE(pte_mkold, & ~_PAGE_ACCESSED)
PTE_CHANGE(pte_mkwrite_novma, | _PAGE_WRITE)
PTE_CHANGE(pte_mkdirty, | _PAGE_DIRTY)
PTE_CHANGE(pte_mkyoung, | _PAGE_ACCESSED)
PTE_CHANGE(pte_mkspecial, | _PAGE_SPECIAL)

#undef PTE_CHANGE

static inline pte_t pte_modify(pte_t pte, pgprot_t newprot)
{
	return __pte((pte_val(pte) & _PAGE_CHG_MASK) | pgprot_val(newprot));
}

static inline void set_pte(pte_t *ptep, pte_t pte)
{
	*ptep = pte;
}

/* There are no faults to fill in system space, so it is written through. */
static inline void set_ptes(struct mm_struct *mm, unsigned long addr,
			    pte_t *ptep, pte_t pte, unsigned int nr)
{
	for (;;) {
		set_pte(ptep, pte);
		if (addr >= PAGE_OFFSET)
			system_page_set(addr, pte);
		if (--nr == 0)
			break;
		ptep++;
		addr += PAGE_SIZE;
		pte = __pte(pte_val(pte) + PAGE_SIZE);
	}
}
#define set_ptes set_ptes

static inline void pte_clear(struct mm_struct *mm, unsigned long addr, pte_t *ptep)
{
	set_ptes(mm, addr, ptep, __pte(0), 1);
}

/*
 * Swap entries, in entries that are neither none nor present:
 *
 *  31                       8   7   6   5       1   0
 * |  offset                  | E | 0 |  type    | 0 |
 *
 * E says that the page is not shared.
 */
#define _PAGE_SWP_EXCLUSIVE	0x080

#define __swp_type(x)		(((x).val >> 1) & 0x1f)
#define __swp_offset(x)		((x).val >> 8)
#define __swp_entry(type, offset) \
	((swp_entry_t) { (((type) & 0x1f) << 1) | ((offset) << 8) })
#define __pte_to_swp_entry(pte)	((swp_entry_t) { pte_val(pte) })
#define __swp_entry_to_pte(x)	__pte((x).val)

static inline bool pte_swp_exclusive(pte_t pte)
{
	return pte_val(pte) & _PAGE_SWP_EXCLUSIVE;
}

static inline pte_t pte_swp_mkexclusive(pte_t pte)
{
	return __pte(pte_val(pte) | _PAGE_SWP_EXCLUSIVE);
}

static inline pte_t pte_swp_clear_exclusive(pte_t pte)
{
	return __pte(pte_val(pte) & ~_PAGE_SWP_EXCLUSIVE);
}

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_PGTABLE_H */
