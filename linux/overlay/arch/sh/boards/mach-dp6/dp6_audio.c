// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 (XD-D4800): オーディオの立ち上げ用ドライバ
 *
 * ファームウェア ROM の解析結果を再現する:
 *   1. クロック有効化       ROM 0x73e46: FCLKACR/SPUCLKCR の bit8、MSTPCR2 の bit9 を下げる
 *   2. FSI の初期化         ROM 0x73e7e: SH7724 の FSI (0xfe3c0000)。24bit PCM、マスター、256fs/64fs
 *   3. コーデック電源       ROM 0x34e64: PCDR bit1 と 0xa4050162 bit0 を立てる
 *   4. コーデック初期化     ROM 0x34e96: IIC0 のスレーブ 0x24 (AK464x 系のレジスタ配置) へ 52 回の書き込み
 *   5. 終了                 ROM 0x34e78: 5 回の書き込みの後、電源ビットを落とし、クロックを止める
 *
 * FSI は CPU からの PIO で FIFO に詰める。割り込み番号が未確認のため割り込みは使わず、
 * カーネルスレッドが 0.5〜1ms ごとに FIFO を満杯近くまで補充する。ユーザー空間の read() が
 * SD カードで詰まっても FIFO を枯らさないよう、write() は 256KiB のリングバッファに積むだけ
 * にしてすぐ戻る (これが「ガビガビ」= FIFO アンダーランの対策)。データが尽きたら
 * 残りを無音で埋めるので、最後のサンプルの繰り返しによるノイズも出ない。
 * フィーダースレッドは SCHED_FIFO 優先度 1 で動作し、シングルコアでも猶予を確保する。
 *
 *   /dev/dp6audio   S16_LE・ステレオの生 PCM を write する (cat tone440.raw > /dev/dp6audio)
 *   /proc/dp6audio  read: レジスタとエラー回数のダンプ。write: "tone [周期数]" / "init" / "off"
 *
 * サンプリング周波数は CPG (FCLKACR) と FSI 内部分周で決まる。FCLKACR のリセット値
 * (0x3f = PLL/3 を 64 分周) を明示的に書く。FSICKA が 2.048MHz なら 256fs で 8kHz。
 * コーデック側は BICK (64fs) を PLL の基準にするスレーブ設定 (ROM の reg 0x04/0x05)。
 */
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include "dp6.h"

/* CPG (P2 アドレスで直接アクセスする。既存コードと同じ流儀) */
#define CPG_FCLKACR	((void __iomem *)0xa4150008UL)
#define CPG_MSTPCR2	((void __iomem *)0xa4150038UL)
#define CPG_SPUCLKCR	((void __iomem *)0xa415003cUL)
#define CPG_STP_BIT	BIT(8)		/* FCLKACR / SPUCLKCR: 1 = 停止 */
#define MSTP_SPU	BIT(9)		/* MSTPCR2: 1 = 停止 (SPU2 / FSI のバスブリッジ) */

/* FCLKACR: SRC=00 (PLL/3), DIV=46 (/47)。実測 442 Hz ≒ 8036 Hz でほぼ合致。 */
#define FCLKACR_DEFAULT	0x0000002eUL

/* コーデックの電源関連ピン (ROM 0x34e64 / 0x34e78) */
#define PORT_CODEC_A	((void __iomem *)0xa4050124UL)	/* bit1 */
#define PORT_CODEC_B	((void __iomem *)0xa4050162UL)	/* bit0 */
#define PORT_CODEC_A_BIT	BIT(1)
#define PORT_CODEC_B_BIT	BIT(0)

/* FSI (SH7724 と同じレジスタ配置。ポート A を使う) */
#define FSI_BASE	0xfe3c0000UL
#define FSI_DO_FMT	0x0000
#define FSI_DOFF_CTL	0x0004
#define FSI_DOFF_ST	0x0008
#define FSI_DI_FMT	0x000c
#define FSI_CKG1	0x0018
#define FSI_CKG2	0x001c
#define FSI_DODT	0x0024
#define FSI_CLK_RST	0x0210
#define FSI_SOFT_RST	0x0214
#define FSI_FIFO_SZ	0x0218

