// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt)	KBUILD_MODNAME ": " fmt

#include <linux/clk.h>
#include <linux/rtl9607c-flight.h>
#include <linux/export.h>
#include <linux/clockchips.h>
#include <linux/cpu.h>
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/printk.h>
#include <linux/sched_clock.h>
#include "timer-of.h"

#define RTTM_DATA		0x0
#define RTTM_CNT		0x4
#define RTTM_CTRL		0x8
#define RTTM_INT		0xc

#define RTTM_CTRL_ENABLE	BIT(28)
#define RTTM_INT_PENDING	BIT(16)
#define RTTM_INT_ENABLE		BIT(20)

/*
 * The Otto platform provides multiple 28 bit timers/counters with the following
 * operating logic. If enabled the timer counts up. Per timer one can set a
 * maximum counter value as an end marker. If end marker is reached the timer
 * fires an interrupt. If the timer "overflows" by reaching the end marker or
 * by adding 1 to 0x0fffffff the counter is reset to 0. When this happens and
 * the timer is in operating mode COUNTER it stops. In mode TIMER it will
 * continue to count up.
 */
#define RTTM_CTRL_COUNTER	0
#define RTTM_CTRL_TIMER		BIT(24)

#define RTTM_BIT_COUNT		28
#define RTTM_MIN_DELTA		8
#define RTTM_MAX_DELTA		CLOCKSOURCE_MASK(28)
#define RTTM_MAX_DIVISOR	GENMASK(15, 0)

/*
 * Timers are derived from the lexra bus (LXB) clock frequency. This is 175 MHz
 * on RTL930x and 200 MHz on the other platforms. With 3.125 MHz choose a common
 * divisor to have enough range and detail. This provides comparability between
 * the different platforms.
 */
#define RTTM_TICKS_PER_SEC	3125000

struct rttm_cs {
	struct timer_of		to;
	struct clocksource	cs;
};

/* Simple internal register functions */
static inline unsigned int rttm_get_counter(void __iomem *base)
{
	return __raw_readl(base + RTTM_CNT);
}

static inline void rttm_set_period(void __iomem *base, unsigned int period)
{
	__raw_writel(period, base + RTTM_DATA);
}

static inline void rttm_disable_timer(void __iomem *base)
{
	__raw_writel(0, base + RTTM_CTRL);
}

static inline void rttm_enable_timer(void __iomem *base, u32 mode, u32 divisor)
{
	__raw_writel(RTTM_CTRL_ENABLE | mode | divisor, base + RTTM_CTRL);
}

static inline void rttm_ack_irq(void __iomem *base)
{
	__raw_writel(__raw_readl(base + RTTM_INT) | RTTM_INT_PENDING, base + RTTM_INT);
}

static inline void rttm_enable_irq(void __iomem *base)
{
	__raw_writel(RTTM_INT_ENABLE, base + RTTM_INT);
}

static inline void rttm_disable_irq(void __iomem *base)
{
	__raw_writel(0, base + RTTM_INT);
}

/* Aggregated control functions for kernel clock framework */
#define RTTM_DEBUG(base)			\
	pr_debug("------------- %d %p\n",	\
		 smp_processor_id(), base)

static irqreturn_t rttm_timer_interrupt(int irq, void *dev_id)
{
	struct clock_event_device *clkevt = dev_id;
	struct timer_of *to = to_timer_of(clkevt);

#ifdef RTL_FLIGHT_ENABLED
	struct rtl_tick_sample *tick = &rtl_ticks[raw_smp_processor_id()];
	void (*handler)(struct clock_event_device *);
#endif

	rttm_ack_irq(to->of_base.base);
	RTTM_DEBUG(to->of_base.base);
#ifdef RTL_FLIGHT_ENABLED
	handler = READ_ONCE(clkevt->event_handler);
	WRITE_ONCE(tick->irq_jiffies, (u32)jiffies);
	WRITE_ONCE(tick->enter, tick->enter + 1);
	if (unlikely(!handler)) {
		WRITE_ONCE(tick->null_handler, tick->null_handler + 1);
		pr_emerg_once("rtl-diag event=null-handler cpu=%u irq=%d\n",
			      raw_smp_processor_id(), irq);
		return IRQ_HANDLED;
	}
	handler(clkevt);
	WRITE_ONCE(tick->leave, tick->leave + 1);
#else
	clkevt->event_handler(clkevt);
#endif

	return IRQ_HANDLED;
}

