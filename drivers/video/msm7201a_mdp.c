// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm MSM7201A: a frame buffer in RAM pushed to an MDDI panel by the
 * MDP's DMA2 channel.
 *
 * The boot loader (HBOOT) has the MDP, the MDDI host and the panel up;
 * the panel keeps its own frame memory, so U-Boot only starts DMA2
 * transfers of whatever changed.  Register use follows the mainline
 * port's msm7201a-mddi-fb driver.
 */

#include <dm.h>
#include <log.h>
#include <time.h>
#include <video.h>
#include <cpu_func.h>
#include <asm/cache.h>
#include <linux/kernel.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/errno.h>

#define MDP_INTR_STATUS		0x00024
#define MDP_INTR_CLEAR		0x00028
#define MDP_DMA2_DONE		BIT(2)
#define MDP_DMA2_START		0x10044
#define MDP_DMA2_CONFIG		0x10180
#define MDP_DMA2_SIZE		0x10184
#define MDP_DMA2_IBUF_ADDR	0x10188
#define MDP_DMA2_IBUF_STRIDE	0x1018c
#define MDP_DMA2_OUT_XY		0x10194
#define MDP_MDDI_PARAM_WR_SEL	0x101a0
#define MDP_MDDI_PARAM		0x101a4

#define DMA_IBUF_NONCONTIGUOUS	BIT(21)
#define DMA_IBUF_FORMAT_RGB565	BIT(20)
#define DMA_DITHER_EN		BIT(17)
#define DMA_OUT_SEL_MDDI	BIT(14)
#define DMA_PACK_PATTERN_RGB	(0x21 << 8)
#define DMA_PACK_TIGHT		BIT(6)
#define DMA_DSTC0G_6BITS	BIT(1)
#define DMA_DSTC1B_6BITS	BIT(3)
#define DMA_DSTC2R_6BITS	BIT(5)

#define MDDI_VDO_PACKET_DESC	0x5666
#define MDDI_VDO_PACKET_PRIM	0x00c3
#define MDDI_CMD		0x0000
#define MDDI_CMD_LINK_ACTIVE	0x0900

#define DMA2_TIMEOUT_MS		100

struct msm_mdp_priv {
	void __iomem *mdp;
	void __iomem *mddi;
	bool busy;
	int pend_y1, pend_y2;	/* rows changed since the last transfer */
};

static int msm_mdp_wait(struct msm_mdp_priv *priv)
{
	ulong start = get_timer(0);

	if (!priv->busy)
		return 0;
	while (!(readl(priv->mdp + MDP_INTR_STATUS) & MDP_DMA2_DONE)) {
		if (get_timer(start) > DMA2_TIMEOUT_MS) {
			priv->busy = false;
			return -ETIMEDOUT;
		}
	}
	writel(MDP_DMA2_DONE, priv->mdp + MDP_INTR_CLEAR);
	priv->busy = false;

	return 0;
}

static bool msm_mdp_busy(struct msm_mdp_priv *priv)
{
	if (priv->busy &&
	    (readl(priv->mdp + MDP_INTR_STATUS) & MDP_DMA2_DONE)) {
		writel(MDP_DMA2_DONE, priv->mdp + MDP_INTR_CLEAR);
		priv->busy = false;
	}

	return priv->busy;
}

/*
 * Called by video_sync() before it flushes the cache and as often as the
 * console draws: collect the damaged rows, and start a DMA2 transfer of
 * them (flushing them first) only when none is running.  Never waits, so
 * the trackball's cyclic poll keeps running; video_idle() calls back
 * every few ms and sends what piled up meanwhile.
 */
