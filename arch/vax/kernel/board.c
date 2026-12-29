// SPDX-License-Identifier: GPL-2.0
/*
 * The KA655 board: bus errors, delays, and how to stop.
 */
#include <linux/delay.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/printk.h>
#include <linux/reboot.h>
#include <asm/ka655.h>
#include <asm/pgtable.h>
#include <asm/setup.h>
#include <asm/time.h>
#include <asm/traps.h>
#include <asm/uaccess.h>

void __iomem *cqbic;
void __iomem *ssc;

void __init board_map(unsigned long addr)
{
	system_page_set(addr, pfn_pte(PFN_DOWN(CQBIC_PHYS), PAGE_KERNEL));
	cqbic = (void __iomem *)addr;
	addr += PAGE_SIZE;
	system_page_set(addr, pfn_pte(PFN_DOWN(SSC_PHYS), PAGE_KERNEL));
	ssc = (void __iomem *)addr;
	mtpr(0, PR_TBIA);
}

/* ---- bus errors ---- */

/* The fixup for these also serves the machine check, see do_severe(). */
int vax_probe_readw(const volatile void __iomem *addr, u16 *val)
{
	unsigned long v;
	int err;

	__get_user_asm("movzwl", v, (const volatile u16 __force *)addr, err);
	*val = v;
	return err ? -ENXIO : 0;
}
EXPORT_SYMBOL(vax_probe_readw);

int vax_probe_readl(const volatile void __iomem *addr, u32 *val)
{
	unsigned long v;
	int err;

	__get_user_asm("movl", v, (const volatile u32 __force *)addr, err);
	*val = v;
	return err ? -ENXIO : 0;
}
EXPORT_SYMBOL(vax_probe_readl);

void board_clear_errors(void)
{
	mtpr(0, PR_MSER);
	if (!cqbic)
		return;
	__raw_writel(DSER_ERRORS, cqbic + CQBIC_DSER);
	__raw_writel(__raw_readl(ssc + SSC_CBTCR), ssc + SSC_CBTCR);
}

void board_show_errors(void)
{
	pr_err_ratelimited("Bus error: DSER %04x, bus page %04x, memory page %05x, CBTCR %08x\n",
			   __raw_readl(cqbic + CQBIC_DSER),
			   __raw_readl(cqbic + CQBIC_MEAR),
			   __raw_readl(cqbic + CQBIC_SEAR),
			   __raw_readl(ssc + SSC_CBTCR));
}

/* ---- delays: by the clock, because instructions take any time in a simulator ---- */

void __delay(unsigned long us)
{
	u32 start = ssc_microseconds();

	while (ssc_microseconds() - start <= us)
		;
}
EXPORT_SYMBOL(__delay);

void __udelay(unsigned long us)
{
	__delay(us);
}
EXPORT_SYMBOL(__udelay);

void __ndelay(unsigned long ns)
{
	__delay(ns / 1000);
}
EXPORT_SYMBOL(__ndelay);

/* us * 2^32 / 1000000 */
void __const_udelay(unsigned long xloops)
{
	__delay(((u64)xloops * 1000000) >> 32);
}
EXPORT_SYMBOL(__const_udelay);

/* ---- the end ---- */

/*
 * HALT enters the console program in the boot ROM. It prints a message, and
 * does what its mailbox in the battery-backed memory says.
 */
static void __noreturn console_halt(u8 action)
{
	local_irq_disable();
	remember_day();
	mtpr(0, PR_IORESET);
	__raw_writeb(action, ssc + SSC_RAM);
	for (;;)
		asm volatile("halt");
}

void machine_restart(char *cmd)
{
	do_kernel_restart(cmd);
	console_halt(CPMBX_BOOT);
}

void machine_halt(void)
{
	console_halt(CPMBX_HALT);
}

/* There is no switch that software can reach. */
static void board_power_off(void)
{
	console_halt(CPMBX_HALT);
}

void machine_power_off(void)
{
	do_kernel_power_off();
	console_halt(CPMBX_HALT);
}

static int __init power_off_init(void)
{
	return register_platform_power_off(board_power_off);
}
arch_initcall(power_off_init);