#define FSI_IRQ_HALF	0x00100000
#define FSI_FIFO_CLR	0x00000001
#define FSI_ERR_OVER	0x00000010
#define FSI_ERR_UNDER	0x00000001
#define FSI_LEVEL_MASK	0x1ff

/* コーデック: IIC0 のスレーブ (R/W ビット込み) */
#define CODEC_SLAVE	0x24

/*
 * リングバッファと補充スレッド。
 * 8kHz ステレオ S16 なら 256KiB = 約 32 秒。シングルコアで cat が詰まっても
 * FIFO を枯らさないための余裕。
 */
#define DP6A_RING_BYTES	262144u
#define DP6A_RING_MASK	(DP6A_RING_BYTES - 1)
#define DP6A_FEED_FRAMES 128u

static bool hp;
module_param(hp, bool, 0644);
MODULE_PARM_DESC(hp, "use the headphone init table (SG_SL1 = 0x21) instead of the speaker one (0xb1)");

static bool gpio = true;
module_param(gpio, bool, 0644);
MODULE_PARM_DESC(gpio, "drive the codec power pins like the firmware (ROM 0x34e64)");

static uint tone_amp = 0x1000;
module_param(tone_amp, uint, 0644);
MODULE_PARM_DESC(tone_amp, "amplitude of the test tone (0..0x7fff)");

/*
 * ROM 0x159cac / 0x159d14 の 52 ワード表のうち、2 つの表で共通の先頭 51 組。
 * 各ワードは { 2bit | 1bit(未使用) | 5bit レジスタ | 8bit 値 }:
 * reg = ((w >> 9) & 0x60) | ((w >> 8) & 0x1f)、val = w & 0xff。
 * 最後の 1 組 (reg 0x02) だけ表ごとに違う: 0xb1 (ROM 0x159cac) / 0x21 (ROM 0x159d14)。
 * レジスタが 0x4f まであるので AK464x 系でも EQ 付きの AK4646/4648 系に一致する。
 */
static const u8 codec_init[][2] = {
	{ 0x04, 0x32 }, { 0x05, 0x04 }, { 0x00, 0x40 }, { 0x01, 0x01 },
	{ 0x02, 0x21 }, { 0x06, 0x10 }, { 0x0a, 0xa9 }, { 0x0b, 0x2a },
	{ 0x07, 0xcd }, { 0x03, 0x42 }, { 0x1c, 0xf0 }, { 0x1d, 0x1f },
	{ 0x1e, 0xe0 }, { 0x1f, 0x1f }, { 0x2c, 0xb4 }, { 0x2d, 0x1f },
	{ 0x2e, 0x67 }, { 0x2f, 0x1f }, { 0x32, 0x9c }, { 0x33, 0xfc },
	{ 0x34, 0x38 }, { 0x35, 0x39 }, { 0x36, 0xc6 }, { 0x37, 0xe6 },
	{ 0x38, 0x32 }, { 0x39, 0x06 }, { 0x3a, 0xe9 }, { 0x3b, 0x2a },
	{ 0x3c, 0x64 }, { 0x3d, 0xec }, { 0x3e, 0x00 }, { 0x3f, 0x00 },
	{ 0x40, 0x8b }, { 0x41, 0x2b }, { 0x42, 0x6b }, { 0x43, 0xe2 },
	{ 0x44, 0x00 }, { 0x45, 0x00 }, { 0x46, 0x91 }, { 0x47, 0x17 },
	{ 0x48, 0x6b }, { 0x49, 0xe2 }, { 0x4a, 0x00 }, { 0x4b, 0x00 },
	{ 0x4c, 0x00 }, { 0x4d, 0x00 }, { 0x4e, 0x6b }, { 0x4f, 0xe2 },
	{ 0x11, 0x30 }, { 0x30, 0x1f }, { 0x00, 0xd4 },
};

/* ROM 0x159d7c (5 ワード): 終了手順 */
static const u8 codec_off[][2] = {
	{ 0x02, 0x21 }, { 0x02, 0x01 }, { 0x00, 0x40 }, { 0x01, 0x00 }, { 0x00, 0x00 },
};

