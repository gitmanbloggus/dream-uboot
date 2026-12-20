// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm MSM7x01 SDCC, PIO only.
 *
 * A PL180 with Qualcomm changes: a DATCMD bit in the command register,
 * the bus width and feedback clock in the clock register (bits 11 and
 * 15, as the SHR msm_sdcc driver writes them), the block size itself (not
 * its log2) in DATACTRL, and a card clock that the modem sets.  Register
 * use follows the mainline port's "qcom msm7x01" mmci variant.
 */

#include <dm.h>
#include <log.h>
#include <mmc.h>
#include <time.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/errno.h>

#define SDCC_POWER		0x00
#define  PWR_UP			0x02
#define  PWR_ON			0x03
#define SDCC_CLOCK		0x04
#define  CLK_ENABLE		BIT(8)
#define  CLK_WIDEBUS_4		BIT(11)
#define  CLK_FLOWENA		BIT(12)
#define  CLK_SELECT_IN		BIT(15)
#define SDCC_ARGUMENT		0x08
#define SDCC_COMMAND		0x0c
#define  CMD_RESPONSE		BIT(6)
#define  CMD_LONGRSP		BIT(7)
#define  CMD_ENABLE		BIT(10)
#define  CMD_DATCMD		BIT(12)
#define SDCC_RESPCMD		0x10
#define SDCC_RESPONSE0		0x14
#define SDCC_DATATIMER		0x24
#define SDCC_DATALENGTH		0x28
#define SDCC_DATACTRL		0x2c
#define  DC_ENABLE		BIT(0)
#define  DC_READ		BIT(1)
#define SDCC_STATUS		0x34
#define  ST_CMDCRCFAIL		BIT(0)
#define  ST_DATACRCFAIL		BIT(1)
#define  ST_CMDTIMEOUT		BIT(2)
#define  ST_DATATIMEOUT		BIT(3)
#define  ST_TXUNDERRUN		BIT(4)
#define  ST_RXOVERRUN		BIT(5)
#define  ST_CMDRESPEND		BIT(6)
#define  ST_CMDSENT		BIT(7)
#define  ST_DATAEND		BIT(8)
#define  ST_STARTBITERR		BIT(9)
#define  ST_TXFIFOHALFEMPTY	BIT(14)
#define  ST_RXFIFOHALFFULL	BIT(15)
#define  ST_TXFIFOFULL		BIT(16)
#define  ST_RXDATAAVLBL		BIT(21)
#define SDCC_CLEAR		0x38
#define  CLEAR_ALL		0x07c007ff
#define SDCC_MASK0		0x3c
#define SDCC_MASK1		0x40
#define SDCC_FIFO		0x80

#define ST_DATA_ERR	(ST_DATACRCFAIL | ST_DATATIMEOUT | ST_TXUNDERRUN | \
			 ST_RXOVERRUN | ST_STARTBITERR)

#define CMD_TIMEOUT_MS	100
#define DATA_TIMEOUT_MS	2000

struct msm_sdcc_plat {
	struct mmc_config cfg;
	struct mmc mmc;
};

struct msm_sdcc_priv {
	void __iomem *base;
	u32 clkreg;
};

/*
 * A register write reaches the card-clock domain three MCLK cycles
 * later; one issued before that can be lost (msm_sdcc.c's
 * msmsdcc_delay).  At the 400 kHz identification clock that is 7.5 us.
 */
static void sdcc_wr(struct msm_sdcc_priv *priv, u32 val, unsigned int reg)
{
	writel(val, priv->base + reg);
	udelay(10);
}

/* board code: have the modem set the card clock; 0 or -errno */
int __weak msm_sdcc_set_clock(unsigned long base, unsigned int hz)
{
	return -ENOSYS;
}

