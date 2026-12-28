// SPDX-License-Identifier: GPL-2.0
/*
 * The console terminal of a VAX, which is part of the processor: four
 * processor registers, one character at a time, and an interrupt for each
 * direction. The line speed is set by a switch.
 */
#include <linux/console.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/platform_device.h>
#include <linux/serial.h>
#include <linux/serial_core.h>
#include <linux/tty_flip.h>
#include <asm/irq.h>
#include <asm/vaxregs.h>

/* Bits of the status registers RXCS and TXCS */
#define CS_IE		0x40
#define CS_READY	0x80

/* Received data: errors above the character */
#define RXDB_BREAK	0x0800
#define RXDB_FRAMING	0x2000
#define RXDB_OVERRUN	0x4000
#define RXDB_ERROR	0x8000

#define RX_IRQ		SCB_TO_IRQ(SCB_CONSOLE_RX)
#define TX_IRQ		SCB_TO_IRQ(SCB_CONSOLE_TX)

static struct uart_port vax_port;

static unsigned int vax_tx_empty(struct uart_port *port)
{
	return mfpr(PR_TXCS) & CS_READY ? TIOCSER_TEMT : 0;
}

static void vax_set_mctrl(struct uart_port *port, unsigned int mctrl)
{
}

static unsigned int vax_get_mctrl(struct uart_port *port)
{
	return TIOCM_CAR | TIOCM_DSR | TIOCM_CTS;
}

static void vax_stop_tx(struct uart_port *port)
{
	mtpr(0, PR_TXCS);
}

/* The transmitter is ready most of the time, and then interrupts at once. */
static void vax_start_tx(struct uart_port *port)
{
	mtpr(CS_IE, PR_TXCS);
}

static void vax_stop_rx(struct uart_port *port)
{
	mtpr(0, PR_RXCS);
}

static void vax_break_ctl(struct uart_port *port, int state)
{
}

static irqreturn_t vax_rx_interrupt(int irq, void *dev)
{
	struct uart_port *port = dev;

	uart_port_lock(port);
	while (mfpr(PR_RXCS) & CS_READY) {
		unsigned int data = mfpr(PR_RXDB);
		u8 flag = TTY_NORMAL;

		port->icount.rx++;
		if (data & RXDB_ERROR) {
			if (data & RXDB_BREAK) {
				port->icount.brk++;
				flag = TTY_BREAK;
				if (uart_handle_break(port))
					continue;
			} else if (data & RXDB_FRAMING) {
				port->icount.frame++;
				flag = TTY_FRAME;
			}
			if (data & RXDB_OVERRUN)
				port->icount.overrun++;
		}
		if (uart_prepare_sysrq_char(port, data & 0xff))
			continue;
		uart_insert_char(port, data, RXDB_OVERRUN, data & 0xff, flag);
	}
	uart_unlock_and_check_sysrq(port);
	tty_flip_buffer_push(&port->state->port);
	return IRQ_HANDLED;
}

static irqreturn_t vax_tx_interrupt(int irq, void *dev)
{
	struct uart_port *port = dev;
	u8 ch;

	uart_port_tx_limited(port, ch, 1,
			     mfpr(PR_TXCS) & CS_READY,
			     ({ mtpr(ch, PR_TXDB); }),
			     ({}));
	return IRQ_HANDLED;
}

static int vax_startup(struct uart_port *port)
{
	int err;

	err = vax_map_irq(RX_IRQ) ? : vax_map_irq(TX_IRQ);
	if (err)
		return err;
	err = request_irq(RX_IRQ, vax_rx_interrupt, 0, "console-rx", port);
	if (err)
		return err;
	err = request_irq(TX_IRQ, vax_tx_interrupt, 0, "console-tx", port);
	if (err) {
		free_irq(RX_IRQ, port);
		return err;
	}
	mtpr(CS_IE, PR_RXCS);
	return 0;
}

static void vax_shutdown(struct uart_port *port)
{
	mtpr(0, PR_RXCS);
	mtpr(0, PR_TXCS);
	free_irq(RX_IRQ, port);
	free_irq(TX_IRQ, port);
}

static void vax_set_termios(struct uart_port *port, struct ktermios *termios,
			    const struct ktermios *old)
{
	unsigned long flags;

	termios->c_cflag &= ~(CSIZE | CSTOPB | PARENB | CMSPAR | CRTSCTS);
	termios->c_cflag |= CS8 | CLOCAL;
	tty_termios_encode_baud_rate(termios, 9600, 9600);

	uart_port_lock_irqsave(port, &flags);
	port->read_status_mask = RXDB_OVERRUN;
	port->ignore_status_mask = termios->c_iflag & IGNPAR ? RXDB_OVERRUN : 0;
	uart_update_timeout(port, termios->c_cflag, 9600);
	uart_port_unlock_irqrestore(port, flags);
}

