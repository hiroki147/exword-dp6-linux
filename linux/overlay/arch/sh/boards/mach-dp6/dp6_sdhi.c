// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 (XD-D4800) SD card host driver.
 *
 * The DP6 has a Renesas SDHI block at 0xA4CF0000 (16-bit registers) and the
 * firmware drives it entirely by polling: the 16 MB ROM dump has no SDHI
 * interrupt setup at all.  The register layout and the command/data sequences
 * below were taken from that firmware (ROM00.BIN 0xC6F0..0xD040) and from a
 * polled SDHI driver for a sibling SH-4A EX-word model.
 *
 * The controller auto-detects the response type and the presence of a data
 * phase from the command index, so the command register gets the plain index
 * (0..63) exactly like the firmware writes it.  Short responses arrive in
 * RESP0/RESP1 (low half first); a 136-bit R2 response occupies RESP0..RESP7.
 *
 * The MMC core does the card identification (CMD0/CMD8/ACMD41/CMD2/CMD3/CMD7/
 * CMD16/ACMD6).  This driver only implements the command and PIO data phases.
 * The bus starts at 1 bit; after the core sends ACMD6 it switches SD_OPTION
 * bit 15 off for 4-bit transfers.
 */
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/mmc/core.h>
#include <linux/mmc/host.h>
#include <linux/mutex.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include "dp6.h"

/* ------------------------------------------------------------------ */
/* SDHI registers (16 bit, P2 address)                                 */
/* ------------------------------------------------------------------ */
#define DP6_SDHI_BASE		0xa4cf0000UL

#define SDHI_CMD		0x00
#define SDHI_ARG0		0x04	/* argument bits [15:0]  */
#define SDHI_ARG1		0x06	/* argument bits [31:16] */
#define SDHI_STOP		0x08
#define SDHI_SECCNT		0x0a
#define SDHI_RESP		0x0c	/* eight halfwords, RESP0..RESP7 */
#define SDHI_INFO1		0x1c
#define SDHI_INFO2		0x1e
#define SDHI_INFO1_MASK		0x20
#define SDHI_INFO2_MASK		0x22
#define SDHI_CLK_CTL		0x24
#define SDHI_SIZE		0x26
#define SDHI_OPTION		0x28
#define SDHI_ERR_STS1		0x2c
#define SDHI_ERR_STS2		0x2e
#define SDHI_BUF0		0x30
#define SDHI_EXTMODE		0xd8
#define SDHI_SOFT_RST		0xe0
#define SDHI_VERSION		0xe2
#define SDHI_EXT_SWAP		0xf0

/* INFO1 */
#define INFO1_CMD_RESP_END	BIT(0)
#define INFO1_DATA_END		BIT(2)
#define INFO1_CARD_PRESENT	BIT(5)

/* INFO2 */
#define INFO2_CMD_IDX_ERR	BIT(0)
#define INFO2_CRC_ERR		BIT(1)
#define INFO2_DATA_TIMEOUT	BIT(2)
#define INFO2_RESP_TIMEOUT	BIT(6)
#define INFO2_DAT0		BIT(7)
#define INFO2_BRE		BIT(8)
#define INFO2_BWE		BIT(9)
#define INFO2_CBSY		BIT(14)

#define INFO1_CLEAR		0xfffa
#define INFO2_CLEAR		0xff80

/* SD_OPTION: bit 15 = 1 selects a 1-bit data bus (0 selects 4 bit) */
#define OPTION_BUS_WIDTH1	BIT(15)
#define OPTION_BASE		0x40e0

#define CLK_CTL_SCLKEN		BIT(8)
#define CLK_CTL_DIV_MASK	0xff

#define STOP_SEC		BIT(8)	/* auto CMD12 after SECCNT blocks */

/* Board wiring */
#define DP6_PDCR		0xa4050106UL
#define DP6_PLCR		0xa4050114UL
#define DP6_PFDR		0xa405012aUL
#define DP6_HIZCRA		0xa4050158UL
#define DP6_HIZCRB		0xa405015aUL
#define DP6_MSTPCR2		0xa4150038UL
#define MSTP_SDHI		BIT(17)

#define DP6_SDHI_BOUNCE_SIZE	512

struct dp6_sdhi_host {
	void __iomem *base;
	struct mmc_host *mmc;
	u8 *bounce;
	u8 clkdiv;
	struct mutex io_lock;	/* serialises requests against clkdiv changes */
	bool initialized;
	bool present;
	bool app_cmd;
};

/* Divider written to CLK_CTL (low byte).  The ROM writes 0x40, 0x80 or 0x01
 * while it brings the card up; which value means which frequency is not
 * documented, so this is measurable at run time through the module
 * parameter: echo 0x80 > /sys/module/dp6_sdhi/parameters/clkdiv
 * and time a read.  Smaller is not necessarily faster.
 */