static int sdcc_wait_cmd(struct msm_sdcc_priv *priv, struct mmc_cmd *cmd)
{
	u32 want = (cmd->resp_type & MMC_RSP_PRESENT) ? ST_CMDRESPEND
						       : ST_CMDSENT;
	ulong start = get_timer(0);
	u32 st;

	for (;;) {
		st = readl(priv->base + SDCC_STATUS);
		if (st & (want | ST_CMDTIMEOUT | ST_CMDCRCFAIL))
			break;
		if (get_timer(start) > CMD_TIMEOUT_MS)
			return -ETIMEDOUT;
	}
	sdcc_wr(priv, want | ST_CMDTIMEOUT | ST_CMDCRCFAIL, SDCC_CLEAR);

	if (st & ST_CMDTIMEOUT)
		return -ETIMEDOUT;
	/* R3 (OCR) has no valid CRC */
	if ((st & ST_CMDCRCFAIL) && (cmd->resp_type & MMC_RSP_CRC))
		return -EILSEQ;

	if (cmd->resp_type & MMC_RSP_136) {
		cmd->response[0] = readl(priv->base + SDCC_RESPONSE0);
		cmd->response[1] = readl(priv->base + SDCC_RESPONSE0 + 4);
		cmd->response[2] = readl(priv->base + SDCC_RESPONSE0 + 8);
		cmd->response[3] = readl(priv->base + SDCC_RESPONSE0 + 12);
	} else if (cmd->resp_type & MMC_RSP_PRESENT) {
		cmd->response[0] = readl(priv->base + SDCC_RESPONSE0);
	}

	return 0;
}

static int sdcc_pio(struct msm_sdcc_priv *priv, struct mmc_data *data)
{
	u32 len = data->blocks * data->blocksize;
	bool rd = data->flags & MMC_DATA_READ;
	u32 *rbuf = (u32 *)data->dest;
	const u32 *wbuf = (const u32 *)data->src;
	unsigned int n, idle = 0;
	ulong start = 0;
	u32 st;

	while (len) {
		st = readl(priv->base + SDCC_STATUS);
		if (st & ST_DATA_ERR)
			goto err;
		if (rd && (st & ST_RXDATAAVLBL)) {
			/* half full: 8 words are there for the taking */
			n = (st & ST_RXFIFOHALFFULL) && len >= 32 ? 8 : 1;
			while (n--) {
				*rbuf++ = readl(priv->base + SDCC_FIFO);
				len -= min_t(u32, len, 4);
			}
			idle = 0;
		} else if (!rd && !(st & ST_TXFIFOFULL)) {
			n = (st & ST_TXFIFOHALFEMPTY) && len >= 32 ? 8 : 1;
			while (n--) {
				writel(*wbuf++, priv->base + SDCC_FIFO);
				len -= min_t(u32, len, 4);
			}
			idle = 0;
		} else if (!idle++) {
			/* the FIFO stalled: time the stall from here */
			start = get_timer(0);
		} else if (!(idle % 4096) &&
			   get_timer(start) > DATA_TIMEOUT_MS) {
			/* get_timer() is a 64-bit division: not every poll */
			return -ETIMEDOUT;
		}
	}

	start = get_timer(0);
	for (;;) {
		st = readl(priv->base + SDCC_STATUS);
		if (st & ST_DATA_ERR)
			goto err;
		if (st & ST_DATAEND)
			break;
		if (get_timer(start) > DATA_TIMEOUT_MS)
			return -ETIMEDOUT;
	}
	sdcc_wr(priv, CLEAR_ALL, SDCC_CLEAR);
	return 0;

err:
	sdcc_wr(priv, CLEAR_ALL, SDCC_CLEAR);
	debug("sdcc: data error, status %#x\n", st);
	return (st & ST_DATATIMEOUT) ? -ETIMEDOUT : -EILSEQ;
}

static int msm_sdcc_send_cmd(struct udevice *dev, struct mmc_cmd *cmd,
			     struct mmc_data *data)
{
	struct msm_sdcc_priv *priv = dev_get_priv(dev);
	u32 c = cmd->cmdidx | CMD_ENABLE;
	int ret;

	sdcc_wr(priv, CLEAR_ALL, SDCC_CLEAR);

	if (cmd->resp_type & MMC_RSP_PRESENT)
		c |= CMD_RESPONSE;
	if (cmd->resp_type & MMC_RSP_136)
		c |= CMD_LONGRSP;

