// SPDX-License-Identifier: GPL-2.0
/*
 * Terminal lines of the DZV11 and DZQ11 (four of them) and the DZ11 (eight):
 * /dev/ttyDZ0 and so on.
 *
 * A scanner goes over the lines. For sending, it stops at a line that is
 * enabled and has room for a character, says which one, and interrupts. What
 * all lines receive goes into one queue of 64 characters, the silo.
 *
 * There is DTR, carrier detect and ring for each line, but no RTS and CTS,
 * and no interrupt when a modem signal changes: a timer looks.
 *
 * The parameters of a line and the break bits can only be written.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/serial.h>
#include <linux/serial_core.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/tty.h>
#include <linux/tty_flip.h>

#include <asm/qbus.h>

#define DZ_CSR		0
#define   CSR_CLR		0x0010
#define   CSR_SCAN		0x0020
#define   CSR_RX_IE		0x0040
#define   CSR_TX_LINE		0x0700
#define   CSR_TX_IE		0x4000
#define   CSR_TX_READY		0x8000
#define DZ_RBUF		2	/* read */
#define   RBUF_LINE		0x0700
#define   RBUF_PARITY		0x1000
#define   RBUF_FRAMING		0x2000
#define   RBUF_OVERRUN		0x4000
#define   RBUF_VALID		0x8000
#define DZ_LPR		2	/* write, words only */
#define   LPR_SIZE(bits)	(((bits) - 5) << 3)
#define   LPR_2STOP		0x0020
#define   LPR_PARITY		0x0040
#define   LPR_ODD		0x0080
#define   LPR_SPEED(index)	((index) << 8)
#define   LPR_RX_ON		0x1000
#define DZ_TCR		4	/* line enable, and DTR above it */
#define DZ_MSR		6	/* read: ring, and carrier above it */
#define DZ_TBUF		6	/* write, a byte */
#define DZ_BREAK	7	/* write, a byte with a bit for each line */

#define DZ_MAX_LINES	8
#define DZ_SILO		64
#define DZ_NR		16	/* lines of all controllers */
#define DZ_MODEM_POLL	(HZ / 4)

/* For private use in the read and ignore masks */
#define DZ_IGNORE_ALL	0x10000

struct dz {
	struct qbus_device	*qdev;
	void __iomem		*regs;
	unsigned int		lines;
	spinlock_t		lock;		/* the shadow registers */
	u16			tcr;
	u8			breaks;
	u16			msr;		/* as the timer saw it last */
	unsigned int		modem;		/* lines to look after */
	struct timer_list	timer;
	unsigned long		sent[DZ_MAX_LINES];	/* the last character */
	struct uart_port	port[DZ_MAX_LINES];
};

/* The index is what the controller wants to have. 134 stands for 134.5. */
static const unsigned short dz_speeds[] = {
	50, 75, 110, 134, 150, 300, 600, 1200, 1800, 2000, 2400, 3600, 4800,
	7200, 9600, 19200,
};

static unsigned int dz_next_line;

static struct uart_driver dz_uart_driver = {
	.owner		= THIS_MODULE,
	.driver_name	= "dzq11",
	.dev_name	= "ttyDZ",
	.nr		= DZ_NR,
};

/* The lines of a controller follow each other in its array. */
static unsigned int dz_index(struct uart_port *port)
{
	struct dz *dz = port->private_data;

	return port - dz->port;
}

static void dz_change_tcr(struct dz *dz, u16 clear, u16 set)
{
	unsigned long flags;

	spin_lock_irqsave(&dz->lock, flags);
	dz->tcr = (dz->tcr & ~clear) | set;
	writew(dz->tcr, dz->regs + DZ_TCR);
	spin_unlock_irqrestore(&dz->lock, flags);
}

static void dz_stop_tx(struct uart_port *port)
{
	dz_change_tcr(port->private_data, BIT(dz_index(port)), 0);
}

/* ---- interrupts ---- */

