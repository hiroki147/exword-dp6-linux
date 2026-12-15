// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 (XD-D4800) touch panel.
 *
 * 純正ROM(CY406, 16MB ダンプ)の逆アセンブルで分かった方式をそのまま再現する。
 * このパネルは ADC ではなく I2C のタッチコントローラー (TSC2003 系) で、
 * SH7724 の IIC0 に繋がっている。
 *
 *   ペン検出  PORTR(0xa405013c) bit5 を5回読み、全部 0 (アクティブロー) ならペンあり
 *             (ROM 0x973cc)。ピン(PTR5)を入力として読むため PRCR bit11:10 = 10b
 *             (ROM 0x97374 のポーリングモード)
 *   座標      I2C スレーブ 0x48 (write 0x90 / read 0x91)
 *             コマンド 0xc4 = X, 0xd4 = Y, 0xc0 = 後始末。各軸: 1回捨てて N 回読む。
 *             2バイト受信 (hi<<8|lo) >> 4 が 12bit 値。(ROM 0x972b2 / 0x97114 / 0x97164)
 *   前提      IIC0 のモジュールストップ解除 MSTPCR2(0xa4150038) bit11 = 0 と
 *             PJCR(0xa4050110) &= 0xf0ff (SDA/SCL を周辺機能に)。(ROM 0x432e8)
 *
 * ラグ対策:
 *   - アイドル時は PORTR を読むだけ (idle_ms 間隔)。I2C には触らない。
 *   - ペン接触中だけ poll_ms 間隔で I2C を読む。処理はワークキュー(プロセス文脈)で、
 *     I2C の1トランザクション(約0.1ms)ごとに cond_resched() して他のタスクを止めない。
 *   - 値が変わった時だけイベントを出す。
 *   - I2C が失敗したらそのサンプルを即中止し、失敗が続く間は 200ms 間隔に落とす。
 *
 * 診断: /sys/devices/platform/dp6-touch/{raw,regs,i2c_test}
 *   i2c_test は押さなくても I2C を1往復して、段階ごとの ICSR/ICCR/ICIC を表示する。
 *
 * 出力する座標は補正前の生の12bit値 (0..4095 を shift ビット右シフト)。
 * 画面座標への補正は dp6cal (/etc/pointercal) で行う。
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/jiffies.h>
#include <linux/minmax.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include "dp6.h"

/* SH7724: P2(非キャッシュ)アドレスで直接アクセスする (既存コードと同じ流儀) */
#define CPG_FRQCR	((void __iomem *)0xa4150000UL)
#define CPG_MSTPCR2	((void __iomem *)0xa4150038UL)
#define PORT_PJCR	((void __iomem *)0xa4050110UL)
#define PORT_PRCR	((void __iomem *)0xa405011cUL)
#define PORT_PORTR	((void __iomem *)0xa405013cUL)

#define IIC_ICDR	((void __iomem *)0xa4470000UL)
#define IIC_ICCR	((void __iomem *)0xa4470004UL)
#define IIC_ICSR	((void __iomem *)0xa4470008UL)
#define IIC_ICIC	((void __iomem *)0xa447000cUL)
#define IIC_ICCL	((void __iomem *)0xa4470010UL)
#define IIC_ICCH	((void __iomem *)0xa4470014UL)

#define MSTP_IIC0	BIT(11)		/* MSTPCR2 bit11: 1 = 停止 */
#define PJCR_IIC_MASK	0x0f00		/* PJCR bit11:8 = 00 で SDA/SCL 周辺機能 */
#define PRCR_PR5_MASK	0x0c00		/* PRCR bit11:10 = PR5CR */
#define PRCR_PR5_IN	0x0800		/* 10b: 入力 (ポーリングモード) */
#define PEN_BIT		0x20		/* PORTR bit5 (アクティブロー) */

/* SH-Mobile IIC の ICSR */
#define ICSR_SCLM	0x80		/* SCL 端子の状態 */
#define ICSR_SDAM	0x40		/* SDA 端子の状態 */
#define ICSR_BUSY	0x10		/* バス使用中 (ROM は転送後にこれが消えるのを待つ) */
#define ICSR_AL		0x08		/* アービトレーション喪失 */
#define ICSR_TACK	0x04		/* NACK (ROM は無視する) */
#define ICSR_WAIT	0x02
#define ICSR_DTE	0x01