static unsigned int clkdiv = 0x01;

static struct dp6_sdhi_host *clkdiv_host;

/*
 * The firmware initialises the controller for 4-bit (OPTION bit 15 = 0) and
 * releases the data pins, but its own card code only ever sends ACMD41 and
 * never ACMD6, so it stays on one data line.  Linux does send ACMD6, and
 * 4-bit has been verified on the real hardware.  Use the wider bus by
 * default; dp6_sdhi.bus_width4=0 goes back to 1-bit if a card misbehaves.
 */
static bool bus_width4 = true;
module_param(bus_width4, bool, 0444);
MODULE_PARM_DESC(bus_width4, "advertise a 4-bit data bus (default 4-bit)");


static bool cd_invert;
module_param(cd_invert, bool, 0444);
MODULE_PARM_DESC(cd_invert, "invert the INFO1 card-present bit");

/*
 * INFO1 bit 5 is not a usable card-detect on this board: with a card
 * inserted and the SDHI fully alive (INFO2 = 0x2080, DAT0 high) it still
 * reads 0.  This matches the note in the sibling machine's polled driver
 * that bit 5 is advisory only.  Assume a card is present and let the
 * command sequence decide; INFO2/DAT0 still shows whether the card
 * answered.  Set dp6_sdhi.force_cd=0 to go back to the status bit.
 */
static bool force_cd = true;
module_param(force_cd, bool, 0444);
MODULE_PARM_DESC(force_cd, "ignore INFO1 card detect and always report a card (default true)");

/*
 * Logging of card commands and data phases.  Off by default; set
 * dp6_sdhi.trace=1 on the kernel command line to log the first 160 card
 * commands (and every data phase) to dmesg.  Errors are always logged.
 */
static unsigned int trace;
static unsigned int trace_left;

static int dp6_sdhi_trace_set(const char *val, const struct kernel_param *kp)
{
	unsigned int v;
	int ret = kstrtouint(val, 0, &v);

	if (ret)
		return ret;
	trace = v ? 1 : 0;
	trace_left = 40;
	return 0;
}

static const struct kernel_param_ops dp6_sdhi_trace_ops = {
	.set = dp6_sdhi_trace_set,
	.get = param_get_uint,
};

module_param_cb(trace, &dp6_sdhi_trace_ops, &trace, 0644);
MODULE_PARM_DESC(trace, "log the next data requests to dmesg (write 1 to arm)");

/*
 * The firmware waits 100 ms after CMD0/CMD7/ACMD6.  That only costs boot
 * time (about 0.3 s in total), so it is a parameter: try
 * dp6_sdhi.settle_ms=10 and go back to 100 if card bring-up gets flaky.
 */
static unsigned int settle_ms = 100;
module_param(settle_ms, uint, 0444);
MODULE_PARM_DESC(settle_ms, "wait after CMD0/CMD7/ACMD6 in ms (default 100)");

static inline u16 sdhi_read(struct dp6_sdhi_host *host, unsigned int off)
{
	return __raw_readw(host->base + off);
}

static inline void sdhi_write(struct dp6_sdhi_host *host, unsigned int off,
			      u16 val)
{
	__raw_writew(val, host->base + off);
}

static inline void sdhi_clear_irq(struct dp6_sdhi_host *host)
{
	sdhi_write(host, SDHI_INFO1, INFO1_CLEAR);
	sdhi_write(host, SDHI_INFO2, INFO2_CLEAR);
}

/*
 * Poll helper.  The SD clock is slow, but a 512-byte block normally shows up
 * within about a millisecond.
 *
 * CONFIG_HZ is 250 here, so usleep_range(200, 500) actually sleeps for a
 * whole 4 ms tick.  When the card is busy (because ext4 is writing) a block
 * can take 2-4 ms to arrive; falling into that sleep then costs 4 ms for
 * every 512-byte block, which is exactly the ~70 KB/s sustained rate we
 * measured.  Busy-wait long enough to cover those short delays and only
 * sleep for genuinely long stalls.
 */
#define DP6_SDHI_SPIN_COUNT	6000

static inline void dp6_sdhi_relax(unsigned int *spins)
{
	if (*spins < DP6_SDHI_SPIN_COUNT) {
		(*spins)++;
		udelay(1);
	} else {
		usleep_range(200, 500);
	}
}

/* ------------------------------------------------------------------ */
/* Controller bring-up                                                 */
/* ------------------------------------------------------------------ */

static void dp6_sdhi_pins(void)
{
	u16 v;

	/* ROM 0xCA6E: route the SDHI pins and park the card lines */
	__raw_writew(0, (void __iomem *)DP6_PDCR);
	__raw_writeb(__raw_readb((void __iomem *)DP6_PFDR) & ~BIT(0),
		     (void __iomem *)DP6_PFDR);
	v = __raw_readw((void __iomem *)DP6_PLCR);
	__raw_writew((v & 0xff3c) | 0x00c3, (void __iomem *)DP6_PLCR);
}

