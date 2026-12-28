// SPDX-License-Identifier: GPL-2.0
/*
 * Hardware page tables.
 *
 * The VAX has three page tables. That of system space is one array in
 * physical memory, with an entry of 4 bytes for each 512 bytes of space. We
 * write it when Linux changes the kernel's tables, and it is always complete.
 *
 * Those of a program, for P0 and P1, are arrays too, but in system space, so
 * that they can have holes. For 256 MB they would take 2 MB. Only a part is
 * ever used, so to us they are a cache of Linux's page tables, a second level
 * of the TLB in memory:
 *
 *  - A "table" is a hardware page full of entries: 128, for 64 KB of a
 *    program. They come from a pool of fixed size.
 *  - A "window" is a range of system space where the tables of one program
 *    appear, at the place their address asks for. There are a few windows, for
 *    the programs that ran last, as other processors have address space
 *    identifiers.
 *
 * Whatever is in them can be thrown away at any time: the program faults, and
 * hwpt_fault() gets it back from Linux's tables. There, too, a page is marked
 * accessed and dirty; it has no valid, or no writable entry here before that.
 */
#include <linux/init.h>
#include <linux/memblock.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/sched.h>
#include <linux/sizes.h>
#include <asm/ka655.h>
#include <asm/mmu_context.h>
#include <asm/pgalloc.h>
#include <asm/pgtable.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/tlbflush.h>
#include <asm/user_page.h>
#include "hwpt.h"

#define TABLE_ENTRIES	(HWPAGE_SIZE / sizeof(u32))
#define TABLE_SHIFT	(HWPAGE_SHIFT + 7)	/* of a program's space */
#define TABLE_SPAN	(1UL << TABLE_SHIFT)
#define PAGES_PER_TABLE	(TABLE_SPAN / PAGE_SIZE)

#define P1_BASE		0x40000000UL
#define P1_TABLES	(P1_SIZE >> TABLE_SHIFT)

/* Beyond this number of pages, empty the whole translation buffer. */
#define SINGLE_FLUSHES	4

unsigned long p0_end __ro_after_init;
unsigned long vmap_stack_start __ro_after_init;
unsigned long vmalloc_start __ro_after_init;
unsigned long vmalloc_end __ro_after_init;
EXPORT_SYMBOL(vmap_stack_start);
EXPORT_SYMBOL(vmalloc_start);
EXPORT_SYMBOL(vmalloc_end);

/* The system page table */
static u32 *spt = (u32 *)(PAGE_OFFSET + BOOT_SPT);

struct hwpt_window {
	struct mm_struct *mm;		/* whose it is, or NULL */
	unsigned long base;		/* where it is in system space */
	u32 *map;			/* its entries in the system page table */
	int tables;			/* list of its tables, or NO_TABLE */
};

#define NO_TABLE	(-1)

static struct hwpt_window *windows __ro_after_init;
static unsigned int nr_windows __ro_after_init;
static struct hwpt_window *loaded;	/* what the processor uses */

/* The pool; info[] has what belongs to each table */
static u32 (*pool)[TABLE_ENTRIES] __ro_after_init;
static struct {
	short next;			/* in the list of a window, or free */
	unsigned short slot;		/* place in the window */
} *info __ro_after_init;
static unsigned int nr_tables __ro_after_init;
static int free_tables = NO_TABLE;

static struct pcb pcb = {
	.p0lr	= 4 << 24,		/* no asynchronous traps */
};

/* ---- system space ---- */

/* Write the entries for a page. They count physical pages of 512 bytes. */
static __always_inline void set_entries(u32 *entry, u32 val)
{
	if (!val) {
		memset(entry, 0, HWPAGES_PER_PAGE * sizeof(u32));
		return;
	}
	BUILD_BUG_ON(HWPAGES_PER_PAGE != 8);
	entry[0] = val;
	entry[1] = val + 1;
	entry[2] = val + 2;
	entry[3] = val + 3;
	entry[4] = val + 4;
	entry[5] = val + 5;
	entry[6] = val + 6;
	entry[7] = val + 7;
}