static int msm_mdp_sync(struct udevice *dev)
{
	struct video_priv *uc_priv = dev_get_uclass_priv(dev);
	struct msm_mdp_priv *priv = dev_get_priv(dev);
	ulong start, end;
	int y1, y2;

#ifdef CONFIG_VIDEO_DAMAGE
	y1 = uc_priv->damage.ystart;
	y2 = uc_priv->damage.yend;
#else
	y1 = 0;
	y2 = uc_priv->ysize;
#endif
	if (y2 > y1) {
		priv->pend_y1 = min(priv->pend_y1, y1);
		priv->pend_y2 = max(priv->pend_y2, y2);
	}
	if (priv->pend_y2 <= priv->pend_y1 || msm_mdp_busy(priv))
		return 0;
	y1 = priv->pend_y1;
	y2 = min_t(int, priv->pend_y2, uc_priv->ysize);
	priv->pend_y1 = uc_priv->ysize;
	priv->pend_y2 = 0;

	start = (ulong)uc_priv->fb + y1 * uc_priv->line_length;
	end = (ulong)uc_priv->fb + y2 * uc_priv->line_length;
	flush_dcache_range(ALIGN_DOWN(start, ARCH_DMA_MINALIGN),
			   ALIGN(end, ARCH_DMA_MINALIGN));

	writel(MDDI_CMD_LINK_ACTIVE, priv->mddi + MDDI_CMD);
	writel((y2 - y1) << 16 | uc_priv->xsize, priv->mdp + MDP_DMA2_SIZE);
	writel(start, priv->mdp + MDP_DMA2_IBUF_ADDR);
	writel(uc_priv->line_length, priv->mdp + MDP_DMA2_IBUF_STRIDE);
	writel(y1 << 16, priv->mdp + MDP_DMA2_OUT_XY);
	writel(0, priv->mdp + MDP_MDDI_PARAM_WR_SEL);
	writel(MDDI_VDO_PACKET_DESC << 16 | MDDI_VDO_PACKET_PRIM,
	       priv->mdp + MDP_MDDI_PARAM);
	writel(DMA_IBUF_NONCONTIGUOUS | DMA_IBUF_FORMAT_RGB565 |
	       DMA_DITHER_EN | DMA_OUT_SEL_MDDI | DMA_PACK_PATTERN_RGB |
	       DMA_PACK_TIGHT | DMA_DSTC0G_6BITS | DMA_DSTC1B_6BITS |
	       DMA_DSTC2R_6BITS, priv->mdp + MDP_DMA2_CONFIG);
	writel(MDP_DMA2_DONE, priv->mdp + MDP_INTR_CLEAR);
	writel(0, priv->mdp + MDP_DMA2_START);
	priv->busy = true;

	return 0;
}

static int msm_mdp_remove(struct udevice *dev)
{
	struct msm_mdp_priv *priv = dev_get_priv(dev);
	int ret;

	/* send what is still pending, then leave the MDP idle for Linux */
	ret = msm_mdp_wait(priv);
	msm_mdp_sync(dev);

	return ret ?: msm_mdp_wait(priv);
}

static int msm_mdp_probe(struct udevice *dev)
{
	struct video_priv *uc_priv = dev_get_uclass_priv(dev);
	struct msm_mdp_priv *priv = dev_get_priv(dev);

	priv->mdp = dev_read_addr_index_ptr(dev, 0);
	priv->mddi = dev_read_addr_index_ptr(dev, 1);
	if (!priv->mdp || !priv->mddi)
		return -EINVAL;

	uc_priv->xsize = dev_read_u32_default(dev, "width", 320);
	uc_priv->ysize = dev_read_u32_default(dev, "height", 480);
	uc_priv->bpix = VIDEO_BPP16;
	uc_priv->line_length = uc_priv->xsize * 2;
	/* the sync op flushes exactly what it sends */
	video_set_flush_dcache(dev, false);
	priv->pend_y1 = 0;
	priv->pend_y2 = uc_priv->ysize;

	return 0;
}

static int msm_mdp_bind(struct udevice *dev)
{
	struct video_uc_plat *plat = dev_get_uclass_plat(dev);

	plat->size = dev_read_u32_default(dev, "width", 320) *
		     dev_read_u32_default(dev, "height", 480) * 2;

	return 0;
}

static const struct video_ops msm_mdp_ops = {
	.video_sync = msm_mdp_sync,
};

static const struct udevice_id msm_mdp_ids[] = {
	{ .compatible = "qcom,msm7201a-mdp-dma2-fb" },
	{ }
};

U_BOOT_DRIVER(msm7201a_mdp) = {
	.name = "msm7201a_mdp",
	.id = UCLASS_VIDEO,
	.of_match = msm_mdp_ids,
	.ops = &msm_mdp_ops,
	.bind = msm_mdp_bind,
	.probe = msm_mdp_probe,
	.remove = msm_mdp_remove,
	.priv_auto = sizeof(struct msm_mdp_priv),
	.flags = DM_FLAG_OS_PREPARE,
};
