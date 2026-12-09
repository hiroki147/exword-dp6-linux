// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 (XD-D4800) key scanner. The matrix is the same as the DP10's: the SDK key code
 * is 10 * (column + 1) + row.
 *
 * The scanner walks the key matrix by itself. The driver polls its six result words every
 * 20 ms and does no software debounce, because the scanner delivers snapshots. The scanner
 * interrupt is not used: its acknowledgement is not solved (docs/linux/linux-hw-notes.md 4.2).
 * The "symbol" key is a layer key: KEY_FN is reported and, while it is held, the keys in
 * symbol_layer[] send their second code.
 */
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/minmax.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timer.h>
#include "dp6.h"

#define KY_WORDS	6
#define KY_IDS		(KY_WORDS * 16)
/* id = word * 16 + bit, bit = column + 8 * (row & 1), word = row / 2 */
#define KID(col, row)	((((row) >> 1) * 16) + (((row) & 1) * 8) + (col))
#define KY_SYMBOL	KID(3, 8)

#define KY_REG(off)	((void __iomem *)(DP6_KEY_BASE + (off)))
#define KY_CTRL		0x0c
#define KY_CTRL_RESET	0x0000
#define KY_CTRL_ENABLE	0x8000
#define KY_FLAG		0x14
#define KY_FLAG_CLEAR_LOW	0x00ff
#define KY_FLAG_ACK	0x7e00
#define POLL_MS		20

static const unsigned short dp6_keymap[KY_IDS] = {
	[KID(0, 0)] = KEY_POWER,
	/* the eight keys above the letters, named after the SDK (FUNC_1..FUNC_8) */
	[KID(1, 1)] = KEY_F1, [KID(2, 1)] = KEY_F2, [KID(3, 1)] = KEY_F3, [KID(4, 1)] = KEY_F4,
	[KID(5, 1)] = KEY_F5, [KID(6, 1)] = KEY_F7, [KID(7, 1)] = KEY_F8,
	[KID(1, 2)] = KEY_F6,
	[KID(1, 3)] = KEY_Q, [KID(2, 3)] = KEY_W, [KID(3, 3)] = KEY_A, [KID(4, 3)] = KEY_LEFTSHIFT,
	[KID(5, 3)] = KEY_Z, [KID(6, 3)] = KEY_TAB, [KID(7, 3)] = KEY_PAGEUP,
	[KID(1, 4)] = KEY_E, [KID(2, 4)] = KEY_S, [KID(3, 4)] = KEY_D, [KID(4, 4)] = KEY_X,
	[KID(5, 4)] = KEY_LEFTCTRL, [KID(7, 4)] = KEY_PAGEDOWN,
	[KID(1, 5)] = KEY_R, [KID(2, 5)] = KEY_T, [KID(3, 5)] = KEY_F, [KID(4, 5)] = KEY_C,
	[KID(5, 5)] = KEY_V, [KID(6, 5)] = KEY_ESC, [KID(7, 5)] = KEY_B,
	[KID(1, 6)] = KEY_U, [KID(2, 6)] = KEY_I, [KID(3, 6)] = KEY_J, [KID(4, 6)] = KEY_N,
	[KID(5, 6)] = KEY_H, [KID(6, 6)] = KEY_ENTER, [KID(7, 6)] = KEY_DOWN,
	[KID(1, 7)] = KEY_O, [KID(2, 7)] = KEY_K, [KID(3, 7)] = KEY_M, [KID(4, 7)] = KEY_Y,
	[KID(5, 7)] = KEY_G, [KID(6, 7)] = KEY_UP, [KID(7, 7)] = KEY_LEFT,
	[KID(1, 8)] = KEY_P, [KID(2, 8)] = KEY_L, [KID(3, 8)] = KEY_FN,
	[KID(4, 8)] = KEY_BACKSPACE, [KID(5, 8)] = KEY_SPACE, [KID(6, 8)] = KEY_SPACE,
	[KID(7, 8)] = KEY_RIGHT,
};

static const struct { unsigned short base, alt; } symbol_layer[] = {
	{ KEY_Q, KEY_1 }, { KEY_W, KEY_2 }, { KEY_E, KEY_3 }, { KEY_R, KEY_4 }, { KEY_T, KEY_5 },
	{ KEY_Y, KEY_6 }, { KEY_U, KEY_7 }, { KEY_I, KEY_8 }, { KEY_O, KEY_9 }, { KEY_P, KEY_0 },
	{ KEY_A, KEY_MINUS }, { KEY_S, KEY_EQUAL }, { KEY_D, KEY_LEFTBRACE },
	{ KEY_F, KEY_RIGHTBRACE }, { KEY_G, KEY_SEMICOLON }, { KEY_H, KEY_APOSTROPHE },
	{ KEY_J, KEY_BACKSLASH }, { KEY_K, KEY_GRAVE },
	{ KEY_Z, KEY_COMMA }, { KEY_X, KEY_DOT }, { KEY_C, KEY_SLASH }, { KEY_B, KEY_SPACE },
};

struct dp6_keys {
	struct input_dev *input;
	struct timer_list poll;
	unsigned short keymap[KY_IDS];
	unsigned short reported_code[KY_IDS];
	u16 prev_words[KY_WORDS];
	bool symbol_held;
};

static unsigned short symbol_code(unsigned short base)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(symbol_layer); i++)
		if (symbol_layer[i].base == base)
			return symbol_layer[i].alt;
	return base;
}

