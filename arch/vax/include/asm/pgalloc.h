/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_PGALLOC_H
#define _ASM_VAX_PGALLOC_H

#include <linux/mm.h>
#include <linux/slab.h>

#define __HAVE_ARCH_PGD_FREE
#include <asm-generic/pgalloc.h>

/* Half a page: programs have half of the address space. */
static inline pgd_t *pgd_alloc(struct mm_struct *mm)
{
	return kzalloc(PTRS_PER_PGD * sizeof(pgd_t), GFP_PGTABLE_USER);
}

static inline void pgd_free(struct mm_struct *mm, pgd_t *pgd)
{
	kfree(pgd);
}

static inline void pmd_populate_kernel(struct mm_struct *mm, pmd_t *pmd, pte_t *pte)
{
	set_pmd(pmd, __pmd(__pa(pte) | _PAGE_TABLE));
}

static inline void pmd_populate(struct mm_struct *mm, pmd_t *pmd, pgtable_t pte)
{
	set_pmd(pmd, __pmd(page_to_phys(pte) | _PAGE_TABLE));
}

#define __pte_free_tlb(tlb, pte, addr) \
	tlb_remove_ptdesc((tlb), page_ptdesc(pte))

#endif /* _ASM_VAX_PGALLOC_H */
