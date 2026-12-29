/* SPDX-License-Identifier: GPL-2.0 */
/*
 * To Linux, the hardware's page tables for programs are part of the TLB: a
 * cache of its own tables, filled by update_mmu_cache_range() and by faults,
 * and emptied by the functions here. See mm/hwpt.c.
 */
#ifndef _ASM_VAX_TLBFLUSH_H
#define _ASM_VAX_TLBFLUSH_H

struct mm_struct;
struct vm_area_struct;

void flush_tlb_all(void);
void flush_tlb_mm(struct mm_struct *mm);
void flush_tlb_page(struct vm_area_struct *vma, unsigned long addr);
void flush_tlb_range(struct vm_area_struct *vma, unsigned long start, unsigned long end);
void flush_tlb_kernel_range(unsigned long start, unsigned long end);

#endif /* _ASM_VAX_TLBFLUSH_H */
