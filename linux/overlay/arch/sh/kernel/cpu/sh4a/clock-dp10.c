// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10 clocks. The CPG is never written: the clock tree is left as the
 * firmware set it. Only a fixed "cpu_clk" is registered, because arch/sh derives
 * loops_per_jiffy (udelay/mdelay) from it.
 *
 * The CPU frequency is not decoded yet, so 100 MHz is only a placeholder. The SoC family goes
 * up to 533 MHz (docs/spec/soc-identification.md). If this machine runs faster than 100 MHz,
 * loops_per_jiffy is too small and udelay() returns early, so a delay is not guaranteed to
 * be long enough.
 */
#include <linux/init.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <asm/clock.h>

#ifdef CONFIG_SH_DP6
/* FRQCR is 0x0f111113 on the DP6: CPU (I clock) 24.189 MHz, peripheral clock 12.094 MHz */
#define DP10_CPU_CLK_HZ_PLACEHOLDER	24189000UL
#else
#define DP10_CPU_CLK_HZ_PLACEHOLDER	100000000UL
#endif

static struct clk dp10_cpu_clk = {
	.rate = DP10_CPU_CLK_HZ_PLACEHOLDER,
};

static struct clk_lookup lookups[] = {
	CLKDEV_CON_ID("cpu_clk", &dp10_cpu_clk),
};

int __init arch_clk_init(void)
{
	int ret = clk_register(&dp10_cpu_clk);

	if (ret)
		return ret;
	clkdev_add_table(lookups, ARRAY_SIZE(lookups));
	return 0;
}