static void dp6_sdhi_soft_reset(struct dp6_sdhi_host *host)
{
	sdhi_write(host, SDHI_SOFT_RST, 0);
	usleep_range(1000, 2000);
	sdhi_write(host, SDHI_SOFT_RST, 1);
	usleep_range(1000, 2000);
}

static void dp6_sdhi_hw_init(struct dp6_sdhi_host *host)
{
	u32 mstp;
	u8 v;

	dp6_sdhi_pins();

	/* ROM 0xC6F0: stop the block ... */
	mstp = __raw_readl((void __iomem *)DP6_MSTPCR2);
	__raw_writel(mstp | MSTP_SDHI, (void __iomem *)DP6_MSTPCR2);

	/* ROM 0xCECA: PFDR bit7 = 0 powers the card, then a short settle */
	v = __raw_readb((void __iomem *)DP6_PFDR);
	__raw_writeb(v & ~BIT(7), (void __iomem *)DP6_PFDR);
	msleep(10);

	/* ROM 0xC700: ... then release the module clock */
	__raw_writel(mstp & ~MSTP_SDHI, (void __iomem *)DP6_MSTPCR2);

	/* ROM 0x6D2DC (OS hw_init): release the data pins from high-Z */
	__raw_writew(__raw_readw((void __iomem *)DP6_HIZCRB) & 0x87ff,
		     (void __iomem *)DP6_HIZCRB);
	__raw_writew(__raw_readw((void __iomem *)DP6_HIZCRA) & ~0x0007,
		     (void __iomem *)DP6_HIZCRA);

	dp6_sdhi_soft_reset(host);
	msleep(10);

	/* ROM 0xCEF0..0xCF24 */
	sdhi_write(host, SDHI_CLK_CTL, host->clkdiv & CLK_CTL_DIV_MASK);
	sdhi_write(host, SDHI_SIZE, 0x0200);
	sdhi_write(host, SDHI_EXTMODE, 0);
	sdhi_write(host, SDHI_EXT_SWAP, 0x00c0);
	sdhi_write(host, SDHI_OPTION, OPTION_BASE | OPTION_BUS_WIDTH1);
	/* no interrupt is routed on this board: mask everything and poll */
	sdhi_write(host, SDHI_INFO1_MASK, 0xffff);
	sdhi_write(host, SDHI_INFO2_MASK, 0xffff);
	sdhi_clear_irq(host);
	msleep(24);

	host->initialized = true;
}

static void dp6_sdhi_clock_on(struct dp6_sdhi_host *host)
{
	u16 clk = sdhi_read(host, SDHI_CLK_CTL);

	if (!(clk & CLK_CTL_SCLKEN)) {
		clk = (clk & ~CLK_CTL_DIV_MASK) | (host->clkdiv & CLK_CTL_DIV_MASK);
		sdhi_write(host, SDHI_CLK_CTL, clk);
		usleep_range(1000, 2000);
		sdhi_write(host, SDHI_CLK_CTL, clk | CLK_CTL_SCLKEN);
		usleep_range(1000, 2000);
	}
}

static void dp6_sdhi_set_bus_width(struct dp6_sdhi_host *host, unsigned char w)
{
	u16 reg = sdhi_read(host, SDHI_OPTION) & ~OPTION_BUS_WIDTH1;

	if (w == MMC_BUS_WIDTH_1)
		reg |= OPTION_BUS_WIDTH1;
	sdhi_write(host, SDHI_OPTION, reg);
}

/*
 * The clock divider can be changed while the system runs, so the fastest
 * value for a card can be measured without rebuilding:
 *   echo 0x80 > /sys/module/dp6_sdhi/parameters/clkdiv
 */
static int dp6_sdhi_clkdiv_set(const char *val, const struct kernel_param *kp)
{
	struct dp6_sdhi_host *host = clkdiv_host;
	unsigned int v;
	int ret;

	ret = kstrtouint(val, 0, &v);
	if (ret)
		return ret;

	clkdiv = v & CLK_CTL_DIV_MASK;
	if (!host || !host->initialized)
		return 0;

	host->clkdiv = clkdiv;
	/*
	 * Changing the divider while a request is in flight does not latch,
	 * so wait for the driver's io lock first.  Even then the first write
	 * sometimes stays at the old value; retry a few times and report
	 * what actually stuck.
	 */
	mutex_lock(&host->io_lock);
	{
		u16 before = sdhi_read(host, SDHI_CLK_CTL);
		u16 after = before;
		int try;

		for (try = 0; try < 3; try++) {
			u16 clk = sdhi_read(host, SDHI_CLK_CTL);

			/* The divider only latches while the clock is stopped. */
			sdhi_write(host, SDHI_CLK_CTL, clk & ~CLK_CTL_SCLKEN);
			usleep_range(2000, 3000);
			clk = (clk & ~CLK_CTL_DIV_MASK) | clkdiv;
			sdhi_write(host, SDHI_CLK_CTL, clk);
			usleep_range(2000, 3000);
			sdhi_write(host, SDHI_CLK_CTL, clk | CLK_CTL_SCLKEN);
			usleep_range(2000, 3000);
			after = sdhi_read(host, SDHI_CLK_CTL);
			if ((after & CLK_CTL_DIV_MASK) == clkdiv)
				break;
		}
		pr_info("dp6-sdhi: clkdiv -> 0x%02x (CLK %04x -> %04x)\n",
			clkdiv, before, after);
	}
	mutex_unlock(&host->io_lock);
	return 0;
}

