// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm MSM7x01 timer block: GPT (32 kHz) at +0x00, DGT (TCXO) at
 * +0x10.  U-Boot counts on the DGT, a free-running 32-bit up counter.
 */

#include <dm.h>
#include <timer.h>
#include <asm/io.h>
#include <linux/errno.h>

#define DGT_COUNT	0x14
#define DGT_ENABLE	0x18
#define  TIMER_EN	BIT(0)

struct msm7201a_timer_priv {
	void __iomem *base;
};

static u64 msm7201a_timer_get_count(struct udevice *dev)
{
	struct msm7201a_timer_priv *priv = dev_get_priv(dev);

	return timer_conv_64(readl(priv->base + DGT_COUNT));
}

static int msm7201a_timer_probe(struct udevice *dev)
{
	struct timer_dev_priv *uc_priv = dev_get_uclass_priv(dev);
	struct msm7201a_timer_priv *priv = dev_get_priv(dev);

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -EINVAL;

	uc_priv->clock_rate = dev_read_u32_default(dev, "clock-frequency",
						   19200000);
	writel(TIMER_EN, priv->base + DGT_ENABLE);

	return 0;
}

static const struct timer_ops msm7201a_timer_ops = {
	.get_count = msm7201a_timer_get_count,
};

static const struct udevice_id msm7201a_timer_ids[] = {
	{ .compatible = "qcom,msm7201a-timer" },
	{ }
};

U_BOOT_DRIVER(msm7201a_timer) = {
	.name = "msm7201a_timer",
	.id = UCLASS_TIMER,
	.of_match = msm7201a_timer_ids,
	.priv_auto = sizeof(struct msm7201a_timer_priv),
	.probe = msm7201a_timer_probe,
	.ops = &msm7201a_timer_ops,
	.flags = DM_FLAG_PRE_RELOC,
};
