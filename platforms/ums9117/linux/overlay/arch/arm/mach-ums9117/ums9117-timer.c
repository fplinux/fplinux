// SPDX-License-Identifier: GPL-2.0-only
/* Clocksource for the always-running 1 ms UMS9117 AP system counter. */
#include <linux/clocksource.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/sched_clock.h>

#define UMS9117_TIMER_SYSCNT_CURRENT 0x0c
#define UMS9117_TIMER_SYSCNT_HZ 1000

static void __iomem *ums9117_syscnt_base;

static u64 notrace ums9117_sched_clock_read(void)
{
	return readl_relaxed(ums9117_syscnt_base +
			     UMS9117_TIMER_SYSCNT_CURRENT);
}

static u64 ums9117_syscnt_clocksource_read(struct clocksource *source)
{
	return ums9117_sched_clock_read();
}

static struct clocksource ums9117_syscnt_clocksource = {
	.name = "ums9117_syscnt",
	.rating = 300,
	.read = ums9117_syscnt_clocksource_read,
	.mask = CLOCKSOURCE_MASK(32),
	.flags = CLOCK_SOURCE_IS_CONTINUOUS | CLOCK_SOURCE_SUSPEND_NONSTOP,
};

static int __init ums9117_syscnt_init(struct device_node *node)
{
	void __iomem *base;
	int ret;

	base = of_iomap(node, 0);
	if (!base)
		return -ENXIO;

	ums9117_syscnt_base = base;
	ret = clocksource_register_hz(&ums9117_syscnt_clocksource,
				      UMS9117_TIMER_SYSCNT_HZ);
	if (ret) {
		iounmap(base);
		ums9117_syscnt_base = NULL;
	} else {
		sched_clock_register(ums9117_sched_clock_read, 32,
				     UMS9117_TIMER_SYSCNT_HZ);
	}

	return ret;
}

TIMER_OF_DECLARE(ums9117_syscnt, "sprd,ums9117-syscounter",
		 ums9117_syscnt_init);
