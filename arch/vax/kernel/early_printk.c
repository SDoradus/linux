// SPDX-License-Identifier: GPL-2.0
/*
 * The console before its driver, through processor registers that every VAX
 * has. Used from the first line on.
 */
#include <linux/console.h>
#include <linux/init.h>
#include <asm/setup.h>
#include <asm/vaxregs.h>

#define TXCS_READY	0x80

static void ipr_putc(char c)
{
	while (!(mfpr(PR_TXCS) & TXCS_READY))
		;
	mtpr(c, PR_TXDB);
}

static void ipr_write(struct console *con, const char *s, unsigned int n)
{
	while (n--) {
		if (*s == '\n')
			ipr_putc('\r');
		ipr_putc(*s++);
	}
}

static struct console ipr_console = {
	.name	= "ipr",
	.write	= ipr_write,
	.flags	= CON_PRINTBUFFER | CON_BOOT | CON_ANYTIME,
	.index	= -1,
};

void __init early_console_init(void)
{
	register_console(&ipr_console);
}