static DEFINE_MUTEX(dp6a_lock);
static bool hw_up;
static bool dev_busy;
static unsigned int fifo_frames;	/* FIFO に入るフレーム数 (ステレオ) */

/* write() -> リングバッファ -> 補充スレッド -> FSI FIFO */
static u8 *dp6a_ring;
static u32 dp6a_head;			/* 生産者 (write) が進める */
static u32 dp6a_tail;			/* 消費者 (補充スレッド) が進める */
static DEFINE_SPINLOCK(dp6a_ring_lock);
static wait_queue_head_t dp6a_ring_wq;
static struct task_struct *dp6a_thread;
static bool dp6a_draining;		/* close 中: 無音の補充を止める */
static unsigned int dp6a_under;		/* FIFO アンダーラン回数 */
static unsigned int dp6a_over;		/* FIFO オーバーラン回数 */

/* forward declarations for param callback */
static int dp6a_up(void);
static void dp6a_down(void);

/* fclkacr のランタイム変更用コールバック */
static int dp6a_set_fclkacr(const char *val, const struct kernel_param *kp)
{
	unsigned int v;
	int ret = kstrtouint(val, 0, &v);
	if (ret)
		return ret;
	if (v > 0xffffffff)
		return -EINVAL;

	mutex_lock(&dp6a_lock);
	*(unsigned int *)kp->arg = v;
	if (hw_up) {
		/* 再初期化: down -> up */
		dp6a_down();
		dp6a_up();
	}
	mutex_unlock(&dp6a_lock);
	return 0;
}

static const struct kernel_param_ops dp6a_fclkacr_ops = {
	.set = dp6a_set_fclkacr,
	.get = param_get_uint,
};

static uint fclkacr = FCLKACR_DEFAULT;
module_param_cb(fclkacr, &dp6a_fclkacr_ops, &fclkacr, 0644);
MODULE_PARM_DESC(fclkacr, "FCLKACR value (SRC|DIV). Change at runtime to reinit clock. Default 0x2e (DIV=46)");

/* 音量シフト (0=そのまま, 1=1/2, 2=1/4... 15=1/32768)。全 PCM に適用。 */
static uint volume_shift = 1;	/* デフォルト 1/2 (-6 dB) */
module_param(volume_shift, uint, 0644);
MODULE_PARM_DESC(volume_shift, "Right-shift all PCM samples (0..15). Default 1 = -6 dB");

static inline u32 fsi_r(u32 off)
{
	return __raw_readl((void __iomem *)(FSI_BASE + off));
}

static inline void fsi_w(u32 off, u32 val)
{
	__raw_writel(val, (void __iomem *)(FSI_BASE + off));
}

/* 16bit サンプルを 24bit バスの MSB 側に置く (PCM/左詰め, fsi_pio_push16 と同じ) */
static inline void dp6a_dodt(u16 l, u16 r)
{
	s16 sl = (s16)l, sr = (s16)r;
	unsigned int sh = min_t(unsigned int, volume_shift, 15);

	if (sh) {
		sl >>= sh;
		sr >>= sh;
	}
	if (volume_shift >= 16)
		sl = sr = 0;

	fsi_w(FSI_DODT, (u32)(u16)sl << 8);
	fsi_w(FSI_DODT, (u32)(u16)sr << 8);
}

static void dp6a_rmw8(void __iomem *reg, u8 clear, u8 set)
{
	unsigned long flags;

	local_irq_save(flags);
	__raw_writeb((__raw_readb(reg) & ~clear) | set, reg);
	local_irq_restore(flags);
}

/* FIFO に残せるフレーム数の上限。数フレームの余裕を残してオーバーランを避ける。 */
static unsigned int dp6a_fifo_limit(void)
{
	return fifo_frames > 4 ? fifo_frames - 4 : fifo_frames;
}

/* OF/UF は 0 を書くと履歴が消える。回数を数えておく。 */
static void dp6a_check_errors(void)
{
	u32 st = fsi_r(FSI_DOFF_ST);

	if (!(st & (FSI_ERR_OVER | FSI_ERR_UNDER)))
		return;
	if (st & FSI_ERR_OVER)
		dp6a_over++;
	if (st & FSI_ERR_UNDER)
		dp6a_under++;
	fsi_w(FSI_DOFF_ST, 0);
}

