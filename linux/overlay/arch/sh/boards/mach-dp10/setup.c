// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/memblock.h>
#include <asm/machvec.h>
#include "dp10.h"

static void __init dp10_setup(char **cmdline_p)
{
	dp10_early_console_init();
	pr_info("CASIO EX-word DP10 board support (boot protocol v1)\n");
}

static void __init dp10_mem_reserve(void)
{
	memblock_reserve(DP10_VRAM_PHYS, DP10_VRAM_RESERVE);
}

static int __init dp10_clk_init(void)
{
	dp10_timer_init();
	return 0;
}

static struct sh_machine_vector mv_dp10 __initmv = {
	.mv_name	= "CASIO DP10",
	.mv_setup	= dp10_setup,
	.mv_mem_reserve	= dp10_mem_reserve,
	.mv_clk_init	= dp10_clk_init,
};
