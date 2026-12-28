// SPDX-License-Identifier: GPL-2.0
#include <linux/bug.h>
#include <linux/init.h>
#include <linux/initrd.h>
#include <linux/memblock.h>
#include <linux/mm.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/swap.h>
#include <asm/ka655.h>
#include <asm/pgtable.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/time.h>
#include <asm/traps.h>
#include <asm/uaccess.h>
#include <asm/user_page.h>

/* What VMB, the boot program in the ROM, leaves for us: offsets in its RPB */
#define RPB_BOOT_FLAGS	0x30		/* from B/R5:flags */
#define RPB_BITMAP	0x48		/* address of the bitmap of good pages */
#define RPB_PAGES	0x4c		/* number of good pages, of 512 bytes */

/*
 * The top of memory is the ROM's: its bitmap of good pages, with a bit for
 * each 512 bytes, this much for its own variables, and the Q-bus map.
 */
#define ROM_VARIABLES	0x4000

static u32 boot_flags __initdata;
static unsigned long rom_bitmap __initdata;
static unsigned long memory_size __initdata;

/*
 * Pages of system space for use before paging_init(), above the user page. The
 * memory that belongs there cannot be reached until then.
 */
#define EARLY_BOARD	(USER_PAGE + PAGE_SIZE)
#define EARLY_PROBE	(EARLY_BOARD + BOARD_PAGES * PAGE_SIZE)
#define EARLY_END	(EARLY_PROBE + PAGE_SIZE)

static unsigned long early_mapped __initdata = BOOT_MAPPED;

/* The largest memory a KA655 can have is 64 MB, simulators allow 512 MB. */
#define MEMORY_MAX	0x20000000
#define MEMORY_STEP	0x00100000

/*
 * The data of the cache, for diagnostics. It answers like memory, unless there is
 * memory in its place.
 */
#define CACHE_SPACE	0x10000000
#define CACHE_SPACE_END	0x14000000

static bool __init memory_answers(unsigned long phys)
{
	u32 v;

	system_page_set(EARLY_PROBE, pfn_pte(PFN_DOWN(phys), PAGE_KERNEL));
	mtpr(0, PR_TBIA);
	return !vax_probe_readl((void __iomem *)EARLY_PROBE, &v);
}

/* mem=SIZE: use only that much */
static int __init parse_mem(char *arg)
{
	unsigned long size = PAGE_ALIGN_DOWN(memparse(arg, NULL));

	if (size && size < memory_size)
		memory_size = size;
	return 0;
}
early_param("mem", parse_mem);

/* Called by head.S. There are no vectors yet, nor a console. */
void __init vax_early_init(unsigned long rpb_phys)
{
	const u8 *rpb = __va(rpb_phys);

	/* The RPB may be where our vectors go. */
	if (rpb_phys < BOOT_SPT && *(u32 *)(rpb + RPB_PAGES)) {
		boot_flags = *(u32 *)(rpb + RPB_BOOT_FLAGS);
		rom_bitmap = *(u32 *)(rpb + RPB_BITMAP);
	}

	mtpr(4, PR_ASTLVL);			/* no asynchronous traps */
	trap_init_early();

	/* Quiet the disk controller we came from, before we use the memory. */
	mtpr(0, PR_IORESET);
	board_map(EARLY_BOARD);
	board_clear_errors();
	start_counter();

	for (memory_size = MEMORY_STEP; memory_size < MEMORY_MAX;
	     memory_size += MEMORY_STEP)
		if (!memory_answers(memory_size))
			break;
	if (memory_size == CACHE_SPACE_END)
		memory_size = CACHE_SPACE;
}

/*
 * The Q-bus sees memory through a table that is itself in memory. The ROM made
 * it. It wants to find its bitmap again when we restart: it does not look for
 * good memory a second time, and boots nothing if there is none.
 */
static void __init reserve_qbus_map(void)
{
	phys_addr_t map = __raw_readl(cqbic + CQBIC_MBR) & MBR_ADDRESS;
	phys_addr_t bitmap = map - ROM_VARIABLES -
			     PAGE_ALIGN(memory_size / HWPAGE_SIZE / 8);

	/*
	 * If the ROM did not start us, the register has what it was at power-on or
	 * what an earlier kernel left, and that may be in the initrd now.
	 */
	if (map >= __pa(_end) && !memblock_is_region_reserved(map, QBUS_MAP_SIZE)) {
		if (rom_bitmap && rom_bitmap < bitmap && bitmap - rom_bitmap < SZ_64K)
			bitmap = PAGE_ALIGN_DOWN(rom_bitmap);
		/* mem= may keep us away from all of it, or from a part. */
		if (bitmap < memory_size)
			memblock_reserve(bitmap, min(map + QBUS_MAP_SIZE, memory_size) - bitmap);
		if (map + QBUS_MAP_SIZE <= memory_size)
			return;
	}
	/* There is none, or it is in the way, or beyond mem= */
	map = memblock_phys_alloc(QBUS_MAP_SIZE, QBUS_MAP_SIZE);
	if (!map)
		panic("No memory for the Q-bus map");
	memset(__va(map), 0, QBUS_MAP_SIZE);
	__raw_writel(map, cqbic + CQBIC_MBR);
}