/* ROM 0x73e46 (on) / 0x73e60 (off) */
static void dp6a_clock(bool on)
{
	unsigned long flags;

	local_irq_save(flags);
	if (on) {
		if (fclkacr)
			__raw_writel(fclkacr, CPG_FCLKACR);
		__raw_writel(__raw_readl(CPG_FCLKACR) & ~CPG_STP_BIT, CPG_FCLKACR);
		__raw_writel(__raw_readl(CPG_SPUCLKCR) & ~CPG_STP_BIT, CPG_SPUCLKCR);
		__raw_writel(__raw_readl(CPG_MSTPCR2) & ~MSTP_SPU, CPG_MSTPCR2);
	} else {
		__raw_writel(__raw_readl(CPG_MSTPCR2) | MSTP_SPU, CPG_MSTPCR2);
		__raw_writel(__raw_readl(CPG_FCLKACR) | CPG_STP_BIT, CPG_FCLKACR);
		__raw_writel(__raw_readl(CPG_SPUCLKCR) | CPG_STP_BIT, CPG_SPUCLKCR);
	}
	local_irq_restore(flags);
}

/* ROM 0x73e7e。最後は CLK_RST=0 のままにして、FIFO を埋めてから開始する。 */
static void dp6a_fsi_init(void)
{
	fsi_w(FSI_CLK_RST, 1);
	msleep(1);
	fsi_w(FSI_SOFT_RST, 0x11);
	msleep(1);
	fsi_w(FSI_SOFT_RST, 0x111);
	fsi_w(FSI_SOFT_RST, 0x110);
	msleep(1);
	fsi_w(FSI_SOFT_RST, 0x111);
	msleep(1);
	fsi_w(FSI_DO_FMT, 0x20);	/* 24bit, PCM (左詰め) */
	fsi_w(FSI_DI_FMT, 0x20);
	fsi_w(FSI_CKG1, 0x1111);	/* ACKMD = 256fs, BPFMD = 64fs, 入出力ともマスター */
	fsi_w(FSI_CKG2, 0x1100);	/* ROM と同じマスタークロック反転 */
	fsi_w(FSI_CLK_RST, 0);		/* まだ動作開始しない */
	msleep(1);
}

/*
 * FIFO をクリアし、無音で埋めてからクロックを開始する。
 * 起動直後のアンダーラン (先頭のノイズ) を防ぐ。
 */
static void dp6a_fsi_play_prepare(void)
{
	unsigned int shift = fsi_r(FSI_FIFO_SZ) & 0x7;
	unsigned int i;

	fifo_frames = (256U << shift) / 2;	/* ステレオ */

	fsi_w(FSI_DOFF_CTL, FSI_IRQ_HALF);
	fsi_w(FSI_DOFF_CTL, FSI_IRQ_HALF | FSI_FIFO_CLR);

	for (i = 0; i < fifo_frames; i++)
		dp6a_dodt(0, 0);

	fsi_w(FSI_CLK_RST, 1);

	/* PLL ロック (数 ms) と DAC の初期化 (67/fs) を待つ */
	msleep(30);
}

static int dp6a_codec_seq(const u8 (*tbl)[2], int n)
{
	int i, ret;

	for (i = 0; i < n; i++) {
		ret = dp6_iic_write_reg(CODEC_SLAVE, tbl[i][0], tbl[i][1]);
		if (ret) {
			pr_err("dp6_audio: codec write reg 0x%02x failed (%d)\n", tbl[i][0], ret);
			return ret;
		}
	}
	return 0;
}

static void dp6a_power_pins(bool on)
{
	if (!gpio)
		return;
	if (on) {
		dp6a_rmw8(PORT_CODEC_A, 0, PORT_CODEC_A_BIT);
		dp6a_rmw8(PORT_CODEC_B, 0, PORT_CODEC_B_BIT);
	} else {
		dp6a_rmw8(PORT_CODEC_A, PORT_CODEC_A_BIT, 0);
		dp6a_rmw8(PORT_CODEC_B, PORT_CODEC_B_BIT, 0);
	}
}