static const struct kernel_param_ops dp6_sdhi_clkdiv_ops = {
	.set = dp6_sdhi_clkdiv_set,
	.get = param_get_uint,
};

module_param_cb(clkdiv, &dp6_sdhi_clkdiv_ops, &clkdiv, 0644);
MODULE_PARM_DESC(clkdiv, "SDHI clock divider (CLK_CTL low byte, 0x01..0x80)");

/* ------------------------------------------------------------------ */
/* Command phase                                                       */
/* ------------------------------------------------------------------ */

static int dp6_sdhi_wait_info2(struct dp6_sdhi_host *host, u16 mask,
			       unsigned int timeout_ms)
{
	unsigned int spins = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);

	for (;;) {
		if (sdhi_read(host, SDHI_INFO2) & mask)
			return 0;
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		dp6_sdhi_relax(&spins);
	}
}

static int dp6_sdhi_wait_info1(struct dp6_sdhi_host *host, u16 mask,
			       unsigned int timeout_ms)
{
	unsigned int spins = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);

	for (;;) {
		if (sdhi_read(host, SDHI_INFO1) & mask)
			return 0;
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		dp6_sdhi_relax(&spins);
	}
}

static int dp6_sdhi_wait_bre(struct dp6_sdhi_host *host, unsigned int timeout_ms)
{
	unsigned int spins = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);
	u16 i2;

	for (;;) {
		i2 = sdhi_read(host, SDHI_INFO2);
		if (i2 & INFO2_BRE)
			return 0;
		if (i2 & INFO2_RESP_TIMEOUT)
			return -ETIMEDOUT;
		if (i2 & (INFO2_CRC_ERR | INFO2_CMD_IDX_ERR))
			return -EILSEQ;
		if (i2 & INFO2_DATA_TIMEOUT)
			return -ETIMEDOUT;
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		dp6_sdhi_relax(&spins);
	}
}

static int dp6_sdhi_wait_bwe(struct dp6_sdhi_host *host, unsigned int timeout_ms)
{
	unsigned int spins = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);
	u16 i2;

	for (;;) {
		i2 = sdhi_read(host, SDHI_INFO2);
		if (i2 & INFO2_BWE)
			return 0;
		if (i2 & INFO2_RESP_TIMEOUT)
			return -ETIMEDOUT;
		if (i2 & (INFO2_CRC_ERR | INFO2_CMD_IDX_ERR))
			return -EILSEQ;
		if (i2 & INFO2_DATA_TIMEOUT)
			return -ETIMEDOUT;
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		dp6_sdhi_relax(&spins);
	}
}

static int dp6_sdhi_wait_data_end(struct dp6_sdhi_host *host, unsigned int timeout_ms)
{
	unsigned int spins = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);

	for (;;) {
		if (sdhi_read(host, SDHI_INFO1) & INFO1_DATA_END)
			return 0;
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		dp6_sdhi_relax(&spins);
	}
}

static int dp6_sdhi_info2_error(struct dp6_sdhi_host *host)
{
	u16 i2 = sdhi_read(host, SDHI_INFO2);

	if (i2 & INFO2_RESP_TIMEOUT)
		return -ETIMEDOUT;
	if (i2 & (INFO2_CRC_ERR | INFO2_CMD_IDX_ERR))
		return -EILSEQ;
	if (i2 & INFO2_DATA_TIMEOUT)
		return -ETIMEDOUT;
	return 0;
}

static void dp6_sdhi_read_response(struct dp6_sdhi_host *host,
				   struct mmc_command *cmd)
{
	u16 hw[8];
	u32 w[4];
	int i;

	for (i = 0; i < 8; i++)
		hw[i] = sdhi_read(host, SDHI_RESP + i * 2);

	if (!(cmd->flags & MMC_RSP_136)) {
		/* Short responses land in RESP0 (low) / RESP1 (high). */
		cmd->resp[0] = hw[0] | ((u32)hw[1] << 16);
		cmd->resp[1] = 0;
		cmd->resp[2] = 0;
		cmd->resp[3] = 0;
		return;
	}