static irqreturn_t dz_receive(int irq, void *data)
{
	struct dz *dz = data;
	struct uart_port *port;
	unsigned int touched = 0, status, line, n;
	irqreturn_t ret = IRQ_NONE;
	u16 buf;
	u8 ch, flag;

	for (n = 0; n < 2 * DZ_SILO; n++) {
		buf = readw(dz->regs + DZ_RBUF);
		if (!(buf & RBUF_VALID))
			break;
		ret = IRQ_HANDLED;
		line = FIELD_GET(RBUF_LINE, buf);
		if (line >= dz->lines)
			continue;
		port = &dz->port[line];
		ch = buf;
		flag = TTY_NORMAL;
		status = buf & (RBUF_PARITY | RBUF_FRAMING | RBUF_OVERRUN);

		uart_port_lock(port);
		port->icount.rx++;
		if (unlikely(status)) {
			if (status & RBUF_OVERRUN)
				port->icount.overrun++;
			if (status & RBUF_FRAMING && !ch) {
				port->icount.brk++;
				if (uart_handle_break(port))
					goto next;
				flag = TTY_BREAK;
			} else if (status & RBUF_FRAMING) {
				port->icount.frame++;
				flag = TTY_FRAME;
			} else if (status & RBUF_PARITY) {
				port->icount.parity++;
				flag = TTY_PARITY;
			}
			status &= port->read_status_mask;
			if (!status)
				flag = TTY_NORMAL;
		}
		if (port->ignore_status_mask & DZ_IGNORE_ALL)
			goto next;
		uart_insert_char(port, status, RBUF_OVERRUN, ch, flag);
		touched |= BIT(line);
next:
		uart_port_unlock(port);
	}
	for (line = 0; touched; line++, touched >>= 1)
		if (touched & 1)
			tty_flip_buffer_push(&dz->port[line].state->port);
	return ret;
}

static irqreturn_t dz_transmit(int irq, void *data)
{
	struct dz *dz = data;
	struct uart_port *port;
	unsigned int line, n;
	u16 csr;
	u8 ch;

	/* The scanner may have found the next line by the time we look again. */
	for (n = 0; n < 2 * DZ_MAX_LINES; n++) {
		csr = readw(dz->regs + DZ_CSR);
		if (!(csr & CSR_TX_READY))
			break;
		line = FIELD_GET(CSR_TX_LINE, csr);
		if (line >= dz->lines)
			break;
		port = &dz->port[line];

		uart_port_lock(port);
		if (!port->x_char && uart_tx_stopped(port)) {
			dz_stop_tx(port);
		} else {
			uart_port_tx_limited(port, ch, 1, true,
					     writeb(ch, dz->regs + DZ_TBUF),
					     ({}));
			dz->sent[line] = jiffies;
		}
		uart_port_unlock(port);
	}
	return n ? IRQ_HANDLED : IRQ_NONE;
}

static void dz_look_at_modems(struct timer_list *t)
{
	struct dz *dz = timer_container_of(dz, t, timer);
	struct uart_port *port;
	unsigned int line, lines;
	unsigned long flags;
	u16 msr, changed;

	spin_lock_irqsave(&dz->lock, flags);
	msr = readw(dz->regs + DZ_MSR);
	changed = msr ^ dz->msr;
	dz->msr = msr;
	lines = dz->modem;
	if (lines)
		mod_timer(&dz->timer, jiffies + DZ_MODEM_POLL);
	spin_unlock_irqrestore(&dz->lock, flags);

	for (line = 0; line < dz->lines; line++) {
		if (!(lines & BIT(line)) || !(changed & (0x101 << line)))
			continue;
		port = &dz->port[line];
		uart_port_lock_irqsave(port, &flags);
		if (changed & BIT(line) && !(msr & BIT(line)))
			port->icount.rng++;
		if (changed & (0x100 << line))
			uart_handle_dcd_change(port, msr & (0x100 << line));
		wake_up_interruptible(&port->state->port.delta_msr_wait);
		uart_port_unlock_irqrestore(port, flags);
	}
}

/* ---- what serial_core asks for ---- */

/*
 * The line is enabled as long as we have something to send. Then two characters
 * may still be in the controller, which does not tell.
 */
static unsigned int dz_tx_empty(struct uart_port *port)
{
	struct dz *dz = port->private_data;
	unsigned int line = dz_index(port);

	if (dz->tcr & BIT(line) ||
	    time_before_eq(jiffies, dz->sent[line] +
				    nsecs_to_jiffies(2 * port->frame_time) + 1))
		return 0;
	return TIOCSER_TEMT;
}

static void dz_set_mctrl(struct uart_port *port, unsigned int mctrl)
{
	u16 dtr = 0x100 << dz_index(port);

	dz_change_tcr(port->private_data, dtr, mctrl & TIOCM_DTR ? dtr : 0);
}

static unsigned int dz_get_mctrl(struct uart_port *port)
{
	struct dz *dz = port->private_data;
	unsigned int line = dz_index(port), mctrl = TIOCM_CTS | TIOCM_DSR;
	u16 msr = readw(dz->regs + DZ_MSR);

	if (msr & BIT(line))
		mctrl |= TIOCM_RNG;
	if (msr & (0x100 << line))
		mctrl |= TIOCM_CAR;
	return mctrl;
}

static void dz_start_tx(struct uart_port *port)
{
	dz_change_tcr(port->private_data, 0, BIT(dz_index(port)));
}