/* Map more memory than head.S did, see asm/setup.h. */
static void __init map_early_memory(void)
{
	unsigned long end = min(memory_size, BOOT_MAPPED_MAX);

	for (; early_mapped < end; early_mapped += PAGE_SIZE)
		system_page_set((unsigned long)__va(early_mapped),
				pfn_pte(PFN_DOWN(early_mapped), PAGE_KERNEL));
	mtpr(early_mapped >> HWPAGE_SHIFT, PR_SLR);
	mtpr(0, PR_TBIA);
}

/* Called by paging_init() when its own table is in use */
void __init free_early_memory(void)
{
	memblock_phys_free(__pa(EARLY_BOARD), EARLY_END - EARLY_BOARD);
	memblock_phys_free(BOOT_SPT, early_mapped / HWPAGE_SIZE * sizeof(u32));
}

static void __init setup_memory(void)
{
	/* From paging_init() on, there is nothing after the end of memory. */
	if (memory_size < __pa(_end) + SZ_256K)
		panic("Not enough memory: %lu KB, and this kernel takes %lu KB",
		      memory_size / SZ_1K, __pa(_end) / SZ_1K);

	map_early_memory();
	memblock_add(0, memory_size);
	memblock_reserve(0, __pa(EARLY_END));
	memblock_reserve(BOOT_SPT, early_mapped / HWPAGE_SIZE * sizeof(u32));
	memblock_reserve(__pa(_text), _end - _text);
	memblock_set_current_limit(min(memory_size, early_mapped));

	if (IS_ENABLED(CONFIG_BLK_DEV_INITRD) && boot_params.initrd_size) {
		if (boot_params.initrd_start > memory_size ||
		    boot_params.initrd_size > memory_size - boot_params.initrd_start)
			panic("Not enough memory: %lu KB, and the initrd ends at %u KB",
			      memory_size / SZ_1K,
			      DIV_ROUND_UP(boot_params.initrd_start + boot_params.initrd_size, SZ_1K));
		initrd_start = (unsigned long)__va(boot_params.initrd_start);
		initrd_end = initrd_start + boot_params.initrd_size;
		memblock_reserve(boot_params.initrd_start, boot_params.initrd_size);
	}
	reserve_qbus_map();
}

static void __init setup_user_page(void)
{
	memcpy((void *)USER_PAGE, user_page_start, user_page_end - user_page_start);
}

void __init setup_arch(char **cmdline_p)
{
	if (IS_ENABLED(CONFIG_EARLY_PRINTK))
		early_console_init();

	setup_initial_init_mm(_stext, _etext, _edata, _end);

	if (boot_params.cmdline[0])
		strscpy(boot_command_line, boot_params.cmdline, COMMAND_LINE_SIZE);
	else
		strscpy(boot_command_line, CONFIG_CMDLINE, COMMAND_LINE_SIZE);
	if (boot_flags & 2)			/* B/R5:2, as BSD has it */
		strlcat(boot_command_line, " single", COMMAND_LINE_SIZE);
	*cmdline_p = boot_command_line;
	parse_early_param();

	setup_memory();
	setup_user_page();
	paging_init();
}

/*
 * With too little memory, drivers may wait for it forever, and programs only
 * read their pages from the disk again and again. So say it before both.
 */
static int __init check_free_memory(void)
{
	unsigned long free = nr_free_pages() * (PAGE_SIZE / SZ_1K);

	if (free < SZ_1M / SZ_1K)
		pr_warn_once("Only %lu KB of memory left, this may not be enough\n", free);
	return 0;
}
core_initcall(check_free_memory);
late_initcall_sync(check_free_memory);

static int show_cpuinfo(struct seq_file *m, void *v)
{
	seq_printf(m, "machine\t\t: MicroVAX 3900 (KA655)\n"
		   "cpu\t\t: CVAX\n"
		   "sid\t\t: %08lx\n", mfpr(PR_SID));
	return 0;
}

static void *c_start(struct seq_file *m, loff_t *pos)
{
	return *pos ? NULL : (void *)1;
}

static void *c_next(struct seq_file *m, void *v, loff_t *pos)
{
	++*pos;
	return NULL;
}

static void c_stop(struct seq_file *m, void *v)
{
}

const struct seq_operations cpuinfo_op = {
	.start	= c_start,
	.next	= c_next,
	.stop	= c_stop,
	.show	= show_cpuinfo,
};