static void dp6_key_change(struct dp6_keys *dk, unsigned int id, bool pressed)
{
	unsigned short code;

	if (pressed) {
		code = dk->keymap[id];
		if (!code)
			return;
		if (id == KY_SYMBOL)
			dk->symbol_held = true;
		else if (dk->symbol_held)
			code = symbol_code(code);
		dk->reported_code[id] = code;
	} else {
		code = dk->reported_code[id];
		if (!code)
			return;	/* held at boot, or unmapped */
		dk->reported_code[id] = 0;
		if (id == KY_SYMBOL)
			dk->symbol_held = false;
	}
	input_event(dk->input, EV_MSC, MSC_SCAN, id);
	input_report_key(dk->input, code, pressed);
}

static void dp6_keys_scan(struct dp6_keys *dk, const u16 *now)
{
	u16 diff;
	unsigned int k, b;

	/* the layer key first, so that it applies to keys that change in the same scan */
	diff = (now[KY_SYMBOL >> 4] ^ dk->prev_words[KY_SYMBOL >> 4]) & BIT(KY_SYMBOL & 15);
	if (diff)
		dp6_key_change(dk, KY_SYMBOL, now[KY_SYMBOL >> 4] & BIT(KY_SYMBOL & 15));

	for (k = 0; k < KY_WORDS; k++) {
		diff = now[k] ^ dk->prev_words[k];
		for (b = 0; diff; b++, diff >>= 1) {
			unsigned int id = k * 16 + b;

			if ((diff & 1) && id != KY_SYMBOL)
				dp6_key_change(dk, id, now[k] & BIT(b));
		}
		dk->prev_words[k] = now[k];
	}
	input_sync(dk->input);
}

static void dp6_keys_poll(struct timer_list *t)
{
	struct dp6_keys *dk = timer_container_of(dk, t, poll);
	u16 now[KY_WORDS];
	unsigned int k;

	for (k = 0; k < KY_WORDS; k++)
		now[k] = __raw_readw(KY_REG(2 * k));
	/* the scanner may wait for the flag to be cleared before it delivers the next result */
	__raw_writew(KY_FLAG_ACK, KY_REG(KY_FLAG));
	dp6_keys_scan(dk, now);
	mod_timer(&dk->poll, jiffies + max(1UL, msecs_to_jiffies(POLL_MS)));
}

static void dp6_keys_hw_init(void)
{
	__raw_writew(KY_CTRL_RESET, KY_REG(KY_CTRL));
	udelay(100);
	__raw_writew(KY_CTRL_ENABLE, KY_REG(KY_CTRL));
	__raw_writew(KY_FLAG_CLEAR_LOW, KY_REG(KY_FLAG));
	__raw_writew(KY_FLAG_ACK, KY_REG(KY_FLAG));
	/* Registers 0x0e, 0x16 and 0x18 are left unwritten: polling reads work without them. */
	/* They may matter for the interrupt path, which this driver does not use (dp6-keymap.md 4). */
	__raw_writew(0x0fff, KY_REG(0x1a));
	__raw_writew(0x00ff, KY_REG(0x1c));
	/*
	 * Bit 9 of 0x10 is needed even though polling does not use interrupts: without this write the
	 * key words stayed empty on the XD-Y6500. Reading bit 9 as the interrupt-mode bit is a guess.
	 */
	__raw_writew(0x0200, KY_REG(0x10));
}

static int dp6_keys_probe(struct platform_device *pdev)
{
	struct dp6_keys *dk;
	struct input_dev *input;
	unsigned int i, k;
	int ret;

	dk = devm_kzalloc(&pdev->dev, sizeof(*dk), GFP_KERNEL);
	if (!dk)
		return -ENOMEM;
	input = devm_input_allocate_device(&pdev->dev);
	if (!input)
		return -ENOMEM;
	dk->input = input;
	timer_setup(&dk->poll, dp6_keys_poll, 0);
	memcpy(dk->keymap, dp6_keymap, sizeof(dk->keymap));

	input->name = "DP6 keys";
	input->phys = "dp6-keys/input0";
	input->id.bustype = BUS_HOST;
	input->keycode = dk->keymap;
	input->keycodesize = sizeof(dk->keymap[0]);
	input->keycodemax = KY_IDS;
	input_set_capability(input, EV_MSC, MSC_SCAN);
	__set_bit(EV_KEY, input->evbit);
	__set_bit(EV_REP, input->evbit);
	for (i = 0; i < KY_IDS; i++)
		if (dk->keymap[i])
			__set_bit(dk->keymap[i], input->keybit);
	for (i = 0; i < ARRAY_SIZE(symbol_layer); i++)
		__set_bit(symbol_layer[i].alt, input->keybit);
	__clear_bit(KEY_RESERVED, input->keybit);

	/* take the current state as the baseline: keys held now are not reported as presses */
	dp6_keys_hw_init();
	for (k = 0; k < KY_WORDS; k++)
		dk->prev_words[k] = __raw_readw(KY_REG(2 * k));
	__raw_writew(KY_FLAG_ACK, KY_REG(KY_FLAG));

	ret = input_register_device(input);
	if (ret)
		return ret;
	mod_timer(&dk->poll, jiffies + max(1UL, msecs_to_jiffies(POLL_MS)));
	dev_info(&pdev->dev, "key scanner ready (polling every %d ms)\n", POLL_MS);
	return 0;
}

static struct platform_driver dp6_keys_driver = {
	.probe	= dp6_keys_probe,
	.driver	= {
		.name	= "dp6-keys",
	},
};

static int __init dp6_keys_init(void)
{
	struct platform_device *pdev;
	int ret;

	ret = platform_driver_register(&dp6_keys_driver);
	if (ret)
		return ret;
	pdev = platform_device_register_simple("dp6-keys", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&dp6_keys_driver);
		return PTR_ERR(pdev);
	}
	return 0;
}
device_initcall(dp6_keys_init);
