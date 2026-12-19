// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 panel sleep.
 *
 * /sys/devices/platform/dp6-sleep/panel
 *   write 0: display off and panel sleep-in
 *   write 1: panel sleep-out, redraw, display on
 *   read   : 1 while the panel is on
 *
 * /sys/devices/platform/dp6-sleep/sub  (0/1) blanks or shows the sub display on its own; the
 * panel attribute also switches it.
 *
 * The CPU itself goes idle through the normal SH idle loop (the "sleep" instruction), which
 * is also what the firmware does for its light sleep (ROM 0x59714: STBCR = 0, sleep). The
 * backlight is not switched here: its control has not been identified in the firmware yet.
 */
#include <linux/array_size.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/delay.h>
#include <linux/kstrtox.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>
#include <asm/irq.h>
#include "dp6.h"

static DEFINE_MUTEX(dp6_sleep_lock);
static bool dp6_panel_on = true;
static bool dp6_sub_on = true;

static ssize_t panel_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", dp6_panel_on);
}

static ssize_t panel_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	bool on;
	int ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	mutex_lock(&dp6_sleep_lock);
	if (on && !dp6_panel_on)
		dp6_lcd_panel_wake();
	else if (!on && dp6_panel_on)
		dp6_lcd_panel_sleep();
	dp6_panel_on = on;
	dp6_sub_on = on;
	mutex_unlock(&dp6_sleep_lock);
	return count;
}
static DEVICE_ATTR_RW(panel);

static ssize_t sub_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", dp6_sub_on);
}

static ssize_t sub_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	bool on;
	int ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	mutex_lock(&dp6_sleep_lock);
	dp6_lcd_sub_display(on);
	dp6_sub_on = on;
	mutex_unlock(&dp6_sleep_lock);
	return count;
}
static DEVICE_ATTR_RW(sub);


/*
 * Stage 1 of the standby work: does the key scanner raise its interrupt, and can the
 * acknowledgement the firmware uses (ROM 0x20782) clear it? Nothing here enters standby.
 *   echo 1 > keyirq   request the KEY interrupt (vector 0xbe0); each hit is logged, 20 at most
 *   echo 0 > keyirq   release it
 *   echo <hex> > ky10 write KEYSC +0x10 (the firmware writes 0x0400, later 0x0800 in its init)
 *   cat kyregs        dump KEYSC +0x00..+0x1c
 */
#define KY_BASE		((void __iomem *)DP6_KEY_BASE)
#define KY_IRQ		evt2irq(0xbe0)
#define KY_LOG_MAX	20

static bool ky_irq_on;
static int ky_hits;

static irqreturn_t ky_test_irq(int irq, void *id)
{
	u16 st = __raw_readw(KY_BASE + 0x14);
	u16 s12 = __raw_readw(KY_BASE + 0x12);

	ky_hits++;
	if (ky_hits <= KY_LOG_MAX)
		pr_info("dp6-keytest: hit %d, +0x12=%04x +0x14=%04x\n", ky_hits, s12, st);
	/* the firmware's acknowledgement */
	if (st & 0x00ff)
		__raw_writew(0x007f, KY_BASE + 0x14);
	__raw_writew((s12 & 1) ? 0x6800 : 0x6400, KY_BASE + 0x14);
	if (ky_hits == KY_LOG_MAX) {
		pr_info("dp6-keytest: limit reached, disabling the interrupt\n");
		disable_irq_nosync(irq);
	}
	return IRQ_HANDLED;
}

static ssize_t keyirq_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d hits=%d\n", ky_irq_on, ky_hits);
}

static ssize_t keyirq_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	bool on;
	int ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	mutex_lock(&dp6_sleep_lock);
	if (on && !ky_irq_on) {
		ky_hits = 0;
		ret = request_irq(KY_IRQ, ky_test_irq, 0, "dp6-keytest", &ky_irq_on);
		if (!ret)
			ky_irq_on = true;
	} else if (!on && ky_irq_on) {
		free_irq(KY_IRQ, &ky_irq_on);
		ky_irq_on = false;
	}
	mutex_unlock(&dp6_sleep_lock);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(keyirq);

static ssize_t ky10_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	u16 v;
	int ret = kstrtou16(buf, 16, &v);

	if (ret)
		return ret;
	__raw_writew(v, KY_BASE + 0x10);
	return count;
}
static DEVICE_ATTR_WO(ky10);

static ssize_t kyregs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int off, n = 0;

	for (off = 0; off <= 0x1c; off += 2)
		n += sysfs_emit_at(buf, n, "+%02x=%04x%c", off, __raw_readw(KY_BASE + off),
				   (off & 6) == 6 ? '\n' : ' ');
	return n + sysfs_emit_at(buf, n, "\n");
}
static DEVICE_ATTR_RO(kyregs);

/*
 * Stage 2: software standby through the firmware's own routine (ROM 0x20AA2).
 *
 * That routine switches the stack to on-chip RAM, puts the SDRAM controller into self-refresh
 * (only when the word at 0xFD800430 is non-zero and it is called from ROM), sets STBCR.STBY and
 * executes "sleep". It returns after a wake-up interrupt, with no reset in between.
 *
 *   sync; echo 1 > standby      panel off -> standby -> the power key wakes -> panel on
 * Any other key wakes the CPU too, but it goes straight back to standby.
 *
 * Every interrupt source except the key scanner is masked meanwhile. A source this kernel
 * does not know about may still wake the CPU early; that just ends the test sooner.
 */