static inline u32 page_frame(pte_t pte)
{
	return pte_pfn(pte) << (PAGE_SHIFT - HWPAGE_SHIFT);
}

void system_page_set(unsigned long addr, pte_t pte)
{
	u32 val = 0;

	if (pte_present(pte))
		val = HWPTE_V | HWPTE_M | page_frame(pte) |
		      (pte_write(pte) ? HWPTE_KW : HWPTE_KR);
	set_entries(&spt[(addr - PAGE_OFFSET) >> HWPAGE_SHIFT], val);
}

#ifdef CONFIG_STRICT_KERNEL_RWX
/* The kernel's text and constants */
void mark_rodata_ro(void)
{
	unsigned long addr;

	for (addr = (unsigned long)_text; addr < (unsigned long)__end_rodata;
	     addr += PAGE_SIZE)
		system_page_set(addr, pfn_pte(PFN_DOWN(__pa(addr)), PAGE_KERNEL_RO));
	mtpr(0, PR_TBIA);
}
#endif

/* ---- the translation buffer ---- */

static void flush_page(unsigned long addr)
{
	int i;

	for (i = 0; i < HWPAGES_PER_PAGE; i++) {
		mtpr(addr, PR_TBIS);
		addr += HWPAGE_SIZE;
	}
}

void flush_tlb_kernel_range(unsigned long start, unsigned long end)
{
	if (end - start > SINGLE_FLUSHES * PAGE_SIZE) {
		mtpr(0, PR_TBIA);
		return;
	}
	for (start &= PAGE_MASK; start < end; start += PAGE_SIZE)
		flush_page(start);
}

/* ---- tables and windows ---- */

/* Take all tables from a window. */
static void release_tables(struct hwpt_window *w)
{
	int t = w->tables;

	if (t == NO_TABLE)
		return;
	for (;;) {
		w->map[info[t].slot] = 0;
		if (info[t].next == NO_TABLE)
			break;
		t = info[t].next;
	}
	info[t].next = free_tables;
	free_tables = w->tables;
	w->tables = NO_TABLE;
	mtpr(0, PR_TBIA);
}

/* The pool is empty. Take all tables of some other window, or of this one. */
static void reclaim_tables(struct hwpt_window *w)
{
	static unsigned int next;
	unsigned int i;

	for (i = 0; i < nr_windows; i++) {
		struct hwpt_window *victim = &windows[next];

		if (++next == nr_windows)
			next = 0;
		if (victim != w && victim->tables != NO_TABLE) {
			release_tables(victim);
			return;
		}
	}
	release_tables(w);
}

/* The place in a window for an address, or -1 if it is not in P0 or P1 */
static __always_inline int table_slot(unsigned long addr)
{
	if (addr < p0_end)
		return addr >> TABLE_SHIFT;
	if (addr >= P1_START && addr < TASK_SIZE)
		return (p0_end + (addr - P1_START)) >> TABLE_SHIFT;
	return -1;
}

static __always_inline u32 *find_table(struct hwpt_window *w, unsigned int slot)
{
	u32 entry = w->map[slot];

	return entry ? __va((entry & HWPTE_PFN) << HWPAGE_SHIFT) : NULL;
}

static u32 *new_table(struct hwpt_window *w, unsigned int slot)
{
	int t;

	if (free_tables == NO_TABLE)
		reclaim_tables(w);
	t = free_tables;
	free_tables = info[t].next;
	info[t].next = w->tables;
	info[t].slot = slot;
	w->tables = t;

	memset(pool[t], 0, HWPAGE_SIZE);
	w->map[slot] = HWPTE_V | HWPTE_KW | HWPTE_M | (__pa(pool[t]) >> HWPAGE_SHIFT);
	return pool[t];
}

static struct hwpt_window *new_window(struct mm_struct *mm)
{
	static unsigned int next;
	struct hwpt_window *w;
	unsigned int i;

