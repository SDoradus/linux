/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_ELF_H
#define _ASM_VAX_ELF_H

#include <linux/elf-em.h>
#include <uapi/asm/elf.h>
#include <asm/processor.h>

#define elf_check_arch(x)	((x)->e_machine == EM_VAX)

#define CORE_DUMP_USE_REGSET
#define ELF_EXEC_PAGESIZE	PAGE_SIZE

/* Where a position independent program goes: low, with room for the heap */
#define ELF_ET_DYN_BASE		0x00100000UL

#define ELF_HWCAP		0
#define ELF_PLATFORM		NULL

#endif /* _ASM_VAX_ELF_H */
