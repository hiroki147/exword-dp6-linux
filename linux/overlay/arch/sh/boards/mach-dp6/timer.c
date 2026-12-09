// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 timers: clockevent on channel 0, clocksource and sched_clock on
 * channel 5 (see dp6.h for the registers). The counters run on a 32768 Hz clock that is
 * asynchronous to the CPU, so channel 5 is read until two reads agree, and the UNF flag
 * needs a few timer clocks to clear: the interrupt handler waits for it, or the same
 * interrupt would be taken about 19 times per period.
 */
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/sched_clock.h>
#include <linux/sh_intc.h>
#include "dp6.h"

#define CE_CH	0
#define CS_CH	5

static bool ce_oneshot;

static void tmr_stop(unsigned int ch)
{
	__raw_writeb(0, dp6_tmr_reg(ch, DP6_TMR_CTRL));
}

static void tmr_start(unsigned int ch, u32 reload, u32 count, u8 intctl)
{
	tmr_stop(ch);
	__raw_writeb(intctl, dp6_tmr_reg(ch, DP6_TMR_INT));
	__raw_writel(reload, dp6_tmr_reg(ch, DP6_TMR_TCOR));
	__raw_writel(count, dp6_tmr_reg(ch, DP6_TMR_TCNT));
	__raw_writeb(DP6_TMR_CTRL_START, dp6_tmr_reg(ch, DP6_TMR_CTRL));
}

static int ce_shutdown(struct clock_event_device *ced)
{
	tmr_stop(CE_CH);
	__raw_writeb(0, dp6_tmr_reg(CE_CH, DP6_TMR_INT));
	return 0;
}

static int ce_periodic(struct clock_event_device *ced)
{
	u32 n = DIV_ROUND_CLOSEST(DP6_TMR_HZ, HZ);

	ce_oneshot = false;
	tmr_start(CE_CH, n - 1, n - 1, DP6_TMR_INT_UNIE);
	return 0;
}

static int ce_set_oneshot(struct clock_event_device *ced)
{
	ce_oneshot = true;
	tmr_stop(CE_CH);
	__raw_writeb(DP6_TMR_INT_UNIE, dp6_tmr_reg(CE_CH, DP6_TMR_INT));
	return 0;
}

static int ce_next_event(unsigned long delta, struct clock_event_device *ced)
{
	tmr_start(CE_CH, delta, delta, DP6_TMR_INT_UNIE);
	return 0;
}

static struct clock_event_device dp6_ced = {
	.name			= "dp6-tmr0",
	.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
	.rating			= 200,
	.set_state_shutdown	= ce_shutdown,
	.set_state_periodic	= ce_periodic,
	.set_state_oneshot	= ce_set_oneshot,
	.set_next_event		= ce_next_event,
};

static irqreturn_t ce_interrupt(int irq, void *dev_id)
{
	void __iomem *intr = dp6_tmr_reg(CE_CH, DP6_TMR_INT);
	unsigned int n = 100000;

	/* writing UNIE alone clears UNF and keeps the interrupt enabled */
	__raw_writeb(DP6_TMR_INT_UNIE, intr);
	/* UNF drops only after a few 32768 Hz clocks: wait, or the interrupt is taken again */
	while ((__raw_readb(intr) & DP6_TMR_INT_UNF) && --n)
		cpu_relax();
	if (ce_oneshot)
		tmr_stop(CE_CH);
	dp6_ced.event_handler(&dp6_ced);
	return IRQ_HANDLED;
}

static u32 cs_read32(void)
{
	void __iomem *p = dp6_tmr_reg(CS_CH, DP6_TMR_TCNT);
	u32 a, b;

	do {
		a = __raw_readl(p);
		b = __raw_readl(p);
	} while (a != b);
	return ~a;	/* down counter */
}

static u64 cs_read(struct clocksource *cs)
{
	return cs_read32();
}

static struct clocksource dp6_cs = {
	.name	= "dp6-tmr5",
	.rating	= 200,
	.read	= cs_read,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

static u64 notrace sched_read(void)
{
	return cs_read32();
}

void __init dp6_timer_init(void)
{
	int ret;

	tmr_start(CS_CH, U32_MAX, U32_MAX, 0x00);
	clocksource_register_hz(&dp6_cs, DP6_TMR_HZ);
	sched_clock_register(sched_read, 32, DP6_TMR_HZ);

	dp6_ced.cpumask = cpumask_of(0);
	dp6_ced.irq = evt2irq(DP6_INTEVT_TMR0);
	ret = request_irq(dp6_ced.irq, ce_interrupt, IRQF_TIMER, "dp6-tmr0", &dp6_ced);
	if (ret) {
		pr_err("dp6-timer: request_irq failed (%d)\n", ret);
		return;
	}
	clockevents_config_and_register(&dp6_ced, DP6_TMR_HZ, 2, U32_MAX);
}
