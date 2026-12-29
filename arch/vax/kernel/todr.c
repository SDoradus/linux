// SPDX-License-Identifier: GPL-2.0
/*
 * The time of year clock counts hundredths of a second from the beginning of
 * the year, where it has a base that says it was set. It does not know which
 * year that is.
 *
 * So the last day that was seen is kept in battery-backed memory, in the one
 * longword that the boot ROM leaves alone. The clock counts from the beginning
 * of the year of that day, also after the end of the year; remember_day() sets
 * both to the new one. A clock that is earlier than the day kept was set by
 * somebody else, who began with a new year.
 */
#include <linux/init.h>
#include <linux/irqflags.h>
#include <linux/platform_device.h>
#include <linux/rtc.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <asm/ka655.h>
#include <asm/time.h>
#include <asm/vaxregs.h>

#define TODR_BASE	0x10000000
#define DAY		(24 * 60 * 60)

#define DAY_VALID	0x4c580000	/* above the number of the day since 1970 */
#define DAY_MASK	0x0000ffff

static time64_t begin_of_year(time64_t t)
{
	struct tm tm;

	time64_to_tm(t, 0, &tm);
	return mktime64(tm.tm_year + 1900, 1, 1, 0, 0, 0);
}

static void write_day(time64_t t)
{
	__raw_writel(DAY_VALID | div_u64(t, DAY), ssc + SSC_RAM_USER);
}

/* Get the time, and the last day seen. */
static int read_todr(struct timespec64 *ts, time64_t *last)
{
	u32 day = __raw_readl(ssc + SSC_RAM_USER);
	u32 todr = mfpr(PR_TODR);
	time64_t year;

	if (todr < TODR_BASE)
		return -EINVAL;
	todr -= TODR_BASE;
	if ((day & ~DAY_MASK) == DAY_VALID)
		*last = (time64_t)(day & DAY_MASK) * DAY;
	else
		*last = mktime64(CONFIG_VAX_YEAR, 1, 1, 0, 0, 0);

	year = begin_of_year(*last);
	if (year + todr / 100 < *last)
		year = begin_of_year(year + 366 * DAY);
	ts->tv_sec = year + todr / 100;
	ts->tv_nsec = todr % 100 * 10 * NSEC_PER_MSEC;
	return 0;
}

static void write_todr(const struct timespec64 *ts)
{
	u32 seconds = ts->tv_sec - begin_of_year(ts->tv_sec);

	mtpr(TODR_BASE + seconds * 100 + ts->tv_nsec / (10 * NSEC_PER_MSEC), PR_TODR);
	write_day(ts->tv_sec);
}

void remember_day(void)
{
	struct timespec64 ts;
	unsigned long flags;
	time64_t last;

	local_irq_save(flags);
	if (!read_todr(&ts, &last)) {
		if (begin_of_year(ts.tv_sec) != begin_of_year(last))
			write_todr(&ts);
		else
			write_day(ts.tv_sec);
	}
	local_irq_restore(flags);
}

void read_persistent_clock64(struct timespec64 *ts)
{
	time64_t last;

	*ts = (struct timespec64) { };
	if (!read_todr(ts, &last))
		remember_day();
}

/*
 * The clock overflows after 466 days, and a power failure leaves no time to
 * remember the day.
 */
static void each_day(struct work_struct *work)
{
	remember_day();
	schedule_delayed_work(to_delayed_work(work), DAY * HZ);
}

static DECLARE_DEFERRABLE_WORK(day_work, each_day);

static int todr_read_time(struct device *dev, struct rtc_time *tm)
{
	struct timespec64 ts;
	time64_t last;
	int error = read_todr(&ts, &last);

	if (!error)
		rtc_time64_to_tm(ts.tv_sec, tm);
	return error;
}

static int todr_set_time(struct device *dev, struct rtc_time *tm)
{
	struct timespec64 ts = { .tv_sec = rtc_tm_to_time64(tm) };
	unsigned long flags;

	if (div_u64(ts.tv_sec, DAY) > DAY_MASK)		/* after 2149 */
		return -ERANGE;
	local_irq_save(flags);
	write_todr(&ts);
	local_irq_restore(flags);
	return 0;
}

static const struct rtc_class_ops todr_ops = {
	.read_time	= todr_read_time,
	.set_time	= todr_set_time,
};

static int __init todr_init(void)
{
	struct platform_device *device;

	schedule_delayed_work(&day_work, DAY * HZ);
	device = platform_device_register_data(NULL, "rtc-generic", -1, &todr_ops,
					       sizeof(todr_ops));
	return PTR_ERR_OR_ZERO(device);
}
device_initcall(todr_init);