#define IIC_WAIT_US	1000		/* 1バイト待ちの上限 (100kHz で1バイト約90us) */
#define IIC_STOP_US	1000

#define TOUCH_X_CMD	0xc4
#define TOUCH_Y_CMD	0xd4
#define TOUCH_END_CMD	0xc0
#define TOUCH_RAW_MAX	0x0fff

static uint poll_ms = 16;
module_param(poll_ms, uint, 0644);
MODULE_PARM_DESC(poll_ms, "polling interval while the pen is down (ms)");

static uint idle_ms = 30;
module_param(idle_ms, uint, 0644);
MODULE_PARM_DESC(idle_ms, "pen-detect interval while idle (ms)");

static uint samples = 3;
module_param(samples, uint, 0644);
MODULE_PARM_DESC(samples, "I2C reads per axis (3 or 5); 5 matches the firmware");

static uint shift;
module_param(shift, uint, 0444);
MODULE_PARM_DESC(shift, "right-shift applied to the 12-bit value (2 gives 0..1023)");

static bool rom_icic = true;
module_param(rom_icic, bool, 0644);
MODULE_PARM_DESC(rom_icic, "set ICIC like the firmware (3 -> 2 -> 3); transactions run with irqs off like the ROM");

static uint iccl;
module_param(iccl, uint, 0644);
MODULE_PARM_DESC(iccl, "override ICCL (0 = firmware rule)");

static uint icch;
module_param(icch, uint, 0644);
MODULE_PARM_DESC(icch, "override ICCH (0 = firmware rule)");

struct dp6_touch {
	struct input_dev *input;
	struct delayed_work work;
	struct clk *clk;
	bool down;
	int last_x, last_y;
	unsigned int miss;
	unsigned int bad;
	unsigned int iic_streak;
	struct mutex lock;
	/* 診断用 */
	u16 raw_x, raw_y;
	unsigned long n_ok, n_fail, n_iic_err;
};

/* ------------------------------------------------------------------ */
/* ピン・クロック                                                       */
/* ------------------------------------------------------------------ */

static void dp6_touch_rmw16(void __iomem *reg, u16 clear, u16 set)
{
	unsigned long flags;

	local_irq_save(flags);
	__raw_writew((__raw_readw(reg) & ~clear) | set, reg);
	local_irq_restore(flags);
}

/* ROM 0x432e8: PJCR のピン設定 + IIC0 のモジュールストップ解除 */
static bool dp6_touch_iic_power(void)
{
	bool changed = false;
	unsigned long flags;

	if (__raw_readw(PORT_PJCR) & PJCR_IIC_MASK) {
		dp6_touch_rmw16(PORT_PJCR, PJCR_IIC_MASK, 0);
		changed = true;
	}
	if (__raw_readl(CPG_MSTPCR2) & MSTP_IIC0) {
		local_irq_save(flags);
		__raw_writel(__raw_readl(CPG_MSTPCR2) & ~MSTP_IIC0, CPG_MSTPCR2);
		local_irq_restore(flags);
		changed = true;
	}
	return changed;
}

/* ROM 0x97374 (r4 == 1): PTR5 を入力にしてペン線を読めるようにする */
static void dp6_touch_pen_pin(void)
{
	if ((__raw_readw(PORT_PRCR) & PRCR_PR5_MASK) != PRCR_PR5_IN)
		dp6_touch_rmw16(PORT_PRCR, PRCR_PR5_MASK, PRCR_PR5_IN);
}

/* ROM 0x973cc: 5回連続で bit5 == 0 ならペンあり */
static bool dp6_touch_pen_down(void)
{
	int i;

	dp6_touch_pen_pin();
	for (i = 0; i < 5; i++)
		if (__raw_readb(PORT_PORTR) & PEN_BIT)
			return false;
	return true;
}

/* ------------------------------------------------------------------ */
/* IIC0 (ROM 0x432fe .. 0x43560 の再現)                                 */
/* ------------------------------------------------------------------ */

enum {
	ST_NONE, ST_START, ST_ADDR_W, ST_CMD, ST_RD_ADDR1, ST_RD_ADDR2,
	ST_HI_DTE, ST_HI_WAIT, ST_LO_DTE, ST_STOP, ST_N
};
static const char * const st_name[ST_N] = {
	"-", "start(DTE)", "addr 0x90", "command", "read-addr wait1",
	"read-addr wait2", "hi byte DTE", "hi byte wait", "lo byte DTE", "stop(!BUSY)"
};