	/* Same word order as the tmio core: RESP0/1 is the least significant
	 * word, then re-align the 136-bit response by one byte. */
	w[3] = hw[0] | ((u32)hw[1] << 16);
	w[2] = hw[2] | ((u32)hw[3] << 16);
	w[1] = hw[4] | ((u32)hw[5] << 16);
	w[0] = hw[6] | ((u32)hw[7] << 16);
	cmd->resp[0] = (w[0] << 8) | (w[1] >> 24);
	cmd->resp[1] = (w[1] << 8) | (w[2] >> 24);
	cmd->resp[2] = (w[2] << 8) | (w[3] >> 24);
	cmd->resp[3] = w[3] << 8;
}

static int dp6_sdhi_send_cmd(struct dp6_sdhi_host *host, struct mmc_command *cmd)
{
	static unsigned int traced;
	unsigned long deadline;
	unsigned int spins = 0;
	bool is_app = host->app_cmd;
	u16 i1, i2, c;
	int err;

	sdhi_clear_irq(host);

	/* The command register takes bit 6 as "application command", the same
	 * as the sibling driver's 41+64 / 6+64.  The card itself only sees the
	 * plain index after CMD55, but the controller wants the hint. */
	host->app_cmd = (cmd->opcode == 55);
	c = cmd->opcode | (is_app ? 0x40 : 0);

	/* ROM 0xCBF8: CMD0 is the only command that needs the 10 ms settle */
	if (cmd->opcode == 0)
		msleep(10);

	sdhi_write(host, SDHI_ARG1, cmd->arg >> 16);
	sdhi_write(host, SDHI_ARG0, cmd->arg & 0xffff);
	/* The controller derives the response type from the index. */
	sdhi_write(host, SDHI_CMD, c);

	/* A command without a response (CMD0) never reports a response error,
	 * so do not burn the full second waiting for RESP_END there. */
	deadline = jiffies + msecs_to_jiffies(
			(cmd->flags & MMC_RSP_PRESENT) ? 1000 : 20);
	for (;;) {
		i1 = sdhi_read(host, SDHI_INFO1);
		i2 = sdhi_read(host, SDHI_INFO2);
		if (i1 & INFO1_CMD_RESP_END)
			break;
		if (i2 & (INFO2_RESP_TIMEOUT | INFO2_CRC_ERR |
			  INFO2_CMD_IDX_ERR))
			break;
		if (time_after(jiffies, deadline))
			break;		/* no response expected, e.g. CMD0 */
		dp6_sdhi_relax(&spins);
	}

	err = dp6_sdhi_info2_error(host);
	if (err) {
		cmd->error = err;
		goto out;
	}

	if (cmd->flags & MMC_RSP_PRESENT)
		dp6_sdhi_read_response(host, cmd);

	/* ROM 0xCC9E: CMD0/6/7 need the card to finish its internal work.
	 * Note CMD6 here means ACMD6 (SET_BUS_WIDTH), which has no data.
	 * CMD6 (SWITCH) does carry data, but it is rejected earlier in
	 * dp6_sdhi_request(), so it never gets here. */
	if (cmd->opcode == 0 || cmd->opcode == 7 ||
	    (cmd->opcode == 6 && !cmd->data)) {
		spins = 0;
		deadline = jiffies + msecs_to_jiffies(1000);
		while ((sdhi_read(host, SDHI_INFO2) & INFO2_CBSY) ||
		       !(sdhi_read(host, SDHI_INFO2) & INFO2_DAT0)) {
			if (time_after(jiffies, deadline))
				break;
			dp6_sdhi_relax(&spins);
		}
		msleep(settle_ms);
	}

out:
	if (trace && traced < 160) {
		traced++;
		pr_info("dp6-sdhi: cmd %2u arg %08x -> err %d i1 %04x i2 %04x resp %08x\n",
			cmd->opcode, cmd->arg, err,
			sdhi_read(host, SDHI_INFO1), sdhi_read(host, SDHI_INFO2),
			(cmd->flags & MMC_RSP_PRESENT) ? cmd->resp[0] : 0);
	}
	/* Do not wipe the status of a command that is followed by data: the
	 * data phase reads BRE/DATA_END from these registers. */
	if (!cmd->data)
		sdhi_clear_irq(host);
	return err;
}

/* ------------------------------------------------------------------ */
/* PIO data phase                                                      */
/* ------------------------------------------------------------------ */