	for (i = 0; i < nr_windows; i++) {
		w = &windows[next];
		if (++next == nr_windows)
			next = 0;
		if (!w->mm)
			break;
	}
	if (w->mm) {
		release_tables(w);
		w->mm->context.window = NULL;
	}
	w->mm = mm;
	mm->context.window = w;
	return w;
}

void destroy_context(struct mm_struct *mm)
{
	struct hwpt_window *w = mm->context.window;

	if (!w)
		return;
	release_tables(w);
	w->mm = NULL;
	mm->context.window = NULL;
}

void switch_mm(struct mm_struct *prev, struct mm_struct *next, struct task_struct *tsk)
{
	struct hwpt_window *w = next->context.window;
	unsigned long flags;

	if (w && w == loaded)
		return;

	local_irq_save(flags);
	if (!w)
		w = new_window(next);
	loaded = w;
	pcb.p0br = w->base;
	/* P1's table is addressed as if it began with P1. */
	pcb.p1br = w->base + (p0_end >> TABLE_SHIFT) * HWPAGE_SIZE -
		   (P1_START - P1_BASE) / HWPAGE_SIZE * sizeof(u32);
	load_process_space(&pcb, __pa(&pcb));
	local_irq_restore(flags);
}

/* ---- filling ---- */

/*
 * The entry for a program's page. The modified bit is always set, so that the
 * processor need not do it: a clean page is not writable.
 */
static __always_inline u32 user_entry(pte_t pte)
{
	const unsigned long readable = _PAGE_PRESENT | _PAGE_ACCESSED | _PAGE_READ;
	const unsigned long writable = _PAGE_WRITE | _PAGE_DIRTY;

	if ((pte_val(pte) & readable) != readable)
		return 0;
	return HWPTE_V | HWPTE_M | page_frame(pte) |
	       ((pte_val(pte) & writable) == writable ? HWPTE_UW : HWPTE_UR);
}

/* Up to the end of one hardware table. Returns the number of pages done. */
static unsigned int fill_table(struct hwpt_window *w, unsigned long addr,
			       pte_t *ptep, unsigned int nr)
{
	unsigned int n = min(nr, (TABLE_SPAN - addr % TABLE_SPAN) / PAGE_SIZE);
	int slot = table_slot(addr);
	pte_t *end = ptep + n;
	u32 *entry;

	if (slot < 0)
		return n;
	entry = find_table(w, slot);
	if (!entry)
		entry = new_table(w, slot);
	entry += (addr >> HWPAGE_SHIFT) % TABLE_ENTRIES;

	for (; ptep < end; ptep++, entry += HWPAGES_PER_PAGE, addr += PAGE_SIZE) {
		u32 val = user_entry(*ptep);
		u32 old = *entry;

		if (old == val)
			continue;
		set_entries(entry, val);
		if (old && w == loaded)
			flush_page(addr);
	}
	return n;
}

static void fill(struct hwpt_window *w, unsigned long addr, pte_t *ptep, unsigned int nr)
{
	while (nr) {
		unsigned int n = fill_table(w, addr, ptep, nr);

		addr += n * PAGE_SIZE;
		ptep += n;
		nr -= n;
	}
}

/* Linux has mapped pages after a fault, or changed them. */
void update_mmu_cache_range(struct vm_fault *vmf, struct vm_area_struct *vma,
			    unsigned long addr, pte_t *ptep, unsigned int nr)
{
	struct hwpt_window *w = vma->vm_mm->context.window;

	if (w)
		fill(w, addr & PAGE_MASK, ptep, nr);
}

/*
 * See if Linux's tables have what the program wants, and only ours do not. If
 * so, get it together with its neighbours. There is no lock: nothing else runs
 * on this processor, and interrupts leave page tables alone.
 */
