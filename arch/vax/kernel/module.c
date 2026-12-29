// SPDX-License-Identifier: GPL-2.0
/*
 * Modules lie in the vmalloc area. Any address is in reach of the processor's
 * 32-bit displacements, so relocation is all there is to do.
 */
#include <linux/elf.h>
#include <linux/moduleloader.h>
#include <linux/unaligned.h>

int apply_relocate_add(Elf32_Shdr *sechdrs, const char *strtab, unsigned int symindex,
		       unsigned int relsec, struct module *me)
{
	const Elf32_Rela *rel = (void *)sechdrs[relsec].sh_addr;
	const Elf32_Rela *end = (void *)rel + sechdrs[relsec].sh_size;
	const Elf32_Sym *symbols = (void *)sechdrs[symindex].sh_addr;
	void *section = (void *)sechdrs[sechdrs[relsec].sh_info].sh_addr;

	for (; rel < end; rel++) {
		void *place = section + rel->r_offset;
		u32 value = symbols[ELF32_R_SYM(rel->r_info)].st_value + rel->r_addend;
		/* Displacements count from the end of the field. */
		s32 distance = value - (u32)place;

		switch (ELF32_R_TYPE(rel->r_info)) {
		case R_VAX_NONE:
			break;
		case R_VAX_32:
			put_unaligned(value, (u32 *)place);
			break;
		case R_VAX_PC32:
		case R_VAX_PLT32:
			put_unaligned(distance - 4, (u32 *)place);
			break;
		case R_VAX_PC16:
			distance -= 2;
			if (distance != (s16)distance)
				goto too_far;
			put_unaligned((u16)distance, (u16 *)place);
			break;
		case R_VAX_PC8:
			distance -= 1;
			if (distance != (s8)distance)
				goto too_far;
			*(u8 *)place = distance;
			break;
		default:
			pr_err("module %s: unknown relocation %u\n", me->name,
			       ELF32_R_TYPE(rel->r_info));
			return -ENOEXEC;
		}
	}
	return 0;

too_far:
	pr_err("module %s: relocation %u at %#x does not reach its target\n", me->name,
	       ELF32_R_TYPE(rel->r_info), rel->r_offset);
	return -ENOEXEC;
}