#define DP6_ROM_STANDBY		0xa0020aa2UL
#define DP6_ROM_PROLOGUE	0x4f22		/* sts.l pr,@-r15 */
#define DP6_STANDBY_FLAG	((void __iomem *)0xfd800430UL)

static const unsigned long imr_regs[] = {
	0xa4080088, 0xa4080094, 0xa4080098, 0xa40800a0, 0xa40800a8, 0xa4140044,
};
#define IMR_CLR_OFF(r)		((r) == 0xa4140044UL ? 0x20 : 0x40)
#define KEY_IMCR		0xa40800d4UL	/* IMCR5, bit 7 = KEY */

/*
 * Wait until no key is down and the scanner has been quiet for a while, then clear what is
 * pending. Typing the command that starts the standby leaves the Enter key still down; its
 * release would otherwise wake the CPU at once. Returns false if keys stay down for 10 s.
 */
static bool ky_quiesce(void)
{
	int quiet = 0, tries = 0, off;
	bool idle;

	while (quiet < 6) {
		idle = !(__raw_readw(KY_BASE + 0x12) & 2);
		for (off = 0; off <= 0x0a; off += 2)
			if (__raw_readw(KY_BASE + off))
				idle = false;
		quiet = idle ? quiet + 1 : 0;
		if (++tries > 200)
			return false;
		msleep(50);
	}
	return true;
}

static void ky_clear_pending(void)
{
	u16 st = __raw_readw(KY_BASE + 0x14);
	u16 s12 = __raw_readw(KY_BASE + 0x12);

	if (st & 0x00ff)
		__raw_writew(0x007f, KY_BASE + 0x14);
	__raw_writew((s12 & 1) ? 0x6800 : 0x6400, KY_BASE + 0x14);
}

static ssize_t standby_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	void (*rom_standby)(void) = (void (*)(void))DP6_ROM_STANDBY;
	u8 saved[ARRAY_SIZE(imr_regs)];
	unsigned long flags;
	bool on;
	int i, ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	if (!on)
		return count;
	/* The function must really be where the dump says it is. */
	if (__raw_readw((void __iomem *)DP6_ROM_STANDBY) != DP6_ROM_PROLOGUE)
		return -ENODEV;

	mutex_lock(&dp6_sleep_lock);
	if (!ky_irq_on) {	/* the handler also acknowledges the wake-up key */
		ky_hits = 0;
		ret = request_irq(KY_IRQ, ky_test_irq, 0, "dp6-keytest", &ky_irq_on);
		if (ret)
			goto out;
		ky_irq_on = true;
	}
	if (!ky_quiesce()) {
		pr_warn("dp6-sleep: keys stay down, standby cancelled\n");
		ret = -EBUSY;
		goto out;
	}
	ky_hits = 0;
	if (dp6_panel_on)
		dp6_lcd_panel_sleep();
	dp6_lcd_sub_display(false);
	pr_info("dp6-sleep: entering standby\n");
	mdelay(200);		/* let the console drain */

	for (;;) {
		bool power;

		local_irq_save(flags);
		ky_clear_pending();
		for (i = 0; i < ARRAY_SIZE(imr_regs); i++) {
			saved[i] = __raw_readb((void __iomem *)imr_regs[i]);
			__raw_writeb(0xff, (void __iomem *)imr_regs[i]);
		}
		__raw_writeb(0x80, (void __iomem *)KEY_IMCR);	/* unmask KEY */
		__raw_writew(1, DP6_STANDBY_FLAG);	/* ask for SDRAM self-refresh */

		rom_standby();

		/* power key = word 0, bit 0 of the key matrix (dp6_keymap[KID(0, 0)]) */
		power = __raw_readw(KY_BASE + 0x00) & 1;
		for (i = 0; i < ARRAY_SIZE(imr_regs); i++)
			__raw_writeb(~saved[i],
				     (void __iomem *)(imr_regs[i] + IMR_CLR_OFF(imr_regs[i])));
		local_irq_restore(flags);

		if (power)
			break;
		/* another key: let it go, then back to sleep without lighting the panel */
		if (!ky_quiesce())
			break;
	}

	pr_info("dp6-sleep: back from standby\n");
	if (dp6_panel_on)
		dp6_lcd_panel_wake();
	dp6_lcd_sub_display(dp6_sub_on);
out:
	mutex_unlock(&dp6_sleep_lock);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(standby);

static struct attribute *dp6_sleep_attrs[] = {
	&dev_attr_panel.attr,
	&dev_attr_sub.attr,
	&dev_attr_keyirq.attr,
	&dev_attr_ky10.attr,
	&dev_attr_kyregs.attr,
	&dev_attr_standby.attr,
	NULL,
};
ATTRIBUTE_GROUPS(dp6_sleep);

static int dp6_sleep_probe(struct platform_device *pdev)
{
	return 0;
}

static struct platform_driver dp6_sleep_driver = {
	.probe	= dp6_sleep_probe,
	.driver	= {
		.name		= "dp6-sleep",
		.dev_groups	= dp6_sleep_groups,
	},
};

static int __init dp6_sleep_init(void)
{
	struct platform_device *pdev;
	int ret;

	ret = platform_driver_register(&dp6_sleep_driver);
	if (ret)
		return ret;
	pdev = platform_device_register_simple("dp6-sleep", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&dp6_sleep_driver);
		return PTR_ERR(pdev);
	}
	return 0;
}
device_initcall(dp6_sleep_init);