static int dp6_sdhi_read_block(struct dp6_sdhi_host *host, u8 *buf,
			       unsigned int len)
{
	unsigned int i;
	int err;

	err = dp6_sdhi_wait_bre(host, 5000);
	if (err) {
		pr_info("dp6-sdhi: read %u: wait_bre err %d i1=%04x i2=%04x\n",
			len, err, sdhi_read(host, SDHI_INFO1),
			sdhi_read(host, SDHI_INFO2));
		return err;
	}

	sdhi_write(host, SDHI_INFO2, ~((u16)INFO2_BRE));

	/*
	 * This CPU and the card are both big-endian, so a 16-bit FIFO word is
	 * exactly the two bytes in the buffer.  Store the halfword directly:
	 * the byte-at-a-time store also worked but costs two stores and a
	 * shift for every word, which is measurable on this bus.
	 */
	{
		u16 *p = (u16 *)buf;

		for (i = 0; i < len / 2; i++)
			p[i] = sdhi_read(host, SDHI_BUF0);
	}

	return 0;
}

static int dp6_sdhi_write_block(struct dp6_sdhi_host *host, const u8 *buf,
				unsigned int len)
{
	unsigned int i;
	int err;

	err = dp6_sdhi_wait_bwe(host, 5000);
	if (err) {
		pr_info("dp6-sdhi: write %u: wait_bwe err %d i1=%04x i2=%04x\n",
			len, err, sdhi_read(host, SDHI_INFO1),
			sdhi_read(host, SDHI_INFO2));
		return err;
	}

	sdhi_write(host, SDHI_INFO2, ~((u16)INFO2_BWE));

	/* Writes stay on the 16-bit path: a wrong 32-bit write would corrupt
	 * the filesystem, and writes are rare compared with reads. */
	{
		const u16 *p = (const u16 *)buf;

		for (i = 0; i < len / 2; i++)
			sdhi_write(host, SDHI_BUF0, p[i]);
	}

	return 0;
}

static int dp6_sdhi_transfer(struct dp6_sdhi_host *host, struct mmc_request *mrq)
{
	struct mmc_data *data = mrq->data;
	unsigned int block;
	int err = 0;

	if (trace)
		pr_info("dp6-sdhi: data blksz=%u blocks=%u flags=%x\n",
			data->blksz, data->blocks, data->flags);

	/* Clear any stale status before data phase */
	sdhi_clear_irq(host);

	for (block = 0; block < data->blocks; block++) {
		if (data->flags & MMC_DATA_READ) {
			err = dp6_sdhi_read_block(host, host->bounce,
						  data->blksz);
			if (err)
				break;
			sg_pcopy_from_buffer(data->sg, data->sg_len,
					     host->bounce, data->blksz,
					     (size_t)block * data->blksz);
		} else {
			sg_pcopy_to_buffer(data->sg, data->sg_len,
					   host->bounce, data->blksz,
					   (size_t)block * data->blksz);
			err = dp6_sdhi_write_block(host, host->bounce,
						   data->blksz);
			if (err)
				break;
		}

		/* For multi-block with auto CMD12, DATA_END only asserts after
		 * the last block + CMD12.  For single-block, wait for it. */
		if (data->blocks > 1 && block < data->blocks - 1)
			continue;

		/* Last (or only) block: wait for DATA_END */
		err = dp6_sdhi_wait_data_end(host, 3000);
		if (err) {
			pr_info("dp6-sdhi: final block: no DATA_END, i1=%04x i2=%04x\n",
				sdhi_read(host, SDHI_INFO1),
				sdhi_read(host, SDHI_INFO2));
			break;
		}

		err = dp6_sdhi_info2_error(host);
		if (err) {
			pr_info("dp6-sdhi: final block: i2 error, i1=%04x i2=%04x\n",
				sdhi_read(host, SDHI_INFO1),
				sdhi_read(host, SDHI_INFO2));
			break;
		}
	}

	if (!err && data->blocks > 1 && mrq->stop) {
		/* the controller auto-generated CMD12; publish its R1 */
		mrq->stop->resp[0] = sdhi_read(host, SDHI_RESP) |
				     ((u32)sdhi_read(host, SDHI_RESP + 2) << 16);
	}

	if (err) {
		data->error = err;
		if (data->blocks > 1)
			sdhi_write(host, SDHI_STOP, 1);	/* abort */
	} else {
		data->bytes_xfered = data->blocks * data->blksz;
	}

	if (data->blocks > 1)
		sdhi_write(host, SDHI_STOP, 0);

	sdhi_clear_irq(host);
	return err;
}

/* ------------------------------------------------------------------ */
/* mmc_host_ops                                                        */
/* ------------------------------------------------------------------ */

