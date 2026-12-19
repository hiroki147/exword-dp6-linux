// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6: USB device port (SH7724 USB0, r8a66597 compatible).
 *
 * Register sequence taken from the firmware ROM (file offsets):
 *   enable : 0x6ee8-0x6f50    disable: 0x70c2-0x70f6, 0x71a6-0x71e8
 *   INTC   : 0x7178-0x719c (USB0 = IMR9 bit1, priority IPRF bits 7..4)
 */
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/clkdev.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/sh_clk.h>
#include <linux/sh_intc.h>
#include <linux/usb/r8a66597.h>

#define PFC_4180	((void __iomem *)0xa4050180UL)
#define PFC_4182	((void __iomem *)0xa4050182UL)
#define PFC_41D4	((void __iomem *)0xa40501d4UL)
#define CABLE_PORT	((void __iomem *)0xa4050162UL)
#define CPG_USBCLK	((void __iomem *)0xa4150014UL)
#define CPG_MSTPCR2	((void __iomem *)0xa4150038UL)
#define USBCLK_STOP	BIT(8)
#define MSTP_USB0	BIT(20)

static int dp6_usb_clk_enable(struct clk *clk)
{
	__raw_writew(__raw_readw(PFC_4180) & 0xff3f, PFC_4180);
	__raw_writew(__raw_readw(PFC_4182) & 0x3fff, PFC_4182);
	__raw_writel(__raw_readl(CPG_USBCLK) & ~USBCLK_STOP, CPG_USBCLK);
	__raw_writel(__raw_readl(CPG_MSTPCR2) & ~MSTP_USB0, CPG_MSTPCR2);
	__raw_writew(0x0600, PFC_41D4);
	return 0;
}

static void dp6_usb_clk_disable(struct clk *clk)
{
	__raw_writew(0, PFC_41D4);
	__raw_writel(__raw_readl(CPG_MSTPCR2) | MSTP_USB0, CPG_MSTPCR2);
	__raw_writel(__raw_readl(CPG_USBCLK) | USBCLK_STOP, CPG_USBCLK);
	__raw_writew(__raw_readw(PFC_4182) | 0xc000, PFC_4182);
	__raw_writew((__raw_readw(PFC_4180) & 0xff3f) | 0x0040, PFC_4180);
}

static struct sh_clk_ops dp6_usb_clk_ops = {
	.enable		= dp6_usb_clk_enable,
	.disable	= dp6_usb_clk_disable,
};

static struct clk dp6_usb_clk = {
	.ops		= &dp6_usb_clk_ops,
};

static struct clk_lookup dp6_usb_lookup = CLKDEV_INIT(NULL, "usb0", &dp6_usb_clk);

static struct r8a66597_platdata dp6_usb_data = {
	.on_chip	= 1,
	.endian		= IS_ENABLED(CONFIG_CPU_BIG_ENDIAN),
};

static struct resource dp6_usb_resources[] = {
	DEFINE_RES_MEM(0xa4d80000, 0x124),
	{
		.start	= evt2irq(0xa20),
		.end	= evt2irq(0xa20),
		.flags	= IORESOURCE_IRQ | IRQF_TRIGGER_LOW,
	},
};

static struct platform_device dp6_usb_device = {
	.name		= "r8a66597_udc",
	.id		= 0,
	.dev = {
		.coherent_dma_mask	= 0xffffffff,
		.platform_data		= &dp6_usb_data,
	},
	.resource	= dp6_usb_resources,
	.num_resources	= ARRAY_SIZE(dp6_usb_resources),
};

static int __init dp6_usb_init(void)
{
	int ret;

	ret = clk_register(&dp6_usb_clk);
	if (ret)
		return ret;
	clkdev_add(&dp6_usb_lookup);

	pr_info("dp6usb: port 0162=%02x MSTPCR2=%08x\n",
		__raw_readb(CABLE_PORT), __raw_readl(CPG_MSTPCR2));

	return platform_device_register(&dp6_usb_device);
}
device_initcall(dp6_usb_init);