static void rttm_bounce_timer(void __iomem *base, u32 mode)
{
	/*
	 * When a running timer has less than ~5us left, a stop/start sequence
	 * might fail. While the details are unknown the most evident effect is
	 * that the subsequent interrupt will not be fired.
	 *
	 * As a workaround issue an intermediate restart with a very slow
	 * frequency of ~3kHz keeping the target counter (>=8). So the follow
	 * up restart will always be issued outside the critical window.
	 */

	rttm_disable_timer(base);
	rttm_enable_timer(base, mode, RTTM_MAX_DIVISOR);
}

static void rttm_stop_timer(void __iomem *base)
{
	rttm_disable_timer(base);
	rttm_ack_irq(base);
}

static void rttm_start_timer(struct timer_of *to, u32 mode)
{
	rttm_enable_timer(to->of_base.base, mode, to->of_clk.rate / RTTM_TICKS_PER_SEC);
}

static int rttm_next_event(unsigned long delta, struct clock_event_device *clkevt)
{
	struct timer_of *to = to_timer_of(clkevt);

	RTTM_DEBUG(to->of_base.base);
	rttm_bounce_timer(to->of_base.base, RTTM_CTRL_COUNTER);
	rttm_disable_timer(to->of_base.base);
	rttm_set_period(to->of_base.base, delta);
	rttm_start_timer(to, RTTM_CTRL_COUNTER);
#ifdef RTL_FLIGHT_ENABLED
	{
		struct rtl_tick_sample *tick = &rtl_ticks[raw_smp_processor_id()];

		WRITE_ONCE(tick->delta, (u32)delta);
		WRITE_ONCE(tick->armed_jiffies, (u32)jiffies);
		WRITE_ONCE(tick->arm, tick->arm + 1);
	}
#endif

	return 0;
}

static int rttm_state_oneshot(struct clock_event_device *clkevt)
{
	struct timer_of *to = to_timer_of(clkevt);

	RTTM_DEBUG(to->of_base.base);
	rttm_bounce_timer(to->of_base.base, RTTM_CTRL_COUNTER);
	rttm_disable_timer(to->of_base.base);
	rttm_set_period(to->of_base.base, RTTM_TICKS_PER_SEC / HZ);
	rttm_start_timer(to, RTTM_CTRL_COUNTER);

	return 0;
}

static int rttm_state_periodic(struct clock_event_device *clkevt)
{
	struct timer_of *to = to_timer_of(clkevt);

	RTTM_DEBUG(to->of_base.base);
	rttm_bounce_timer(to->of_base.base, RTTM_CTRL_TIMER);
	rttm_disable_timer(to->of_base.base);
	rttm_set_period(to->of_base.base, RTTM_TICKS_PER_SEC / HZ);
	rttm_start_timer(to, RTTM_CTRL_TIMER);

	return 0;
}

static int rttm_state_shutdown(struct clock_event_device *clkevt)
{
	struct timer_of *to = to_timer_of(clkevt);

	RTTM_DEBUG(to->of_base.base);
	rttm_stop_timer(to->of_base.base);

	return 0;
}

static void rttm_setup_timer(void __iomem *base)
{
	RTTM_DEBUG(base);
	rttm_stop_timer(base);
	rttm_set_period(base, 0);
}

static u64 rttm_read_clocksource(struct clocksource *cs)
{
	struct rttm_cs *rcs = container_of(cs, struct rttm_cs, cs);

	return rttm_get_counter(rcs->to.of_base.base);
}

/* Module initialization part. */
static DEFINE_PER_CPU(struct timer_of, rttm_to) = {
	.flags				= TIMER_OF_BASE | TIMER_OF_CLOCK | TIMER_OF_IRQ,
	.of_irq = {
		.flags			= IRQF_PERCPU | IRQF_TIMER | IRQF_NO_AUTOEN,
		.handler		= rttm_timer_interrupt,
	},
	.clkevt = {
		.rating			= 400,
		.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
		.set_state_periodic	= rttm_state_periodic,
		.set_state_shutdown	= rttm_state_shutdown,
		.set_state_oneshot	= rttm_state_oneshot,
		.set_next_event		= rttm_next_event
	},
};

static int rttm_enable_clocksource(struct clocksource *cs)
{
	struct rttm_cs *rcs = container_of(cs, struct rttm_cs, cs);

	rttm_disable_irq(rcs->to.of_base.base);
	rttm_setup_timer(rcs->to.of_base.base);
	rttm_enable_timer(rcs->to.of_base.base, RTTM_CTRL_TIMER,
			  rcs->to.of_clk.rate / RTTM_TICKS_PER_SEC);

	return 0;
}

static bool otto_timing_ready;
/* Platform clock-provider admission hook; not a timer reprogramming API. */
bool rtl9607c_lx_timing_ready(void);
bool rtl9607c_lx_timing_ready(void)
{
	return READ_ONCE(otto_timing_ready);
}
EXPORT_SYMBOL_GPL(rtl9607c_lx_timing_ready);

