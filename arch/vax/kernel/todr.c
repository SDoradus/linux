// SPDX-License-Identifier: GPL-2.0
/*
 * The time of year clock counts hundredths of a second from the beginning of
 * the year, where it has a base that says it was set. It does not know which
 * year that is.
 *
 * So the last day that was seen is kept in battery-backed memory, in the one
 * longword that the boot ROM leaves alone. If the clock says that it is earlier,
 * a new year has begun. The clock may also run on after the end of its year.
 */
#include <linux/init.h>
#include <linux/platform_device.h>
#include <linux/rtc.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <asm/ka655.h>
#include <asm/time.h>
#include <asm/vaxregs.h>

#define TODR_BASE	0x10000000
#define DAY		(24 * 60 * 60)
#define TODR_PER_DAY	(100u * DAY)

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

static int read_todr(struct timespec64 *ts)
{
	u32 day = __raw_readl(ssc + SSC_RAM_USER);
	u32 todr = mfpr(PR_TODR);
	time64_t last;

	if (todr < TODR_BASE)
		return -EINVAL;
	todr -= TODR_BASE;
	if ((day & ~DAY_MASK) == DAY_VALID)
		last = (time64_t)(day & DAY_MASK) * DAY;
	else
		last = mktime64(CONFIG_VAX_YEAR, 1, 1, 0, 0, 0);

	ts->tv_sec = begin_of_year(last) + todr / 100;
	ts->tv_nsec = todr % 100 * 10 * NSEC_PER_MSEC;
	if (ts->tv_sec < last)
		ts->tv_sec += begin_of_year(begin_of_year(last) + 366 * DAY) -
			      begin_of_year(last);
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

	if (!read_todr(&ts))
		write_day(ts.tv_sec);
}

void read_persistent_clock64(struct timespec64 *ts)
{
	*ts = (struct timespec64) { };
	if (read_todr(ts))
		return;
	if (mfpr(PR_TODR) - TODR_BASE >= 365 * TODR_PER_DAY)
		write_todr(ts);
	else
		write_day(ts->tv_sec);
}

static int todr_read_time(struct device *dev, struct rtc_time *tm)
{
	struct timespec64 ts;
	int error = read_todr(&ts);

	if (!error)
		rtc_time64_to_tm(ts.tv_sec, tm);
	return error;
}

static int todr_set_time(struct device *dev, struct rtc_time *tm)
{
	struct timespec64 ts = { .tv_sec = rtc_tm_to_time64(tm) };

	write_todr(&ts);
	return 0;
}

static const struct rtc_class_ops todr_ops = {
	.read_time	= todr_read_time,
	.set_time	= todr_set_time,
};

static int __init todr_init(void)
{
	struct platform_device *device;

	device = platform_device_register_data(NULL, "rtc-generic", -1, &todr_ops,
					       sizeof(todr_ops));
	return PTR_ERR_OR_ZERO(device);
}
device_initcall(todr_init);
