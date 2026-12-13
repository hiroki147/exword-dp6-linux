// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10/DP6 clocks.
 *
 * The firmware programs the CPG and Linux normally leaves it alone. The SDK documents the
 * register layout in libdataplus/src/cpu/sh4a/cpg.s:
 *
 *   FRQCRA (0xa4150000)
 *     31      kick: write 1 to apply the new fields
 *     29..24  PLL multiplier = (field + 1) * 2
 *     23..20  I clock (CPU) divisor
 *     15..12  SH clock divisor
 *     11..8   B clock (bus) divisor
 *      3..0   P clock (peripheral) divisor
 *
 * The divisor field uses the same encoding as the mainline SH7724 clock driver.
 *
 * The old code registered a fixed 24.189 MHz "cpu_clk" because the CPG was never decoded.
 * That value only fed loops_per_jiffy, so if it was wrong every udelay()/mdelay() was wrong
 * too. CONFIG_GENERIC_CALIBRATE_DELAY now measures the delay loop against the DP6 timer, and
 * this file prints the raw CPG registers so the real setting can be seen.
 *
 * dp6_iclk=<divisor> changes only the CPU divider before the delay loop is calibrated. The
 * bus and peripheral dividers are left alone, so SDRAM, SD and I2C timings do not change.
 * Example: dp6_iclk=2 (the firmware uses 3). A bad value cannot persist: FRQCRA is reset by
 * the next power cycle.
 */
#include <linux/bits.h>
#include <linux/init.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <asm/clock.h>
#include <asm/processor.h>

#ifdef CONFIG_SH_DP6
#define DP10_CPU_CLK_HZ_PLACEHOLDER	24189000UL
#else
#define DP10_CPU_CLK_HZ_PLACEHOLDER	100000000UL
#endif

#define FRQCRA		0xa4150000
#define FRQCRB		0xa4150004
#define PLLCR		0xa4150024
#define LSTATS		0xa4150060

#define FRQCR_KICK	BIT(31)
#define PLLCR_PLLEN	BIT(14)
#define LSTATS_BUSY	BIT(0)

/* Indexed by the 4 bit divisor field. 0 means reserved. */
static const unsigned int dp10_div4_table[16] = {
	2, 3, 4, 6, 8, 12, 16, 0, 24, 32, 36, 48, 0, 72, 0, 0,
};

static unsigned int dp6_iclk_div __initdata;

static int __init dp6_iclk_setup(char *str)
{
	unsigned int div;

	if (!kstrtouint(str, 0, &div) && div)
		dp6_iclk_div = div;
	return 1;
}
early_param("dp6_iclk", dp6_iclk_setup);

static struct clk dp10_cpu_clk = {
	.rate = DP10_CPU_CLK_HZ_PLACEHOLDER,
};

static struct clk_lookup lookups[] = {
	CLKDEV_CON_ID("cpu_clk", &dp10_cpu_clk),
};

static const char *dp10_div_name(unsigned int code)
{
	static const char * const names[16] = {
		"1/2", "1/3", "1/4", "1/6", "1/8", "1/12", "1/16", "reserved",
		"1/24", "1/32", "1/36", "1/48", "reserved", "1/72", "reserved",
		"reserved",
	};
	return names[code & 0xf];
}

static int __init dp10_find_div_code(unsigned int div)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(dp10_div4_table); i++)
		if (dp10_div4_table[i] == div)
			return i;
	return -EINVAL;
}

int __init arch_clk_init(void)
{
	void __iomem *base = (void __iomem *)FRQCRA;
	u32 frqcra, frqcrb, pllcr, lstats;
	unsigned int icode, bcode, pcode, scode, pll_mult;
	bool pll_en;
	int ret;

	frqcra = __raw_readl(base);
	frqcrb = __raw_readl((void __iomem *)FRQCRB);
	pllcr = __raw_readl((void __iomem *)PLLCR);
	lstats = __raw_readl((void __iomem *)LSTATS);

	icode = (frqcra >> 20) & 0xf;
	scode = (frqcra >> 12) & 0xf;
	bcode = (frqcra >> 8) & 0xf;
	pcode = frqcra & 0xf;
	pll_en = pllcr & PLLCR_PLLEN;
	pll_mult = pll_en ? (((frqcra >> 24) & 0x3f) + 1) * 2 : 1;

	pr_info("dp6cpg: FRQCRA=%08x FRQCRB=%08x PLLCR=%08x LSTATS=%08x\n",
		frqcra, frqcrb, pllcr, lstats);
	pr_info("dp6cpg: PLL %s x%u, I %s, SH %s, B %s, P %s\n",
		pll_en ? "on" : "bypass", pll_mult,
		dp10_div_name(icode), dp10_div_name(scode),
		dp10_div_name(bcode), dp10_div_name(pcode));

	if (dp6_iclk_div) {
		int code = dp10_find_div_code(dp6_iclk_div);
		unsigned int old_div = dp10_div4_table[icode] ?: 1;
		unsigned int n = 100000;

		if (code < 0) {
			pr_warn("dp6cpg: unsupported dp6_iclk=%u\n", dp6_iclk_div);
		} else if (code != icode) {
			u32 value = (frqcra & ~(0xf << 20)) | (code << 20);

			__raw_writel(value & ~FRQCR_KICK, base);
			mb();
			__raw_writel(value | FRQCR_KICK, base);
			mb();
			while ((__raw_readl((void __iomem *)LSTATS) & LSTATS_BUSY) && --n)
				cpu_relax();
			if (!n)
				pr_warn("dp6cpg: CPG kick timed out\n");

			/* Keep the placeholder proportional; generic calibration measures the rest. */
			dp10_cpu_clk.rate = dp10_cpu_clk.rate * old_div / dp6_iclk_div;
			pr_info("dp6cpg: I clock %s -> 1/%u\n",
				dp10_div_name(icode), dp6_iclk_div);
		}
	}

	ret = clk_register(&dp10_cpu_clk);
	if (ret)
		return ret;
	clkdev_add_table(lookups, ARRAY_SIZE(lookups));
	return 0;
}