static struct rttm_cs rttm_cs = {
	.to = {
		.flags	= TIMER_OF_BASE | TIMER_OF_CLOCK,
	},
	.cs = {
		.name	= "realtek_otto_timer",
		.rating	= 400,
		.mask	= CLOCKSOURCE_MASK(RTTM_BIT_COUNT),
		.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
		.read	= rttm_read_clocksource,
	}
};

static u64 notrace rttm_read_clock(void)
{
	return rttm_get_counter(rttm_cs.to.of_base.base);
}

static int rttm_cpu_starting(unsigned int cpu)
{
	struct timer_of *to = per_cpu_ptr(&rttm_to, cpu);

	RTTM_DEBUG(to->of_base.base);
	to->clkevt.cpumask = cpumask_of(cpu);
	if (irq_force_affinity(to->of_irq.irq, to->clkevt.cpumask))
		return -EINVAL;
	clockevents_config_and_register(&to->clkevt, RTTM_TICKS_PER_SEC,
					RTTM_MIN_DELTA, RTTM_MAX_DELTA);
	/* No inherited interrupt may run before the clockevent is bound. */
	enable_irq(to->of_irq.irq);
	rttm_enable_irq(to->of_base.base);

	return 0;
}

static int rttm_cpu_dying(unsigned int cpu)
{
	struct timer_of *to = per_cpu_ptr(&rttm_to, cpu);

	disable_irq_nosync(to->of_irq.irq);
	rttm_disable_irq(to->of_base.base);
	rttm_stop_timer(to->of_base.base);
	return 0;
}

static int __init rttm_probe(struct device_node *np)
{
	unsigned int cpu, cpu_rollback;
	int ret;
	struct timer_of *to;
	unsigned int clkidx = num_possible_cpus();
	bool source_mapped = false;

	/* Use the first n timers as per CPU clock event generators */
	for_each_possible_cpu(cpu) {
		to = per_cpu_ptr(&rttm_to, cpu);
		to->of_irq.index = to->of_base.index = cpu;
		ret = timer_of_init(np, to);
		if (ret) {
			pr_err("setup of timer %d failed\n", cpu);
			goto rollback;
		}
		rttm_disable_irq(to->of_base.base);
		rttm_setup_timer(to->of_base.base);
	}

	/* Activate the n'th + 1 timer as a stable CPU clocksource. */
	to = &rttm_cs.to;
	to->of_base.index = clkidx;
	ret = timer_of_init(np, to);
	if (ret)
		goto rollback;
	source_mapped = true;
	if (!to->of_clk.rate || to->of_clk.rate % RTTM_TICKS_PER_SEC) {
		ret = -EINVAL;
		goto rollback;
	}
	if (rttm_cs.to.of_base.base && rttm_cs.to.of_clk.rate) {
		u32 before;
		unsigned int attempt;

		rttm_enable_clocksource(&rttm_cs.cs);
		before = rttm_get_counter(to->of_base.base);
		/* Bounded progress check, independent of a CPU-derived delay. */
		for (attempt = 0; attempt < 100000; attempt++)
			if (rttm_get_counter(to->of_base.base) != before)
				break;
		if (attempt == 100000) {
			ret = -ENODEV;
			goto rollback;
		}
		ret = clocksource_register_hz(&rttm_cs.cs, RTTM_TICKS_PER_SEC);
		if (ret)
			goto rollback;
		sched_clock_register(rttm_read_clock, RTTM_BIT_COUNT, RTTM_TICKS_PER_SEC);
	} else {
		pr_err("setup of timer %d as clocksource failed\n", clkidx);
		goto rollback;
	}

	ret = cpuhp_setup_state(CPUHP_AP_REALTEK_TIMER_STARTING,
				"timer/realtek:online",
				rttm_cpu_starting, rttm_cpu_dying);
	if (ret >= 0)
		WRITE_ONCE(otto_timing_ready, true);
	if (ret < 0)
		pr_err("LX clockevents unavailable; CPU rate changes disabled\n");
	return ret < 0 ? ret : 0;
rollback:
	if (source_mapped) {
		rttm_stop_timer(rttm_cs.to.of_base.base);
		timer_of_cleanup(&rttm_cs.to);
	}
	pr_err("timer registration failed\n");
	for_each_possible_cpu(cpu_rollback) {
		if (cpu_rollback == cpu)
			break;
		to = per_cpu_ptr(&rttm_to, cpu_rollback);
		timer_of_cleanup(to);
	}

	return ret ? ret : -EINVAL;
}

TIMER_OF_DECLARE(otto_timer, "realtek,otto-timer", rttm_probe);