bool hwpt_fault(struct mm_struct *mm, unsigned long addr, bool write)
{
	struct hwpt_window *w = mm->context.window;
	pmd_t *pmd = pmd_off(mm, addr);
	pte_t *ptep, pte;

	if (!w || table_slot(addr) < 0 || !pmd_present(*pmd))
		return false;
	ptep = pte_offset_kernel(pmd, addr);
	pte = *ptep;
	if (!pte_present(pte) || !pte_read(pte))
		return false;
	if (write) {
		if (!pte_write(pte))
			return false;
		pte = pte_mkdirty(pte);
	}
	set_pte(ptep, pte_mkyoung(pte));

	addr = ALIGN_DOWN(addr, TABLE_SPAN);
	fill(w, addr, pte_offset_kernel(pmd, addr), PAGES_PER_TABLE);
	return true;
}

/* ---- flushing ---- */

void flush_tlb_all(void)
{
	unsigned int i;

	for (i = 0; i < nr_windows; i++)
		release_tables(&windows[i]);
	mtpr(0, PR_TBIA);
}

void flush_tlb_mm(struct mm_struct *mm)
{
	if (mm->context.window)
		release_tables(mm->context.window);
}

void flush_tlb_range(struct vm_area_struct *vma, unsigned long start, unsigned long end)
{
	struct hwpt_window *w = vma->vm_mm->context.window;
	unsigned long addr, next;
	bool all = end - start > SINGLE_FLUSHES * PAGE_SIZE;

	if (!w || w->tables == NO_TABLE)
		return;

	for (addr = start & PAGE_MASK; addr < end; addr = next) {
		int slot = table_slot(addr);
		u32 *table;

		next = min(ALIGN_DOWN(addr, TABLE_SPAN) + TABLE_SPAN, PAGE_ALIGN(end));
		if (slot < 0)
			continue;
		table = find_table(w, slot);
		if (!table)
			continue;
		memset(&table[(addr >> HWPAGE_SHIFT) % TABLE_ENTRIES], 0,
		       (next - addr) / HWPAGE_SIZE * sizeof(u32));
		if (w != loaded || all)
			continue;
		for (; addr < next; addr += PAGE_SIZE)
			flush_page(addr);
	}
	if (w == loaded && all)
		mtpr(0, PR_TBIA);
}

void flush_tlb_page(struct vm_area_struct *vma, unsigned long addr)
{
	addr &= PAGE_MASK;
	flush_tlb_range(vma, addr, addr + PAGE_SIZE);
}

/* ---- setting up ---- */

static unsigned long vmalloc_size __initdata;

static int __init parse_vmalloc(char *arg)
{
	vmalloc_size = min(memparse(arg, NULL), SZ_1G);
	return 0;
}
early_param("vmalloc", parse_vmalloc);

/*
 * System space from its beginning: all memory; the vmalloc area, first the
 * part for kernel stacks; the registers of the board; the windows. An entry of
 * the table takes 1/128 of what it maps, so the sizes depend on that of memory:
 *
 *	memory	table: memory	vmalloc		windows		pool	together
 *	32 MB	256 KB		64 KB		8 * 17 KB	128 KB	1.8 %
 *	16 MB	128 KB		32 KB		4 *  9 KB	64 KB	1.6 %
 *	 8 MB	 64 KB		20 KB		4 *  5 KB	32 KB	1.7 %
 *
 * With modules the vmalloc area has 4 MB more (32 KB of table), or 1/4 of memory.
 *
 * A program can fill the vmalloc area, for example with socket filters, each of
 * which takes a page and an invalid one. There are too many ways to do it for
 * a limit, and an area that lasts longer than memory would need a table four
 * times as large. So the stacks do not share it: their part has room for all
 * threads that set_max_threads() allows, and root can always start a process.
 */