/* 直近の失敗と、i2c_test 用のレジスタ推移 */
static struct {
	int step, err;
	u8 icsr, iccr, icic;
	bool trace_on;
	int n;
	struct { u8 step, icsr, iccr, icic; } t[40];
} dbg;

static void iic_note(int step)
{
	if (dbg.trace_on && dbg.n < ARRAY_SIZE(dbg.t)) {
		dbg.t[dbg.n].step = step;
		dbg.t[dbg.n].icsr = __raw_readb(IIC_ICSR);
		dbg.t[dbg.n].iccr = __raw_readb(IIC_ICCR);
		dbg.t[dbg.n].icic = __raw_readb(IIC_ICIC);
		dbg.n++;
	}
}

static int iic_fail(int step, int err)
{
	dbg.step = step;
	dbg.err = err;
	dbg.icsr = __raw_readb(IIC_ICSR);
	dbg.iccr = __raw_readb(IIC_ICCR);
	dbg.icic = __raw_readb(IIC_ICIC);
	iic_note(step | 0x80);
	return err;
}

/* ICSR の mask のどれかが want(立つ/消える) になるまで待つ */
static int dp6_iic_wait(int step, u8 mask, bool want_set, unsigned int us)
{
	unsigned int i;

	for (i = 0; i < us; i++) {
		u8 s = __raw_readb(IIC_ICSR);

		if (want_set ? (s & mask) : !(s & mask)) {
			iic_note(step);
			return 0;
		}
		udelay(1);
	}
	return iic_fail(step, -ETIMEDOUT);
}

/* バイト完了待ち (WAIT か AL)。AL は失敗扱い。NACK は ROM と同じく無視 */
static int dp6_iic_wait_byte(int step)
{
	int ret = dp6_iic_wait(step, ICSR_WAIT | ICSR_AL, true, IIC_WAIT_US);

	if (ret)
		return ret;
	if (__raw_readb(IIC_ICSR) & ICSR_AL)
		return iic_fail(step, -EIO);
	return 0;
}

static void dp6_iic_clear_wait(void)
{
	__raw_writeb(__raw_readb(IIC_ICSR) & ~ICSR_WAIT, IIC_ICSR);
}

static void dp6_iic_open(void)		/* ROM 0x432fe / 0x4340c */
{
	u8 l, h;

	__raw_writeb(__raw_readb(IIC_ICCR) | 0x80, IIC_ICCR);
	if ((__raw_readl(CPG_FRQCR) & 0x0f) == 3) { l = 0x12; h = 0x0c; }
	else                                      { l = 0x25; h = 0x19; }
	__raw_writeb(iccl ? iccl : l, IIC_ICCL);
	__raw_writeb(icch ? icch : h, IIC_ICCH);
	__raw_writeb(__raw_readb(IIC_ICSR) & 0xf1, IIC_ICSR);
}

static void dp6_iic_close(void)		/* ROM 0x43308 */
{
	__raw_writeb(0, IIC_ICIC);
	__raw_writeb(0, IIC_ICCL);
	__raw_writeb(0, IIC_ICCH);
	__raw_writeb(__raw_readb(IIC_ICCR) & 0x7f, IIC_ICCR);
}

static int dp6_iic_start(void)		/* ROM 0x433b2 */
{
	int ret;

	__raw_writeb(rom_icic ? 3 : 0, IIC_ICIC);
	__raw_writeb(0x94, IIC_ICCR);
	ret = dp6_iic_wait(ST_START, ICSR_DTE, true, IIC_WAIT_US);
	if (ret)
		return ret;
	__raw_writeb(rom_icic ? 2 : 0, IIC_ICIC);
	return 0;
}

/* ROM 0x43316: mode 0 = データのみ, 1 = ICCR 0x90 (STOP 付き), 2 = 読みアドレス */
static int dp6_iic_xfer(u8 value, int mode, int step)
{
	int ret;

	__raw_writeb(value, IIC_ICDR);
	if (mode == 1)
		__raw_writeb(0x90, IIC_ICCR);
	if (mode == 2) {
		__raw_writeb(0x81, IIC_ICCR);
		dp6_iic_clear_wait();
		ret = dp6_iic_wait_byte(ST_RD_ADDR1);
		if (ret)
			return ret;
		if (rom_icic)
			__raw_writeb(3, IIC_ICIC);
		step = ST_RD_ADDR2;
	}
	dp6_iic_clear_wait();
	return dp6_iic_wait_byte(step);
}

