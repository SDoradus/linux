/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_ASM_VAX_ELF_H
#define _UAPI_ASM_VAX_ELF_H

#include <asm/ptrace.h>

#define ELF_CLASS	ELFCLASS32
#define ELF_DATA	ELFDATA2LSB
#define ELF_ARCH	EM_VAX

#define R_VAX_NONE		0
#define R_VAX_32		1
#define R_VAX_16		2
#define R_VAX_8			3
#define R_VAX_PC32		4
#define R_VAX_PC16		5
#define R_VAX_PC8		6
#define R_VAX_GOT32		7
#define R_VAX_PLT32		13
#define R_VAX_COPY		19
#define R_VAX_GLOB_DAT		20
#define R_VAX_JMP_SLOT		21
#define R_VAX_RELATIVE		22

typedef unsigned long elf_greg_t;

#define ELF_NGREG	(sizeof(struct user_regs_struct) / sizeof(elf_greg_t))
typedef elf_greg_t elf_gregset_t[ELF_NGREG];

/* Floating point uses the general registers. */
typedef unsigned long elf_fpregset_t;

#endif /* _UAPI_ASM_VAX_ELF_H */
