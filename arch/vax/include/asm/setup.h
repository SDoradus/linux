/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_SETUP_H
#define _ASM_VAX_SETUP_H

#include <asm/page.h>
#include <asm-generic/setup.h>

/* Where the image is loaded and linked to run, in physical memory */
#define KERNEL_LOAD	0x00100000

/* Page 0 has the system control block and, above it, the interrupt stack. */
#define SCB_VIRT	PAGE_OFFSET
#define ISTACK_TOP	(PAGE_OFFSET + 0x1000)

/*
 * The first page table, until paging_init(), is in memory between what the boot
 * ROM left and the kernel. head.S maps 16 MB from address 0. setup_memory()
 * goes on with as much memory as there is, up to the 112 MB for which the table
 * has room, so that there is some after a large initrd.
 */
#define BOOT_SPT	0x00020000
#define BOOT_MAPPED	0x01000000
#define BOOT_MAPPED_MAX	((KERNEL_LOAD - BOOT_SPT) / 4 * HWPAGE_SIZE)

/* Header of the image, for loaders and tools to fill in; see head.S */
#define BOOT_PARAMS_MAGIC	0x4c584156	/* "VAXL" */
#define BOOT_PARAMS_OFFSET	0x10

#ifndef __ASSEMBLER__

#include <linux/types.h>

struct boot_params {
	u32	magic;
	u32	version;
	u32	memory_size;	/* of the kernel with its BSS, from KERNEL_LOAD */
	u32	initrd_start;	/* physical address, and size in bytes; or 0 */
	u32	initrd_size;
	char	cmdline[COMMAND_LINE_SIZE];
};

extern struct boot_params boot_params;

void vax_early_init(unsigned long rpb_phys);
void trap_init_early(void);
void early_console_init(void);
void free_early_memory(void);

#endif /* !__ASSEMBLER__ */

#endif /* _ASM_VAX_SETUP_H */
