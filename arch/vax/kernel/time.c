// SPDX-License-Identifier: GPL-2.0
/*
 * Time comes from the two interval timers of the system support chip. They
 * count microseconds: one makes the interrupts, the other runs freely.
 */
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/delay.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/sched_clock.h>
#include <linux/timekeeping.h>
#include <linux/timex.h>
#include <asm/irq.h>
#include <asm/ka655.h>
#include <asm/time.h>

#define EVENT_TIMER	SSC_TIMER(0)
#define COUNT_TIMER	SSC_TIMER(1)
#define FREQUENCY	1000000

static void timer_write(unsigned int reg, u32 val)
{
	__raw_writel(val, ssc + reg);
}

void __init start_counter(void)
{
	timer_write(COUNT_TIMER + TIMER_CSR, TCSR_ERROR | TCSR_DONE);
	timer_write(COUNT_TIMER + TIMER_NEXT, 0);
	timer_write(COUNT_TIMER + TIMER_CSR, TCSR_LOAD | TCSR_RUN);
	lpj_fine = FREQUENCY / HZ;
}

static u64 notrace read_sched_clock(void)
{
	return ssc_microseconds();
}

static u64 read_counter(struct clocksource *cs)
{
	return ssc_microseconds();
}

cycles_t notrace get_cycles(void)
{
	return ssc_microseconds();
}
EXPORT_SYMBOL(get_cycles);

static struct clocksource ssc_clocksource = {
	.name	= "ssc",
	.rating	= 300,
	.read	= read_counter,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

static int event_shutdown(struct clock_event_device *ce)
{
	timer_write(EVENT_TIMER + TIMER_CSR, TCSR_ERROR | TCSR_DONE);
	return 0;
}

static int event_periodic(struct clock_event_device *ce)
{
	event_shutdown(ce);
	timer_write(EVENT_TIMER + TIMER_NEXT, -(FREQUENCY / HZ));
	timer_write(EVENT_TIMER + TIMER_CSR, TCSR_IE | TCSR_LOAD | TCSR_RUN);
	return 0;
}

static int event_next(unsigned long us, struct clock_event_device *ce)
{
	event_shutdown(ce);
	timer_write(EVENT_TIMER + TIMER_NEXT, -us);
	timer_write(EVENT_TIMER + TIMER_CSR, TCSR_IE | TCSR_LOAD | TCSR_STOP | TCSR_RUN);
	return 0;
}

static struct clock_event_device ssc_event = {
	.name			= "ssc",
	.rating			= 300,
	.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
	.set_state_shutdown	= event_shutdown,
	.set_state_oneshot	= event_shutdown,
	.set_state_periodic	= event_periodic,
	.set_next_event		= event_next,
};

static irqreturn_t timer_interrupt(int irq, void *dev)
{
	struct clock_event_device *ce = dev;
	u32 keep = clockevent_state_periodic(ce) ? TCSR_IE | TCSR_RUN : 0;

	timer_write(EVENT_TIMER + TIMER_CSR, TCSR_ERROR | TCSR_DONE | keep);
	ce->event_handler(ce);
	return IRQ_HANDLED;
}

void __init time_init(void)
{
	unsigned int irq = SCB_TO_IRQ(SCB_SSC_TIMER0);

	sched_clock_register(read_sched_clock, 32, FREQUENCY);
	clocksource_register_hz(&ssc_clocksource, FREQUENCY);

	if (vax_map_irq(irq) ||
	    request_irq(irq, timer_interrupt, IRQF_TIMER, "timer", &ssc_event))
		panic("No timer interrupt");
	timer_write(EVENT_TIMER + TIMER_VECTOR, SCB_SSC_TIMER0);
	ssc_event.cpumask = cpumask_of(0);
	ssc_event.irq = irq;
	clockevents_config_and_register(&ssc_event, FREQUENCY, 50, 0x7fffffff);
}

/*
 * The time of year clock counts hundredths of a second from the beginning of
 * the year, where it has a base that says it was set. It does not know which
 * year that is.
 */
#define TODR_BASE	0x10000000

void read_persistent_clock64(struct timespec64 *ts)
{
	u32 todr = mfpr(PR_TODR);

	ts->tv_sec = 0;
	ts->tv_nsec = 0;
	if (todr < TODR_BASE)
		return;
	todr -= TODR_BASE;
	ts->tv_sec = mktime64(CONFIG_VAX_YEAR, 1, 1, 0, 0, 0) + todr / 100;
	ts->tv_nsec = todr % 100 * 10 * NSEC_PER_MSEC;
}