static const char *vax_type(struct uart_port *port)
{
	return "VAX console";
}

static void vax_config_port(struct uart_port *port, int flags)
{
	port->type = PORT_GENERIC;
}

static int vax_verify_port(struct uart_port *port, struct serial_struct *ser)
{
	return ser->type == PORT_UNKNOWN || ser->type == PORT_GENERIC ? 0 : -EINVAL;
}

static void vax_putchar(struct uart_port *port, unsigned char ch)
{
	while (!(mfpr(PR_TXCS) & CS_READY))
		cpu_relax();
	mtpr(ch, PR_TXDB);
}

#ifdef CONFIG_CONSOLE_POLL
static int vax_poll_get_char(struct uart_port *port)
{
	return mfpr(PR_RXCS) & CS_READY ? mfpr(PR_RXDB) & 0xff : NO_POLL_CHAR;
}
#endif

static const struct uart_ops vax_uart_ops = {
	.tx_empty	= vax_tx_empty,
	.set_mctrl	= vax_set_mctrl,
	.get_mctrl	= vax_get_mctrl,
	.stop_tx	= vax_stop_tx,
	.start_tx	= vax_start_tx,
	.stop_rx	= vax_stop_rx,
	.break_ctl	= vax_break_ctl,
	.startup	= vax_startup,
	.shutdown	= vax_shutdown,
	.set_termios	= vax_set_termios,
	.type		= vax_type,
	.config_port	= vax_config_port,
	.verify_port	= vax_verify_port,
#ifdef CONFIG_CONSOLE_POLL
	.poll_get_char	= vax_poll_get_char,
	.poll_put_char	= vax_putchar,
#endif
};

static struct uart_driver vax_uart_driver;

static struct uart_port vax_port = {
	.ops		= &vax_uart_ops,
	.type		= PORT_GENERIC,
	.iotype		= UPIO_MEM,
	.membase	= (void __iomem *)1,	/* there is none, but 0 is "absent" */
	.irq		= RX_IRQ,
	.uartclk	= 9600 * 16,
	.fifosize	= 1,
	.flags		= UPF_FIXED_TYPE | UPF_BOOT_AUTOCONF,
	.line		= 0,
	.has_sysrq	= IS_ENABLED(CONFIG_MAGIC_SYSRQ),
};

static void vax_console_write(struct console *co, const char *s, unsigned int n)
{
	struct uart_port *port = &vax_port;
	unsigned long flags;
	bool locked = true;
	u32 cs;

	if (oops_in_progress)
		locked = uart_port_trylock_irqsave(port, &flags);
	else
		uart_port_lock_irqsave(port, &flags);

	cs = mfpr(PR_TXCS);
	mtpr(0, PR_TXCS);
	uart_console_write(port, s, n, vax_putchar);
	mtpr(cs & CS_IE, PR_TXCS);

	if (locked)
		uart_port_unlock_irqrestore(port, flags);
}

static int __init vax_console_setup(struct console *co, char *options)
{
	return uart_set_options(&vax_port, co, 9600, 'n', 8, 'n');
}

static struct console vax_console = {
	.name	= "ttyS",
	.write	= vax_console_write,
	.device	= uart_console_device,
	.setup	= vax_console_setup,
	.flags	= CON_PRINTBUFFER,
	.index	= 0,
	.data	= &vax_uart_driver,
};

static int __init vax_console_init(void)
{
	spin_lock_init(&vax_port.lock);
	register_console(&vax_console);
	return 0;
}
console_initcall(vax_console_init);

static struct uart_driver vax_uart_driver = {
	.owner		= THIS_MODULE,
	.driver_name	= "vax_console",
	.dev_name	= "ttyS",
	.major		= TTY_MAJOR,
	.minor		= 64,
	.nr		= 1,
	.cons		= &vax_console,
};

static int __init vax_uart_init(void)
{
	struct platform_device *pdev;
	int err;

	err = uart_register_driver(&vax_uart_driver);
	if (err)
		return err;

	pdev = platform_device_register_simple("vax-console", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		err = PTR_ERR(pdev);
		goto unregister;
	}
	vax_port.dev = &pdev->dev;
	err = uart_add_one_port(&vax_uart_driver, &vax_port);
	if (!err)
		return 0;

	platform_device_unregister(pdev);
unregister:
	uart_unregister_driver(&vax_uart_driver);
	return err;
}
device_initcall(vax_uart_init);
