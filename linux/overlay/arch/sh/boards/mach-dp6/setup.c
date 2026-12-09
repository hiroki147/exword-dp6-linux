// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/memblock.h>
#include <asm/machvec.h>
#include "dp6.h"

static void __init dp6_setup(char **cmdline_p)
{
	dp6_early_console_init();
	pr_info("CASIO EX-word DP6 board support (boot protocol v1)\n");
}

static void __init dp6_mem_reserve(void)
{
	memblock_reserve(DP6_VRAM_PHYS, DP6_VRAM_RESERVE);
}

static int __init dp6_clk_init(void)
{
	dp6_timer_init();
	return 0;
}

static struct sh_machine_vector mv_dp6 __initmv = {
	.mv_name	= "CASIO DP6",
	.mv_setup	= dp6_setup,
	.mv_mem_reserve	= dp6_mem_reserve,
	.mv_clk_init	= dp6_clk_init,
};