/* dp6a_lock を持って呼ぶ */
static int dp6a_up(void)
{
	int ret;

	if (hw_up)
		return 0;

	dp6a_clock(true);
	dp6a_fsi_init();
	dp6a_power_pins(true);
	msleep(1);

	ret = dp6a_codec_seq(codec_init, ARRAY_SIZE(codec_init));
	if (!ret)
		ret = dp6_iic_write_reg(CODEC_SLAVE, 0x02, hp ? 0x21 : 0xb1);
	if (ret) {
		dp6a_power_pins(false);
		fsi_w(FSI_CLK_RST, 0);
		dp6a_clock(false);
		return ret;
	}

	dp6a_fsi_play_prepare();
	hw_up = true;
	pr_info("dp6_audio: up (%s table, FIFO %u frames)\n", hp ? "headphone" : "speaker",
		fifo_frames);
	return 0;
}

/* FIFO が空になるのを待つ。dp6a_lock を持って呼ぶ */
static void dp6a_drain(void)
{
	unsigned long end = jiffies + HZ;

	while (((fsi_r(FSI_DOFF_ST) >> 8) & FSI_LEVEL_MASK) && time_before(jiffies, end))
		usleep_range(500, 1000);
	msleep(20);
}

/* dp6a_lock を持って呼ぶ */
static void dp6a_down(void)
{
	if (!hw_up)
		return;

	(void)dp6a_codec_seq(codec_off, ARRAY_SIZE(codec_off));
	dp6a_power_pins(false);
	fsi_w(FSI_CLK_RST, 0);
	dp6a_clock(false);
	hw_up = false;
	pr_info("dp6_audio: down (under %u, over %u)\n", dp6a_under, dp6a_over);
}

/*
 * ステレオ(S16)のフレームを FIFO へ詰める。tone と非常用 (リングを使わない経路)。
 * 24bit バスの MSB 側に置くので 16bit 値を 8bit 左シフトして DODT へ書く。
 */
static int dp6a_push(const u16 *pcm, unsigned int frames)
{
	unsigned long deadline = jiffies + 2 * HZ;
	unsigned int limit = dp6a_fifo_limit();

	while (frames) {
		unsigned int level = (fsi_r(FSI_DOFF_ST) >> 8) & FSI_LEVEL_MASK;
		unsigned int space = limit > level ? limit - level : 0;
		unsigned int n = min(space, frames);

		if (!n) {
			if (time_after(jiffies, deadline)) {
				pr_err("dp6_audio: FIFO does not drain (DOFF_ST 0x%08x)\n",
				       fsi_r(FSI_DOFF_ST));
				return -EIO;
			}
			usleep_range(300, 600);
			continue;
		}
		deadline = jiffies + 2 * HZ;
		frames -= n;
		while (n--) {
			dp6a_dodt(pcm[0], pcm[1]);
			pcm += 2;
		}
	}
	dp6a_check_errors();
	return 0;
}

/* ------------------------------------------------------------------ */
/* リングバッファ <-> FSI FIFO                                          */
/* ------------------------------------------------------------------ */

static u32 dp6a_ring_used(void)
{
	unsigned long flags;
	u32 used;

	spin_lock_irqsave(&dp6a_ring_lock, flags);
	used = dp6a_head - dp6a_tail;
	spin_unlock_irqrestore(&dp6a_ring_lock, flags);
	return used;
}