	if (data) {
		u32 dc = DC_ENABLE | (data->blocksize << 4);

		if (data->flags & MMC_DATA_READ)
			dc |= DC_READ;
		sdcc_wr(priv, 0xffffffff, SDCC_DATATIMER);
		sdcc_wr(priv, data->blocks * data->blocksize, SDCC_DATALENGTH);
		sdcc_wr(priv, dc, SDCC_DATACTRL);
		c |= CMD_DATCMD;
	}

	sdcc_wr(priv, cmd->cmdarg, SDCC_ARGUMENT);
	sdcc_wr(priv, c, SDCC_COMMAND);

	ret = sdcc_wait_cmd(priv, cmd);
	if (!ret && data)
		ret = sdcc_pio(priv, data);
	if (ret && data)
		sdcc_wr(priv, 0, SDCC_DATACTRL);

	return ret;
}

static int msm_sdcc_set_ios(struct udevice *dev)
{
	struct msm_sdcc_plat *plat = dev_get_plat(dev);
	struct msm_sdcc_priv *priv = dev_get_priv(dev);
	struct mmc *mmc = &plat->mmc;
	u32 clk = CLK_FLOWENA | CLK_SELECT_IN;

	if (mmc->clock) {
		if (!msm_sdcc_set_clock((unsigned long)priv->base, mmc->clock))
			debug("sdcc: card clock %u Hz\n", mmc->clock);
		clk |= CLK_ENABLE;
	}
	if (mmc->bus_width == 4)
		clk |= CLK_WIDEBUS_4;

	if (clk != priv->clkreg) {
		sdcc_wr(priv, clk, SDCC_CLOCK);
		priv->clkreg = clk;
		udelay(10);
	}

	return 0;
}

static int msm_sdcc_get_cd(struct udevice *dev)
{
	/* card detect is on the CPLD; assume a card */
	return 1;
}

static const struct dm_mmc_ops msm_sdcc_ops = {
	.send_cmd = msm_sdcc_send_cmd,
	.set_ios = msm_sdcc_set_ios,
	.get_cd = msm_sdcc_get_cd,
};

static int msm_sdcc_probe(struct udevice *dev)
{
	struct mmc_uclass_priv *upriv = dev_get_uclass_priv(dev);
	struct msm_sdcc_plat *plat = dev_get_plat(dev);
	struct msm_sdcc_priv *priv = dev_get_priv(dev);
	struct mmc_config *cfg = &plat->cfg;
	int ret;

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -EINVAL;

	cfg->name = dev->name;
	cfg->voltages = MMC_VDD_27_28 | MMC_VDD_28_29 | MMC_VDD_29_30;
	cfg->host_caps = MMC_MODE_HS | MMC_MODE_HS_52MHz;
	cfg->f_min = 400000;
	cfg->f_max = 25000000;
	cfg->b_max = 256;
	ret = mmc_of_parse(dev, cfg);
	if (ret)
		return ret;

	sdcc_wr(priv, 0, SDCC_MASK0);
	sdcc_wr(priv, 0, SDCC_MASK1);
	sdcc_wr(priv, CLEAR_ALL, SDCC_CLEAR);
	sdcc_wr(priv, 0, SDCC_DATACTRL);
	sdcc_wr(priv, PWR_UP, SDCC_POWER);
	mdelay(1);
	sdcc_wr(priv, PWR_ON, SDCC_POWER);
	mdelay(1);

	upriv->mmc = &plat->mmc;
	upriv->mmc->dev = dev;

	return 0;
}

static int msm_sdcc_bind(struct udevice *dev)
{
	struct msm_sdcc_plat *plat = dev_get_plat(dev);

	return mmc_bind(dev, &plat->mmc, &plat->cfg);
}

static const struct udevice_id msm_sdcc_ids[] = {
	{ .compatible = "qcom,msm7x01-sdcc" },
	{ }
};

U_BOOT_DRIVER(msm7x01_sdcc) = {
	.name = "msm7x01_sdcc",
	.id = UCLASS_MMC,
	.of_match = msm_sdcc_ids,
	.ops = &msm_sdcc_ops,
	.bind = msm_sdcc_bind,
	.probe = msm_sdcc_probe,
	.priv_auto = sizeof(struct msm_sdcc_priv),
	.plat_auto = sizeof(struct msm_sdcc_plat),
};