/*
 * IIC0 はタッチ(0x90/0x91)とオーディオコーデック(0x24)が共有する。
 * 1トランザクション(START..STOP)ごとにこのロックを取る。
 */
static DEFINE_MUTEX(dp6_iic_lock);

/* ROM は SR.BL を立てて転送する。ここでは割り込みを切って1トランザクションを実行 */
static int dp6_iic_command(u8 cmd)	/* ROM 0x97114 */
{
	unsigned long flags;
	int ret;

	mutex_lock(&dp6_iic_lock);
	local_irq_save(flags);
	dp6_iic_open();
	ret = dp6_iic_start();
	if (!ret)
		ret = dp6_iic_xfer(0x90, 0, ST_ADDR_W);
	if (!ret)
		ret = dp6_iic_xfer(cmd, 1, ST_CMD);
	if (!ret) {
		dp6_iic_clear_wait();
		(void)dp6_iic_wait(ST_STOP, ICSR_BUSY, false, IIC_STOP_US);
	}
	dp6_iic_close();
	local_irq_restore(flags);
	mutex_unlock(&dp6_iic_lock);
	return ret;
}

static int dp6_iic_read_word(u16 *word)	/* ROM 0x97164 */
{
	unsigned long flags;
	u8 hi, lo;
	int ret;

	mutex_lock(&dp6_iic_lock);
	local_irq_save(flags);
	dp6_iic_open();
	ret = dp6_iic_start();
	if (!ret)
		ret = dp6_iic_xfer(0x91, 2, ST_RD_ADDR1);
	if (ret)
		goto out;

	dp6_iic_clear_wait();
	ret = dp6_iic_wait(ST_HI_DTE, ICSR_DTE, true, IIC_WAIT_US);
	if (ret)
		goto out;
	hi = __raw_readb(IIC_ICDR);
	ret = dp6_iic_wait_byte(ST_HI_WAIT);
	if (ret)
		goto out;

	__raw_writeb(0xc0, IIC_ICCR);
	dp6_iic_clear_wait();
	ret = dp6_iic_wait(ST_LO_DTE, ICSR_DTE, true, IIC_WAIT_US);
	if (ret)
		goto out;
	lo = __raw_readb(IIC_ICDR);
	*word = ((u16)hi << 8) | lo;
out:
	dp6_iic_close();
	local_irq_restore(flags);
	mutex_unlock(&dp6_iic_lock);
	return ret;
}

/*
 * 他のデバイス(オーディオコーデック等)向けの3バイト書き込み: [slave][reg][val]。
 * ROM 0x34d82 のループ1周分と同じ手順 (open, start, xfer x3, STOP待ち, close)。
 * slave は R/W ビット込みの8bit表記 (コーデックは 0x24)。NACK は ROM と同じく検出しない。
 */
int dp6_iic_write_reg(u8 slave, u8 reg, u8 val)
{
	unsigned long flags;
	int ret;

	mutex_lock(&dp6_iic_lock);
	(void)dp6_touch_iic_power();
	local_irq_save(flags);
	dp6_iic_open();
	ret = dp6_iic_start();
	if (!ret)
		ret = dp6_iic_xfer(slave, 0, ST_ADDR_W);
	if (!ret)
		ret = dp6_iic_xfer(reg, 0, ST_CMD);
	if (!ret)
		ret = dp6_iic_xfer(val, 1, ST_CMD);
	if (!ret) {
		dp6_iic_clear_wait();
		(void)dp6_iic_wait(ST_STOP, ICSR_BUSY, false, IIC_STOP_US);
	}
	dp6_iic_close();
	local_irq_restore(flags);
	mutex_unlock(&dp6_iic_lock);
	return ret;
}

/* ------------------------------------------------------------------ */
/* 座標の取得                                                           */
/* ------------------------------------------------------------------ */