/* dp6a_lock を持って呼ぶ */
static void dp6a_feed_once(void)
{
	unsigned int level, space, n, i;
	unsigned int bytes, pos, first, fill;
	u32 used;
	u8 tmp[DP6A_FEED_FRAMES * 4];
	unsigned long flags;

	if (!hw_up)
		return;

	level = (fsi_r(FSI_DOFF_ST) >> 8) & FSI_LEVEL_MASK;
	space = dp6a_fifo_limit();
	if (space <= level) {
		dp6a_check_errors();
		return;
	}
	space -= level;

	spin_lock_irqsave(&dp6a_ring_lock, flags);
	n = (dp6a_head - dp6a_tail) / 4;
	if (n > space)
		n = space;
	if (n > DP6A_FEED_FRAMES)
		n = DP6A_FEED_FRAMES;
	bytes = n * 4;
	if (bytes) {
		pos = dp6a_tail & DP6A_RING_MASK;
		first = min_t(unsigned int, bytes, DP6A_RING_BYTES - pos);
		memcpy(tmp, dp6a_ring + pos, first);
		if (bytes > first)
			memcpy(tmp + first, dp6a_ring, bytes - first);
		dp6a_tail += bytes;
	}
	spin_unlock_irqrestore(&dp6a_ring_lock, flags);

	if (bytes) {
		wake_up_interruptible(&dp6a_ring_wq);
		for (i = 0; i < n; i++) {
			u16 l = tmp[4 * i] | (tmp[4 * i + 1] << 8);
			u16 r = tmp[4 * i + 2] | (tmp[4 * i + 3] << 8);

			dp6a_dodt(l, r);
		}
	}

	/*
	 * データが尽きたら残りの空間を無音で埋める。FIFO を空にして
	 * アンダーランさせると、最後のサンプルが繰り返されて「プチッ」と
	 * 鳴るため。無音の補充は消費ぶん (毎回 10 数フレーム) だけで済む。
	 */
	spin_lock_irqsave(&dp6a_ring_lock, flags);
	used = dp6a_head - dp6a_tail;
	spin_unlock_irqrestore(&dp6a_ring_lock, flags);
	if (!used && !dp6a_draining) {
		fill = space - n;
		for (i = 0; i < fill; i++)
			dp6a_dodt(0, 0);
	}
	dp6a_check_errors();
}

static int dp6a_feeder(void *arg)
{
	/* リアルタイム優先度で動かす (SCHED_FIFO, prio=1) */
	struct sched_param param = { .sched_priority = 1 };
	sched_setscheduler(current, SCHED_FIFO, &param);

	while (!kthread_should_stop()) {
		mutex_lock(&dp6a_lock);
		dp6a_feed_once();
		mutex_unlock(&dp6a_lock);
		usleep_range(500, 1000);
	}
	return 0;
}

static ssize_t dp6a_enqueue(const char __user *ubuf, size_t count)
{
	size_t done = 0;

	while (done < count) {
		unsigned long flags;
		u32 space, n, pos;

		spin_lock_irqsave(&dp6a_ring_lock, flags);
		space = DP6A_RING_BYTES - (dp6a_head - dp6a_tail);
		pos = dp6a_head & DP6A_RING_MASK;
		spin_unlock_irqrestore(&dp6a_ring_lock, flags);

		if (!space) {
			int ret;

			if (done)
				return done;
			ret = wait_event_interruptible(dp6a_ring_wq,
					dp6a_head - dp6a_tail < DP6A_RING_BYTES);
			if (ret)
				return ret;
			continue;
		}

		n = min_t(size_t, space, count - done);
		/* 1 回の copy_from_user がリングの末尾をまたがないようにする */
		n = min_t(u32, n, DP6A_RING_BYTES - pos);
		if (copy_from_user(dp6a_ring + pos, ubuf + done, n))
			return done ? done : -EFAULT;

		/* データを書いてから head を進める (消費者が先に読まないように) */
		smp_wmb();
		spin_lock_irqsave(&dp6a_ring_lock, flags);
		dp6a_head += n;
		spin_unlock_irqrestore(&dp6a_ring_lock, flags);

		done += n;
	}
	return done;
}

/* ------------------------------------------------------------------ */
/* /dev/dp6audio                                                       */
/* ------------------------------------------------------------------ */

static int dp6a_open(struct inode *inode, struct file *file)
{
	int ret = 0;

	mutex_lock(&dp6a_lock);
	if (dev_busy)
		ret = -EBUSY;
	else
		dev_busy = true;
	mutex_unlock(&dp6a_lock);
	return ret;
}

