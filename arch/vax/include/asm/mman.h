/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_MMAN_H
#define _ASM_VAX_MMAN_H

#include <uapi/asm/mman.h>
#include <asm/processor.h>

/* Keep fixed mappings where the page table windows reach. */
static inline int vax_mmap_check(unsigned long addr, unsigned long len, unsigned long flags)
{
	if (!(flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)))
		return 0;
	if (addr >= P1_START)
		return 0;
	return addr <= p0_end && len <= p0_end - addr ? 0 : -ENOMEM;
}
#define arch_mmap_check(addr, len, flags) vax_mmap_check(addr, len, flags)

#endif /* _ASM_VAX_MMAN_H */