static void dz_stop_rx(struct uart_port *port)
{
	port->ignore_status_mask |= DZ_IGNORE_ALL;
}

static void dz_break_ctl(struct uart_port *port, int on)
{
	struct dz *dz = port->private_data;
	unsigned int line = dz_index(port);
	unsigned long flags;

	spin_lock_irqsave(&dz->lock, flags);
	dz->breaks = on ? dz->breaks | BIT(line) : dz->breaks & ~BIT(line);
	writeb(dz->breaks, dz->regs + DZ_BREAK);
	spin_unlock_irqrestore(&dz->lock, flags);
}

/* The receiver goes on in set_termios(), which comes next. */
static int dz_startup(struct uart_port *port)
{
	struct dz *dz = port->private_data;

	/* Nothing is on its way out. */
	dz->sent[dz_index(port)] = jiffies - HZ;
	return 0;
}

static void dz_shutdown(struct uart_port *port)
{
	struct dz *dz = port->private_data;
	unsigned int line = dz_index(port);
	unsigned long flags;

	dz_stop_tx(port);
	dz_break_ctl(port, 0);
	spin_lock_irqsave(&dz->lock, flags);
	dz->modem &= ~BIT(line);
	writew(line, dz->regs + DZ_LPR);
	spin_unlock_irqrestore(&dz->lock, flags);
}

static void dz_set_termios(struct uart_port *port, struct ktermios *termios,
			   const struct ktermios *old)
{
	struct dz *dz = port->private_data;
	unsigned int line = dz_index(port), baud, speed;
	tcflag_t cflag;
	unsigned long flags;
	u16 lpr = line;

	termios->c_cflag &= ~(CMSPAR | CRTSCTS);
	cflag = termios->c_cflag;

	/* The next lower speed that there is */
	baud = uart_get_baud_rate(port, termios, old, 50, 19200);
	for (speed = ARRAY_SIZE(dz_speeds) - 1; speed; speed--)
		if (dz_speeds[speed] <= baud)
			break;
	baud = dz_speeds[speed];
	if (tty_termios_baud_rate(termios))
		tty_termios_encode_baud_rate(termios, baud, baud);

	lpr |= LPR_SPEED(speed) | LPR_SIZE(tty_get_char_size(cflag));
	if (cflag & CSTOPB)
		lpr |= LPR_2STOP;
	if (cflag & PARENB)
		lpr |= LPR_PARITY;
	if (cflag & PARODD)
		lpr |= LPR_ODD;
	if (cflag & CREAD)
		lpr |= LPR_RX_ON;

	uart_port_lock_irqsave(port, &flags);
	uart_update_timeout(port, cflag, baud);

	port->read_status_mask = RBUF_OVERRUN;
	if (termios->c_iflag & INPCK)
		port->read_status_mask |= RBUF_PARITY | RBUF_FRAMING;
	if (termios->c_iflag & (IGNBRK | BRKINT | PARMRK))
		port->read_status_mask |= RBUF_FRAMING;
	port->ignore_status_mask = 0;
	if (termios->c_iflag & IGNPAR)
		port->ignore_status_mask |= RBUF_PARITY | RBUF_FRAMING;
	if (termios->c_iflag & IGNBRK) {
		port->ignore_status_mask |= RBUF_FRAMING;
		if (termios->c_iflag & IGNPAR)
			port->ignore_status_mask |= RBUF_OVERRUN;
	}
	if (!(cflag & CREAD))
		port->ignore_status_mask |= DZ_IGNORE_ALL;

	spin_lock(&dz->lock);
	writew(lpr, dz->regs + DZ_LPR);
	if (UART_ENABLE_MS(port, cflag)) {
		if (!dz->modem) {
			dz->msr = readw(dz->regs + DZ_MSR);
			mod_timer(&dz->timer, jiffies + DZ_MODEM_POLL);
		}
		dz->modem |= BIT(line);
	} else {
		dz->modem &= ~BIT(line);
	}
	spin_unlock(&dz->lock);
	uart_port_unlock_irqrestore(port, flags);
}

static const char *dz_type(struct uart_port *port)
{
	struct dz *dz = port->private_data;

	return dz->lines == 4 ? "DZQ11" : "DZ11";
}

static void dz_config_port(struct uart_port *port, int flags)
{
	port->type = PORT_DZ;
}

static int dz_verify_port(struct uart_port *port, struct serial_struct *ser)
{
	return ser->type != PORT_DZ || ser->irq != port->irq ? -EINVAL : 0;
}