static int dp6a_release(struct inode *inode, struct file *file)
{
	unsigned long end = jiffies + 10 * HZ;

	/* 無音の補充を止めて、残りのデータを鳴らし切ってから停止する */
	mutex_lock(&dp6a_lock);
	dp6a_draining = true;
	mutex_unlock(&dp6a_lock);

	while (time_before(jiffies, end)) {
		bool empty;

		mutex_lock(&dp6a_lock);
		if (!hw_up)
			empty = true;
		else
			empty = dp6a_ring_used() == 0 &&
				(((fsi_r(FSI_DOFF_ST) >> 8) & FSI_LEVEL_MASK) == 0);
		mutex_unlock(&dp6a_lock);
		if (empty)
			break;
		msleep(5);
	}

	mutex_lock(&dp6a_lock);
	if (hw_up)
		dp6a_down();
	spin_lock_irq(&dp6a_ring_lock);
	dp6a_head = dp6a_tail = 0;
	spin_unlock_irq(&dp6a_ring_lock);
	dp6a_draining = false;
	dev_busy = false;
	mutex_unlock(&dp6a_lock);
	return 0;
}

static ssize_t dp6a_write(struct file *file, const char __user *ubuf, size_t count,
			  loff_t *ppos)
{
	size_t usable = count & ~3UL;	/* 4 バイト (S16 ステレオ 1 フレーム) 単位 */
	int ret;

	mutex_lock(&dp6a_lock);
	ret = dp6a_up();
	mutex_unlock(&dp6a_lock);
	if (ret)
		return ret;

	if (!usable)
		return count;

	return dp6a_enqueue(ubuf, usable);
}

static const struct file_operations dp6a_fops = {
	.owner		= THIS_MODULE,
	.open		= dp6a_open,
	.release	= dp6a_release,
	.write		= dp6a_write,
	.llseek		= noop_llseek,
};

static struct miscdevice dp6a_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "dp6audio",
	.fops	= &dp6a_fops,
};

/* ------------------------------------------------------------------ */
/* /proc/dp6audio                                                      */
/* ------------------------------------------------------------------ */

static int dp6a_proc_show(struct seq_file *m, void *v)
{
	mutex_lock(&dp6a_lock);
	seq_printf(m, "state: %s\n", hw_up ? "up" : "down");
	seq_printf(m, "FCLKACR  %08x (CKSTP=%u SRC=%u DIV=%u)\n",
		   __raw_readl(CPG_FCLKACR),
		   !!(__raw_readl(CPG_FCLKACR) & CPG_STP_BIT),
		   (__raw_readl(CPG_FCLKACR) >> 6) & 0x3,
		   __raw_readl(CPG_FCLKACR) & 0x3f);
	seq_printf(m, "SPUCLKCR %08x\n", __raw_readl(CPG_SPUCLKCR));
	seq_printf(m, "MSTPCR2  %08x (SPU stop bit9 = %u)\n", __raw_readl(CPG_MSTPCR2),
		   !!(__raw_readl(CPG_MSTPCR2) & MSTP_SPU));
	seq_printf(m, "PCDR     %02x  (+0x162: %02x)\n", __raw_readb(PORT_CODEC_A),
		   __raw_readb(PORT_CODEC_B));
	seq_printf(m, "fifo     %u frames (limit %u), ring %u/%u bytes\n",
		   fifo_frames, dp6a_fifo_limit(), dp6a_ring_used(), DP6A_RING_BYTES);
	seq_printf(m, "errors   under %u, over %u\n", dp6a_under, dp6a_over);
	/* クロックが止まっている間の FSI アクセスはバスを固めるおそれがあるので読まない */
	if (hw_up) {
		seq_printf(m, "FSI DO_FMT   %08x\n", fsi_r(FSI_DO_FMT));
		seq_printf(m, "FSI CKG1     %08x\n", fsi_r(FSI_CKG1));
		seq_printf(m, "FSI CKG2     %08x\n", fsi_r(FSI_CKG2));
		seq_printf(m, "FSI DOFF_CTL %08x\n", fsi_r(FSI_DOFF_CTL));
		seq_printf(m, "FSI DOFF_ST  %08x (level %u frames, err under=%u over=%u)\n",
			   fsi_r(FSI_DOFF_ST), (fsi_r(FSI_DOFF_ST) >> 8) & FSI_LEVEL_MASK,
			   !!(fsi_r(FSI_DOFF_ST) & FSI_ERR_UNDER),
			   !!(fsi_r(FSI_DOFF_ST) & FSI_ERR_OVER));
		seq_printf(m, "FSI FIFO_SZ  %08x\n", fsi_r(FSI_FIFO_SZ));
	}
	mutex_unlock(&dp6a_lock);
	return 0;
}

