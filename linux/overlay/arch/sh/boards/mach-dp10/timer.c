// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10 timers: clockevent on channel 0, clocksource and sched_clock on
 * channel 5 (see dp10.h for the registers). The channel 5 counter is thought to be in an
 * asynchronous clock domain (a reading, not verified: docs/linux/linux-hw-notes.md),
 * so it is read until two reads agree.
 */
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/sched_clock.h>
#include <linux/sh_intc.h>
#include "dp10.h"

#define CE_CH	0
#define CS_CH	5

static bool ce_oneshot;

static void tmr_stop(unsigned int ch)
{
	__raw_writeb(0, dp10_tmr_reg(ch, DP10_TMR_CTRL));
}

static void tmr_start(unsigned int ch, u32 reload, u32 count, u8 intctl)
{
	tmr_stop(ch);
	__raw_writeb(intctl, dp10_tmr_reg(ch, DP10_TMR_INT));
	__raw_writel(reload, dp10_tmr_reg(ch, DP10_TMR_TCOR));
	__raw_writel(count, dp10_tmr_reg(ch, DP10_TMR_TCNT));
	__raw_writeb(DP10_TMR_CTRL_START, dp10_tmr_reg(ch, DP10_TMR_CTRL));
}

static int ce_shutdown(struct clock_event_device *ced)
{
	tmr_stop(CE_CH);
	__raw_writeb(0, dp10_tmr_reg(CE_CH, DP10_TMR_INT));
	return 0;
}

static int ce_periodic(struct clock_event_device *ced)
{
	u32 n = DIV_ROUND_CLOSEST(DP10_TMR_HZ_ASSUMED, HZ);

	ce_oneshot = false;
	tmr_start(CE_CH, n - 1, n - 1, DP10_TMR_INT_UNIE);
	return 0;
}

static int ce_set_oneshot(struct clock_event_device *ced)
{
	ce_oneshot = true;
	tmr_stop(CE_CH);
	__raw_writeb(DP10_TMR_INT_UNIE, dp10_tmr_reg(CE_CH, DP10_TMR_INT));
	return 0;
}

static int ce_next_event(unsigned long delta, struct clock_event_device *ced)
{
	tmr_start(CE_CH, delta, delta, DP10_TMR_INT_UNIE);
	return 0;
}

static struct clock_event_device dp10_ced = {
	.name			= "dp10-tmr0",
	.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
	.rating			= 200,
	.set_state_shutdown	= ce_shutdown,
	.set_state_periodic	= ce_periodic,
	.set_state_oneshot	= ce_set_oneshot,
	.set_next_event		= ce_next_event,
};

static irqreturn_t ce_interrupt(int irq, void *dev_id)
{
	/* writing UNIE alone clears UNF and keeps the interrupt enabled */
	__raw_writeb(DP10_TMR_INT_UNIE, dp10_tmr_reg(CE_CH, DP10_TMR_INT));
	if (ce_oneshot)
		tmr_stop(CE_CH);
	dp10_ced.event_handler(&dp10_ced);
	return IRQ_HANDLED;
}

static u32 cs_read32(void)
{
	void __iomem *p = dp10_tmr_reg(CS_CH, DP10_TMR_TCNT);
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

static struct clocksource dp10_cs = {
	.name	= "dp10-tmr5",
	.rating	= 200,
	.read	= cs_read,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

static u64 notrace sched_read(void)
{
	return cs_read32();
}

void __init dp10_timer_init(void)
{
	int ret;

	tmr_start(CS_CH, U32_MAX, U32_MAX, 0x00);
	clocksource_register_hz(&dp10_cs, DP10_TMR_HZ_ASSUMED);
	sched_clock_register(sched_read, 32, DP10_TMR_HZ_ASSUMED);

	dp10_ced.cpumask = cpumask_of(0);
	dp10_ced.irq = evt2irq(DP10_INTEVT_TMR0);
	ret = request_irq(dp10_ced.irq, ce_interrupt, IRQF_TIMER, "dp10-tmr0", &dp10_ced);
	if (ret) {
		pr_err("dp10-timer: request_irq failed (%d)\n", ret);
		return;
	}
	clockevents_config_and_register(&dp10_ced, DP10_TMR_HZ_ASSUMED, 2, U32_MAX);
}
