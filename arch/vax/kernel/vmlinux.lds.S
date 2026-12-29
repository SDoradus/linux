/* SPDX-License-Identifier: GPL-2.0 */
#include <asm/page.h>
#include <asm/cache.h>
#include <asm/setup.h>
#include <asm/thread_info.h>

#define LOAD_OFFSET	PAGE_OFFSET
#define RO_EXCEPTION_TABLE_ALIGN	4

#include <asm-generic/vmlinux.lds.h>

OUTPUT_ARCH(vax)
ENTRY(phys_start)

jiffies = jiffies_64;
phys_start = _start - LOAD_OFFSET;

SECTIONS
{
	. = PAGE_OFFSET + KERNEL_LOAD;

	_text = .;
	.head.text : AT(ADDR(.head.text) - LOAD_OFFSET) {
		HEAD_TEXT
	}
	.text : AT(ADDR(.text) - LOAD_OFFSET) {
		_stext = .;
		KEEP(*(.entry.text))
		IRQENTRY_TEXT
		SOFTIRQENTRY_TEXT
		TEXT_TEXT
		SCHED_TEXT
		LOCK_TEXT
		KPROBES_TEXT
		*(.fixup)
	}
	_etext = .;

	_sdata = .;
	RO_DATA(PAGE_SIZE)
	RW_DATA(L1_CACHE_BYTES, PAGE_SIZE, THREAD_SIZE)
	_edata = .;

	. = ALIGN(PAGE_SIZE);
	__init_begin = .;
	INIT_TEXT_SECTION(PAGE_SIZE)
	INIT_DATA_SECTION(16)
	PERCPU_SECTION(L1_CACHE_BYTES)
	. = ALIGN(PAGE_SIZE);
	__init_end = .;

	BSS_SECTION(0, PAGE_SIZE, 4)
	_end = .;
	image_memory_size = ABSOLUTE(_end - _start);

	STABS_DEBUG
	DWARF_DEBUG
	MODINFO
	ELF_DETAILS
	DISCARDS
}