static int dp6a_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, dp6a_proc_show, NULL);
}

/* 矩形波 (1 周期 32 フレーム) を cycles 周期ぶん鳴らす */
static int dp6a_tone(unsigned int cycles)
{
	u16 period[64];
	u16 amp = min_t(uint, tone_amp, 0x7fff);
	unsigned int i;
	int ret = 0;

	for (i = 0; i < 32; i++) {
		u16 v = i < 16 ? amp : (u16)-amp;

		period[2 * i] = v;
		period[2 * i + 1] = v;
	}

	mutex_lock(&dp6a_lock);
	ret = dp6a_up();
	while (!ret && cycles--)
		ret = dp6a_push(period, 32);
	if (!ret) {
		dp6a_draining = true;
		dp6a_drain();
		dp6a_down();
		dp6a_draining = false;
	}
	mutex_unlock(&dp6a_lock);
	return ret;
}

static ssize_t dp6a_proc_write(struct file *file, const char __user *ubuf, size_t count,
			       loff_t *ppos)
{
	char cmd[32];
	unsigned int n;
	int ret = 0;

	if (!count || count >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, count))
		return -EFAULT;
	cmd[count] = '\0';
	strim(cmd);

	if (!strncmp(cmd, "tone", 4)) {
		n = 2000;
		if (cmd[4] == ' ' && kstrtouint(strim(cmd + 5), 0, &n))
			return -EINVAL;
		ret = dp6a_tone(n);
	} else if (!strncmp(cmd, "rate", 4)) {
		if (cmd[4] != ' ' || kstrtouint(strim(cmd + 5), 0, &n))
			return -EINVAL;
		mutex_lock(&dp6a_lock);
		fclkacr = n;
		if (hw_up) {
			dp6a_down();
			ret = dp6a_up();
		}
		mutex_unlock(&dp6a_lock);
	} else if (!strcmp(cmd, "init")) {
		mutex_lock(&dp6a_lock);
		ret = dp6a_up();
		mutex_unlock(&dp6a_lock);
	} else if (!strcmp(cmd, "off")) {
		mutex_lock(&dp6a_lock);
		dp6a_down();
		mutex_unlock(&dp6a_lock);
	} else {
		return -EINVAL;
	}
	return ret ? ret : (ssize_t)count;
}

static const struct proc_ops dp6a_proc_ops = {
	.proc_open	= dp6a_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
	.proc_write	= dp6a_proc_write,
};

static int __init dp6_audio_init(void)
{
	int ret;

	init_waitqueue_head(&dp6a_ring_wq);
	dp6a_ring = kmalloc(DP6A_RING_BYTES, GFP_KERNEL);
	if (!dp6a_ring)
		return -ENOMEM;

	ret = misc_register(&dp6a_misc);
	if (ret) {
		kfree(dp6a_ring);
		dp6a_ring = NULL;
		return ret;
	}
	if (!proc_create("dp6audio", 0644, NULL, &dp6a_proc_ops))
		pr_warn("dp6_audio: /proc/dp6audio not created\n");

	dp6a_thread = kthread_run(dp6a_feeder, NULL, "dp6audio");
	if (IS_ERR(dp6a_thread)) {
		pr_err("dp6_audio: cannot start feeder thread\n");
		remove_proc_entry("dp6audio", NULL);
		misc_deregister(&dp6a_misc);
		kfree(dp6a_ring);
		dp6a_ring = NULL;
		return PTR_ERR(dp6a_thread);
	}
	return 0;
}
device_initcall(dp6_audio_init);

static void __exit dp6_audio_exit(void)
{
	if (dp6a_thread)
		kthread_stop(dp6a_thread);
	remove_proc_entry("dp6audio", NULL);
	misc_deregister(&dp6a_misc);
	kfree(dp6a_ring);
}
module_exit(dp6_audio_exit);

MODULE_DESCRIPTION("CASIO EX-word DP6 audio bring-up (FSI + codec)");
MODULE_LICENSE("GPL");