static void dp6_sdhi_request(struct mmc_host *mmc, struct mmc_request *mrq)
{
	struct dp6_sdhi_host *host = mmc_priv(mmc);
	struct mmc_data *data = mrq->data;
	ktime_t t0 = ktime_get();
	ktime_t t_cmd = t0, t_data = t0;
	int err = 0;

	mutex_lock(&host->io_lock);

	if (!host->initialized) {
		err = -ENODEV;
		goto done;
	}

	/*
	 * CMD6 (SD_SWITCH) with a data phase: the controller derives "data
	 * present" from the command index and treats a plain CMD6 as ACMD6,
	 * so BRE never rises and the read would wait for the full timeout.
	 * We do not advertise high speed, so fail fast with -EINVAL: the MMC
	 * core accepts that and just logs "problem reading bus speed modes".
	 * (ACMD6 has no data phase and is not affected.)
	 */
	if (data && mrq->cmd->opcode == 6 && !host->app_cmd) {
		mrq->cmd->error = -EINVAL;
		data->error = -EINVAL;
		mutex_unlock(&host->io_lock);
		mmc_request_done(mmc, mrq);
		return;
	}

	dp6_sdhi_clock_on(host);

	if (data) {
		sdhi_write(host, SDHI_STOP,
			   data->blocks > 1 ? STOP_SEC : 0);
		sdhi_write(host, SDHI_SECCNT, data->blocks);
		/* The block length is per transfer: SCR is 8 bytes, switch
		 * status 64, normal sectors 512.  Leaving the init value of
		 * 512 here makes the controller wait for the wrong amount. */
		sdhi_write(host, SDHI_SIZE, data->blksz);
		sdhi_write(host, SDHI_EXTMODE, 0);	/* PIO, no DMA */
	} else {
		sdhi_write(host, SDHI_STOP, 0);
		sdhi_write(host, SDHI_SECCNT, 0);
	}
	sdhi_clear_irq(host);

	if (mrq->sbc) {
		err = dp6_sdhi_send_cmd(host, mrq->sbc);
		if (err) {
			mrq->sbc->error = err;
			goto done;
		}
	}

	err = dp6_sdhi_send_cmd(host, mrq->cmd);
	t_cmd = ktime_get();
	if (err)
		goto done;

	if (data)
		err = dp6_sdhi_transfer(host, mrq);
	t_data = ktime_get();

	/*
	 * Safety net: if a CMD6 status read still fails here, it only reads
	 * the card's speed capabilities.  We do not advertise high speed, so
	 * a failure need not abort the whole card bring-up: report EINVAL and
	 * let the MMC core treat it as a card without switch support.
	 */
	if (err && data && mrq->cmd && mrq->cmd->opcode == 6) {
		pr_info("dp6-sdhi: CMD6 status read failed (%d), continuing\n",
			err);
		mrq->cmd->error = -EINVAL;
		data->error = -EINVAL;
		err = 0;
	}

done:
	if (err) {
		if (mrq->cmd && !mrq->cmd->error)
			mrq->cmd->error = err;
		if (mrq->data && !mrq->data->error)
			mrq->data->error = err;
		if (mrq->stop && !mrq->stop->error)
			mrq->stop->error = err;
		if (data) {
			/* make sure no auto-stop is left armed */
			sdhi_write(host, SDHI_STOP, 1);
			sdhi_clear_irq(host);
		}
	}

	if (data && trace && trace_left) {
		trace_left--;
		pr_info("dp6-sdhi: op %u %u x %u cmd=%lld us data=%lld us (OPT=%04x CLK=%04x)\n",
			mrq->cmd->opcode, data->blocks, data->blksz,
			ktime_to_us(ktime_sub(t_cmd, t0)),
			ktime_to_us(ktime_sub(t_data, t_cmd)),
			sdhi_read(host, SDHI_OPTION),
			sdhi_read(host, SDHI_CLK_CTL));
	}

	mutex_unlock(&host->io_lock);
	mmc_request_done(mmc, mrq);
}

static void dp6_sdhi_set_ios(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct dp6_sdhi_host *host = mmc_priv(mmc);

	switch (ios->power_mode) {
	case MMC_POWER_OFF:
		/* The card power itself is not switchable here and the MMC core
		 * polls get_cd() before the next power-up.  Keep the SD clock
		 * running so INFO1.CARD_PRESENT stays valid. */
		break;
	case MMC_POWER_UP:
		dp6_sdhi_hw_init(host);
		sdhi_write(host, SDHI_CLK_CTL,
			   (host->clkdiv & CLK_CTL_DIV_MASK) | CLK_CTL_SCLKEN);
		sdhi_write(host, SDHI_OPTION, OPTION_BASE |
			   (ios->bus_width == MMC_BUS_WIDTH_1 ?
			    OPTION_BUS_WIDTH1 : 0));
		usleep_range(1000, 2000);
		break;
	case MMC_POWER_ON:
		dp6_sdhi_clock_on(host);
		dp6_sdhi_set_bus_width(host, ios->bus_width);
		break;
	}
}

static int dp6_sdhi_get_cd(struct mmc_host *mmc)
{
	struct dp6_sdhi_host *host = mmc_priv(mmc);
	bool cd;

	if (!host->initialized)
		return 0;

	if (force_cd) {
		host->present = true;
		return 1;
	}

	cd = !!(sdhi_read(host, SDHI_INFO1) & INFO1_CARD_PRESENT);
	if (cd_invert)
		cd = !cd;
	host->present = cd;
	return cd;
}