static const struct uart_ops dz_ops = {
	.tx_empty	= dz_tx_empty,
	.set_mctrl	= dz_set_mctrl,
	.get_mctrl	= dz_get_mctrl,
	.stop_tx	= dz_stop_tx,
	.start_tx	= dz_start_tx,
	.stop_rx	= dz_stop_rx,
	.break_ctl	= dz_break_ctl,
	.startup	= dz_startup,
	.shutdown	= dz_shutdown,
	.set_termios	= dz_set_termios,
	.type		= dz_type,
	.config_port	= dz_config_port,
	.verify_port	= dz_verify_port,
};

/* ---- controllers ---- */

/* Clears the controller, which takes 15 microseconds. */
static int dz_reset(struct dz *dz)
{
	unsigned int n;

	writew(CSR_CLR, dz->regs + DZ_CSR);
	for (n = 0; n < 100; n++) {
		if (!(readw(dz->regs + DZ_CSR) & CSR_CLR))
			return 0;
		udelay(10);
	}
	return -ENODEV;
}

static int dz_probe(struct qbus_device *qdev)
{
	struct device *dev = &qdev->dev;
	struct uart_port *port;
	struct dz *dz;
	unsigned int i;
	int err;

	dz = devm_kzalloc(dev, sizeof(*dz), GFP_KERNEL);
	if (!dz)
		return -ENOMEM;
	dz->qdev = qdev;
	dz->regs = qdev->regs;
	spin_lock_init(&dz->lock);
	timer_setup(&dz->timer, dz_look_at_modems, 0);

	err = dz_reset(dz);
	if (err)
		return err;
	/* Are there bits for lines 4 to 7? Nothing is sent, the scanner is off. */
	writew(0x00ff, dz->regs + DZ_TCR);
	i = readw(dz->regs + DZ_TCR) & 0xff;
	writew(0, dz->regs + DZ_TCR);
	if (i != 0x0f && i != 0xff)
		return -ENODEV;
	dz->lines = i == 0xff ? 8 : 4;
	if (dz_next_line + dz->lines > DZ_NR) {
		dev_err(dev, "too many lines\n");
		return -ENOSPC;
	}

	for (i = 0; i < dz->lines; i++) {
		port = &dz->port[i];
		port->dev = dev;
		port->ops = &dz_ops;
		port->private_data = dz;
		port->iotype = UPIO_MEM;
		port->mapbase = QBUS_IOPAGE_PHYS + qdev->csr;
		port->membase = dz->regs;
		port->irq = qdev->irq;
		port->uartclk = 19200 * 16;
		port->fifosize = 1;
		port->flags = UPF_BOOT_AUTOCONF;
		port->line = dz_next_line + i;
		spin_lock_init(&port->lock);
	}
	qbus_set_drvdata(qdev, dz);

	err = request_irq(qdev->irq, dz_receive, 0, "dzq11-rx", dz);
	if (err)
		return err;
	err = request_irq(qdev->irq + 1, dz_transmit, 0, "dzq11-tx", dz);
	if (err)
		goto err_rx;

	for (i = 0; i < dz->lines; i++) {
		err = uart_add_one_port(&dz_uart_driver, &dz->port[i]);
		if (err)
			goto err_ports;
	}
	dz_next_line += dz->lines;
	writew(CSR_SCAN | CSR_RX_IE | CSR_TX_IE, dz->regs + DZ_CSR);
	return 0;

err_ports:
	while (i--)
		uart_remove_one_port(&dz_uart_driver, &dz->port[i]);
	free_irq(qdev->irq + 1, dz);
err_rx:
	free_irq(qdev->irq, dz);
	return err;
}

static void dz_remove(struct qbus_device *qdev)
{
	struct dz *dz = qbus_get_drvdata(qdev);
	unsigned int i;

	for (i = 0; i < dz->lines; i++)
		uart_remove_one_port(&dz_uart_driver, &dz->port[i]);
	timer_shutdown_sync(&dz->timer);
	dz_reset(dz);
	free_irq(qdev->irq + 1, dz);
	free_irq(qdev->irq, dz);
}

static struct qbus_driver dz_driver = {
	.type	= "dzq",
	.probe	= dz_probe,
	.remove	= dz_remove,
	.driver	= {
		.name			= "dzq11",
		/* Line numbers are not given out twice. */
		.suppress_bind_attrs	= true,
	},
};

static int __init dz_init(void)
{
	int err = uart_register_driver(&dz_uart_driver);

	if (err)
		return err;
	err = qbus_register_driver(&dz_driver);
	if (err)
		uart_unregister_driver(&dz_uart_driver);
	return err;
}
module_init(dz_init);

static void __exit dz_exit(void)
{
	qbus_unregister_driver(&dz_driver);
	uart_unregister_driver(&dz_uart_driver);
}
module_exit(dz_exit);

MODULE_DESCRIPTION("DEC DZ11, DZV11 and DZQ11 terminal lines");
MODULE_LICENSE("GPL");