/*
 * 1軸: コマンド -> 1回捨てる -> n 回読む。最小と最大を除いた値が全部
 * [lo, hi] に入り、隣同士の差が spread 以内なら、ファームと同じ
 * 「順に (平均 + 値) / 2」で平均する。
 * 戻り値: 0 = OK, -EAGAIN = 値が不正(ペンは下りたまま), その他 = I2C エラー
 */
static int dp6_touch_axis(u8 cmd, unsigned int lo, unsigned int hi,
			  unsigned int spread, unsigned int *out)
{
	unsigned int n = clamp(samples, 3u, 5u);
	unsigned int v[5], i, mn = 0, mx = 0, avg = 0, prev = 0;
	bool have = false;
	u16 w;
	int ret;

	ret = dp6_iic_command(cmd);
	if (ret)
		return ret;
	cond_resched();

	ret = dp6_iic_read_word(&w);		/* 捨てる */
	if (ret)
		return ret;
	for (i = 0; i < n; i++) {
		cond_resched();
		ret = dp6_iic_read_word(&w);
		if (ret)
			return ret;
		v[i] = w >> 4;
	}

	for (i = 1; i < n; i++) {
		if (v[i] < v[mn])
			mn = i;
		if (v[i] > v[mx])
			mx = i;
	}
	if (mn == mx)
		mx = (mn + 1) % n;

	for (i = 0; i < n; i++) {
		if (i == mn || i == mx)
			continue;
		if (v[i] < lo || v[i] > hi)
			return -EAGAIN;
		if (have) {
			unsigned int d = v[i] > prev ? v[i] - prev : prev - v[i];

			if (d > spread)
				return -EAGAIN;
			avg = (avg + v[i]) >> 1;
		} else {
			avg = v[i];
			have = true;
		}
		prev = v[i];
	}
	*out = avg;
	return 0;
}

/* 0 = 座標あり, -ENODATA = ペンなし, -EAGAIN = 不正値, その他 = I2C エラー(即中止) */
static int dp6_touch_sample(unsigned int *x, unsigned int *y)
{
	u16 dummy;
	int rx, ry;

	if (!dp6_touch_pen_down())
		return -ENODATA;

	if (dp6_touch_iic_power())		/* クロックやピンが戻されていたら再設定 */
		usleep_range(2000, 4000);

	rx = dp6_touch_axis(TOUCH_X_CMD, 0x050, 0xff5, 10, x);
	if (rx && rx != -EAGAIN)
		return rx;			/* I2C が通らない時に Y/終了まで試さない */
	ry = dp6_touch_axis(TOUCH_Y_CMD, 0x070, 0xff1, 14, y);
	if (ry && ry != -EAGAIN)
		return ry;

	/* ROM 0x971b2: 後始末 (PENIRQ を再び有効にする) */
	if (!dp6_iic_command(TOUCH_END_CMD))
		(void)dp6_iic_read_word(&dummy);

	/* ペンが変換中に離れていたら捨てる (ROM と同じ順序で最後に再確認) */
	if (!dp6_touch_pen_down())
		return -ENODATA;

	if (rx || ry)
		return -EAGAIN;
	return 0;
}

/* ------------------------------------------------------------------ */
/* 入力                                                                 */
/* ------------------------------------------------------------------ */

static void dp6_touch_report(struct dp6_touch *dt, int x, int y, bool down)
{
	struct input_dev *input = dt->input;

	if (down && x == dt->last_x && y == dt->last_y && dt->down)
		return;

	dt->last_x = x;
	dt->last_y = y;

	if (down) {
		input_report_abs(input, ABS_X, x);
		input_report_abs(input, ABS_Y, y);
	}
	input_report_key(input, BTN_TOUCH, down);
	input_sync(input);
	dt->down = down;
}

static unsigned long dp6_touch_delay(unsigned int ms)
{
	return max(1UL, msecs_to_jiffies(ms));
}