static int dp6_sdhi_get_ro(struct mmc_host *mmc)
{
	return 0;
}

static const struct mmc_host_ops dp6_sdhi_ops = {
	.request	= dp6_sdhi_request,
	.set_ios	= dp6_sdhi_set_ios,
	.get_cd		= dp6_sdhi_get_cd,
	.get_ro		= dp6_sdhi_get_ro,
};

/* ------------------------------------------------------------------ */
/* probe / remove                                                      */
/* ------------------------------------------------------------------ */

static int dp6_sdhi_probe(struct platform_device *pdev)
{
	struct mmc_host *mmc;
	struct dp6_sdhi_host *host;
	int ret;

	mmc = mmc_alloc_host(sizeof(*host), &pdev->dev);
	if (!mmc)
		return -ENOMEM;

	host = mmc_priv(mmc);
	host->mmc = mmc;
	host->base = (void __iomem *)DP6_SDHI_BASE;
	host->clkdiv = clkdiv & CLK_CTL_DIV_MASK;
	mutex_init(&host->io_lock);
	clkdiv_host = host;
	host->bounce = kmalloc(DP6_SDHI_BOUNCE_SIZE, GFP_KERNEL);
	if (!host->bounce) {
		ret = -ENOMEM;
		goto err_free;
	}

	platform_set_drvdata(pdev, host);

	mmc->ops = &dp6_sdhi_ops;
	mmc->f_min = 100000;
	mmc->f_max = 25000000;
	mmc->ocr_avail = MMC_VDD_32_33 | MMC_VDD_33_34;
	mmc->caps = MMC_CAP_NEEDS_POLL;
	if (bus_width4)
		mmc->caps |= MMC_CAP_4_BIT_DATA;
	mmc->caps2 = MMC_CAP2_NO_SDIO;
	mmc->max_segs = 128;
	mmc->max_seg_size = 64 * 1024;
	/* Fewer commands per megabyte: every request costs a CMD18 and an
	 * auto CMD12 (several ms here), so allow 128 KB in one go. */
	mmc->max_req_size = 128 * 1024;
	mmc->max_blk_size = DP6_SDHI_BOUNCE_SIZE;
	mmc->max_blk_count = 256;

	dp6_sdhi_hw_init(host);
	/* The core polls get_cd() before it powers the bus up, so the clock
	 * must already run for INFO1.CARD_PRESENT to be meaningful. */
	dp6_sdhi_clock_on(host);

	ret = mmc_add_host(mmc);
	if (ret)
		goto err_bounce;

	dev_info(&pdev->dev,
		 "SDHI ready at 0x%08lx (clkdiv 0x%02x, %s bus, CD=%d, "
		 "INFO1=%04x INFO2=%04x CLK=%04x OPT=%04x)\n",
		 DP6_SDHI_BASE, host->clkdiv,
		 bus_width4 ? "1/4-bit" : "1-bit", dp6_sdhi_get_cd(mmc),
		 sdhi_read(host, SDHI_INFO1), sdhi_read(host, SDHI_INFO2),
		 sdhi_read(host, SDHI_CLK_CTL), sdhi_read(host, SDHI_OPTION));
	return 0;

err_bounce:
	kfree(host->bounce);
err_free:
	mmc_free_host(mmc);
	return ret;
}

static void dp6_sdhi_remove(struct platform_device *pdev)
{
	struct dp6_sdhi_host *host = platform_get_drvdata(pdev);

	mmc_remove_host(host->mmc);
	sdhi_write(host, SDHI_CLK_CTL,
		   sdhi_read(host, SDHI_CLK_CTL) & ~CLK_CTL_SCLKEN);
	kfree(host->bounce);
	mmc_free_host(host->mmc);
}

static struct platform_driver dp6_sdhi_driver = {
	.probe	= dp6_sdhi_probe,
	.remove	= dp6_sdhi_remove,
	.driver	= {
		.name	= "dp6-sdhi",
	},
};

static struct platform_device *dp6_sdhi_device;

static int __init dp6_sdhi_init(void)
{
	int ret;

	ret = platform_driver_register(&dp6_sdhi_driver);
	if (ret)
		return ret;

	dp6_sdhi_device = platform_device_register_simple("dp6-sdhi", -1,
							  NULL, 0);
	if (IS_ERR(dp6_sdhi_device)) {
		platform_driver_unregister(&dp6_sdhi_driver);
		return PTR_ERR(dp6_sdhi_device);
	}

	return 0;
}
device_initcall(dp6_sdhi_init);

MODULE_DESCRIPTION("CASIO EX-word DP6 SDHI SD host driver");
MODULE_LICENSE("GPL");