void __init paging_init(void)
{
	unsigned long memory = PAGE_ALIGN_DOWN(memblock_end_of_DRAM());
	unsigned long max_zone_pfn[MAX_NR_ZONES] = { 0 };
	unsigned long window_tables, addr, entries, stacks, most;
	unsigned int i;
	u32 *table;

	p0_end = clamp(roundup_pow_of_two(memory), SZ_8M, SZ_128M) * 8;
	nr_windows = clamp(memory / SZ_4M, 4, 16);
	nr_tables = clamp(memory / SZ_128K, 64, 4096);
	if (!vmalloc_size) {
		vmalloc_size = max(memory / 16, SZ_1M);
		if (IS_ENABLED(CONFIG_MODULES))
			vmalloc_size += min(memory / 4, SZ_4M);
	}
	stacks = memory / (THREAD_SIZE * 8) * (THREAD_SIZE + PAGE_SIZE);
	window_tables = (p0_end >> TABLE_SHIFT) + P1_TABLES;

	/* The processor's limit for system space */
	most = SZ_1G - memory - SZ_64K - stacks - BOARD_PAGES * PAGE_SIZE -
	       PAGE_ALIGN(nr_windows * window_tables * HWPAGE_SIZE);
	if (vmalloc_size > most) {
		pr_warn("vmalloc= is too much, system space has room for %luK\n", most / SZ_1K);
		vmalloc_size = most;
	}

	vmap_stack_start = PAGE_OFFSET + memory + SZ_64K;
	vmalloc_start = vmap_stack_start + stacks;
	vmalloc_end = vmalloc_start + PAGE_ALIGN(vmalloc_size);
	addr = vmalloc_end + BOARD_PAGES * PAGE_SIZE;
	entries = (addr + nr_windows * window_tables * HWPAGE_SIZE - PAGE_OFFSET) >>
		  HWPAGE_SHIFT;

	table = memblock_alloc(entries * sizeof(u32), PAGE_SIZE);
	if (!table)
		panic("No room for %lu KB of page tables below %lu KB: is the initrd or vmalloc= too large?",
		      DIV_ROUND_UP(entries, 256), (unsigned long)memblock_get_current_limit() / SZ_1K);
	for (i = 0; i < memory >> HWPAGE_SHIFT; i++)
		table[i] = HWPTE_V | HWPTE_M | HWPTE_KW | i;
	for (i = 0; i < HWPAGES_PER_PAGE; i++)
		table[((USER_PAGE - PAGE_OFFSET) >> HWPAGE_SHIFT) + i] ^= HWPTE_KW ^ HWPTE_URKW;

	/* The mapping of memory is the same as before. */
	mtpr(__pa(table), PR_SBR);
	mtpr(entries, PR_SLR);
	mtpr(0, PR_TBIA);
	spt = table;
	board_map(vmalloc_end);
	memblock_set_current_limit(memory);
	free_early_memory();

	windows = memblock_alloc_or_panic(nr_windows * sizeof(*windows), 4);
	for (i = 0; i < nr_windows; i++) {
		windows[i].base = addr;
		windows[i].map = &spt[(addr - PAGE_OFFSET) >> HWPAGE_SHIFT];
		windows[i].tables = NO_TABLE;
		addr += window_tables * HWPAGE_SIZE;
	}
	pool = memblock_alloc_or_panic(nr_tables * sizeof(*pool), HWPAGE_SIZE);
	info = memblock_alloc_or_panic(nr_tables * sizeof(*info), 4);
	for (i = 0; i < nr_tables; i++) {
		info[i].next = free_tables;
		free_tables = i;
	}
	pcb.p0lr |= p0_end >> HWPAGE_SHIFT;
	pcb.p1lr = (P1_START - P1_BASE) >> HWPAGE_SHIFT;

	pr_info("Page tables: %lu KB for %lu KB of memory, %lu KB of stacks, %lu KB of vmalloc space;\n",
		entries / 256, memory / SZ_1K, stacks / SZ_1K, vmalloc_size / SZ_1K);
	pr_info("  programs: %u windows of %lu MB, %u KB of tables\n",
		nr_windows, p0_end >> 20, nr_tables / 2);

	max_low_pfn = max_pfn = PFN_DOWN(memory);
	max_zone_pfn[ZONE_NORMAL] = max_low_pfn;
	free_area_init(max_zone_pfn);
}