static void dp6_touch_work(struct work_struct *work)
{
	struct dp6_touch *dt = container_of(to_delayed_work(work), struct dp6_touch, work);
	unsigned long delay = dp6_touch_delay(idle_ms);
	unsigned int x = 0, y = 0;
	int ret;

	mutex_lock(&dt->lock);
	ret = dp6_touch_sample(&x, &y);
	mutex_unlock(&dt->lock);

	if (!ret) {
		dt->raw_x = x;
		dt->raw_y = y;
		dt->miss = 0;
		dt->bad = 0;
		dt->iic_streak = 0;
		dt->n_ok++;
		dp6_touch_report(dt, x >> shift, y >> shift, true);
		delay = dp6_touch_delay(poll_ms);
	} else if (ret == -ENODATA) {
		/* 離したと判断するのは2回続けてペンなしの時 (ちらつき防止) */
		dt->iic_streak = 0;
		if (dt->down && ++dt->miss < 2) {
			delay = dp6_touch_delay(poll_ms);
		} else {
			if (dt->down)
				dp6_touch_report(dt, dt->last_x, dt->last_y, false);
			dt->miss = 0;
		}
	} else if (ret == -EAGAIN) {
		dt->n_fail++;
		dt->miss = 0;
		dt->iic_streak = 0;
		delay = dp6_touch_delay(poll_ms);
	} else {
		/* I2C エラー: 続く間は間隔を伸ばして CPU を食わない */
		dt->n_fail++;
		dt->n_iic_err++;
		dt->miss = 0;
		dt->iic_streak++;
		delay = dp6_touch_delay(dt->iic_streak > 3 ? 200 : poll_ms);
	}

	schedule_delayed_work(&dt->work, delay);
}

/* ------------------------------------------------------------------ */
/* sysfs (診断用)                                                       */
/* ------------------------------------------------------------------ */

static ssize_t raw_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct dp6_touch *dt = dev_get_drvdata(dev);

	return sysfs_emit(buf,
			  "x=%u y=%u down=%d ok=%lu fail=%lu iic_err=%lu streak=%u\n"
			  "last_iic_fail: step=%s err=%d ICSR=%02x ICCR=%02x ICIC=%02x\n",
			  dt->raw_x, dt->raw_y, dt->down, dt->n_ok, dt->n_fail, dt->n_iic_err,
			  dt->iic_streak, st_name[dbg.step < ST_N ? dbg.step : 0], dbg.err,
			  dbg.icsr, dbg.iccr, dbg.icic);
}
static DEVICE_ATTR_RO(raw);

/*
 * 押さなくても I2C の1往復 (X コマンド -> 2バイト読み -> 終了コマンド) を実行して、
 * 各段階の ICSR/ICCR/ICIC の推移を表示する。通信が通るかどうかの切り分け用。
 */
static ssize_t i2c_test_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct dp6_touch *dt = dev_get_drvdata(dev);
	int n = 0, i, r1, r2, r3;
	u16 w = 0;

	mutex_lock(&dt->lock);
	if (dp6_touch_iic_power())
		usleep_range(2000, 4000);
	dbg.n = 0;
	dbg.trace_on = true;
	dbg.step = ST_NONE;
	dbg.err = 0;
	r1 = dp6_iic_command(TOUCH_X_CMD);
	r2 = dp6_iic_read_word(&w);
	r3 = dp6_iic_command(TOUCH_END_CMD);
	dbg.trace_on = false;
	mutex_unlock(&dt->lock);

	n += scnprintf(buf + n, PAGE_SIZE - n,
		       "rom_icic=%d iccl=%u icch=%u FRQCR&f=%x\n"
		       "cmd C4: %d   read: %d (word=%04x -> %u)   cmd C0: %d\n"
		       "trace (step ICSR ICCR ICIC; step+80 = failed):\n",
		       rom_icic, iccl, icch, __raw_readl(CPG_FRQCR) & 0xf,
		       r1, r2, w, w >> 4, r3);
	for (i = 0; i < dbg.n; i++)
		n += scnprintf(buf + n, PAGE_SIZE - n, " %02x: %02x %02x %02x  %s\n",
			       dbg.t[i].step, dbg.t[i].icsr, dbg.t[i].iccr, dbg.t[i].icic,
			       st_name[(dbg.t[i].step & 0x7f) < ST_N ? (dbg.t[i].step & 0x7f) : 0]);
	return n;
}
static DEVICE_ATTR_RO(i2c_test);

static ssize_t regs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf,
			  "FRQCR=%08x MSTPCR2=%08x(IIC stop=%u) PJCR=%04x PRCR=%04x(PR5CR=%u) PORTR=%02x(pen bit5=%u)\n"
			  "ICCR=%02x ICSR=%02x ICIC=%02x ICCL=%02x ICCH=%02x\n",
			  __raw_readl(CPG_FRQCR), __raw_readl(CPG_MSTPCR2),
			  !!(__raw_readl(CPG_MSTPCR2) & MSTP_IIC0),
			  __raw_readw(PORT_PJCR), __raw_readw(PORT_PRCR),
			  (__raw_readw(PORT_PRCR) >> 10) & 3, __raw_readb(PORT_PORTR),
			  !!(__raw_readb(PORT_PORTR) & PEN_BIT),
			  __raw_readb(IIC_ICCR), __raw_readb(IIC_ICSR), __raw_readb(IIC_ICIC),
			  __raw_readb(IIC_ICCL), __raw_readb(IIC_ICCH));
}
static DEVICE_ATTR_RO(regs);

static struct attribute *dp6_touch_attrs[] = {
	&dev_attr_raw.attr,
	&dev_attr_regs.attr,
	&dev_attr_i2c_test.attr,
	NULL
};
ATTRIBUTE_GROUPS(dp6_touch);

/* ------------------------------------------------------------------ */
/* probe                                                                */
/* ------------------------------------------------------------------ */

static void dp6_touch_stop(void *data)
{
	struct dp6_touch *dt = data;

	cancel_delayed_work_sync(&dt->work);
	if (dt->clk)
		clk_disable_unprepare(dt->clk);
}

static int dp6_touch_probe(struct platform_device *pdev)
{
	struct dp6_touch *dt;
	struct input_dev *input;
	int ret;

	dt = devm_kzalloc(&pdev->dev, sizeof(*dt), GFP_KERNEL);
	if (!dt)
		return -ENOMEM;
	input = devm_input_allocate_device(&pdev->dev);
	if (!input)
		return -ENOMEM;
	dt->input = input;
	dt->last_x = -1;
	dt->last_y = -1;
	mutex_init(&dt->lock);
	platform_set_drvdata(pdev, dt);

	if (shift > 4)
		shift = 4;

	/*
	 * IIC0 のクロックを clk フレームワーク側にも「使用中」として登録しておく。
	 * 無ければ(名前が違えば)直接 MSTPCR2 を触るだけにして、ペン接触時に毎回確認する。
	 */
	dt->clk = clk_get(NULL, "i2c0");
	if (IS_ERR(dt->clk))
		dt->clk = NULL;
	else if (clk_prepare_enable(dt->clk)) {
		clk_put(dt->clk);
		dt->clk = NULL;
	}

	if (dp6_touch_iic_power())
		msleep(100);			/* ROM 0x432e8 も待つ */
	dp6_touch_pen_pin();
	msleep(30);				/* ROM 0x97374: ピンが落ち着くまで */

	input->name = "DP6 touchscreen";
	input->phys = "dp6-touch/input0";
	input->id.bustype = BUS_HOST;
	input_set_abs_params(input, ABS_X, 0, TOUCH_RAW_MAX >> shift, 0, 0);
	input_set_abs_params(input, ABS_Y, 0, TOUCH_RAW_MAX >> shift, 0, 0);
	input_set_capability(input, EV_KEY, BTN_TOUCH);

	INIT_DELAYED_WORK(&dt->work, dp6_touch_work);
	ret = devm_add_action_or_reset(&pdev->dev, dp6_touch_stop, dt);
	if (ret)
		return ret;

	ret = input_register_device(input);
	if (ret)
		return ret;

	schedule_delayed_work(&dt->work, dp6_touch_delay(idle_ms));
	dev_info(&pdev->dev, "touch panel ready (I2C 0x48, pen=PORTR.5, idle %u ms / active %u ms)\n",
		 idle_ms, poll_ms);
	return 0;
}

static struct platform_driver dp6_touch_driver = {
	.probe	= dp6_touch_probe,
	.driver	= {
		.name		= "dp6-touch",
		.dev_groups	= dp6_touch_groups,
	},
};

static int __init dp6_touch_init(void)
{
	struct platform_device *pdev;
	int ret;

	ret = platform_driver_register(&dp6_touch_driver);
	if (ret)
		return ret;
	pdev = platform_device_register_simple("dp6-touch", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&dp6_touch_driver);
		return PTR_ERR(pdev);
	}
	return 0;
}
device_initcall(dp6_touch_init);

MODULE_DESCRIPTION("CASIO EX-word DP6 I2C touch panel");
MODULE_LICENSE("GPL");
