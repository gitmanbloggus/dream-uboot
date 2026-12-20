// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm MSM7x01 legacy UART (UART1-3), polled.
 *
 * Register layout from Linux's msm_serial.c.  The baud rate generator is
 * left as the boot loader set it (on the HTC Dream, HBOOT: 115200 8N1).
 */

#include <dm.h>
#include <serial.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/errno.h>

#define UART_SR		0x08
#define  SR_RX_READY	BIT(0)
#define  SR_TX_READY	BIT(2)
#define  SR_TX_EMPTY	BIT(3)
#define UART_TF		0x0c
#define UART_RF		0x0c
#define UART_CR		0x10
#define  CR_RX_EN	BIT(0)
#define  CR_TX_EN	BIT(2)

struct msm_uart_priv {
	void __iomem *base;
};

static int msm_uart_putc(struct udevice *dev, const char ch)
{
	struct msm_uart_priv *priv = dev_get_priv(dev);

	if (!(readl(priv->base + UART_SR) & SR_TX_READY))
		return -EAGAIN;
	writel(ch, priv->base + UART_TF);

	return 0;
}

static int msm_uart_getc(struct udevice *dev)
{
	struct msm_uart_priv *priv = dev_get_priv(dev);

	if (!(readl(priv->base + UART_SR) & SR_RX_READY))
		return -EAGAIN;

	return readl(priv->base + UART_RF) & 0xff;
}

static int msm_uart_pending(struct udevice *dev, bool input)
{
	struct msm_uart_priv *priv = dev_get_priv(dev);
	u32 sr = readl(priv->base + UART_SR);

	if (input)
		return !!(sr & SR_RX_READY);

	return !(sr & SR_TX_EMPTY);
}

static int msm_uart_setbrg(struct udevice *dev, int baudrate)
{
	return 0;
}

static int msm_uart_probe(struct udevice *dev)
{
	struct msm_uart_priv *priv = dev_get_priv(dev);

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -EINVAL;

	/* CR is write-only: setting the enable bits again is harmless */
	writel(CR_RX_EN | CR_TX_EN, priv->base + UART_CR);

	return 0;
}

static const struct dm_serial_ops msm_uart_ops = {
	.putc = msm_uart_putc,
	.getc = msm_uart_getc,
	.pending = msm_uart_pending,
	.setbrg = msm_uart_setbrg,
};

static const struct udevice_id msm_uart_ids[] = {
	{ .compatible = "qcom,msm-uart" },
	{ }
};

U_BOOT_DRIVER(serial_msm_uart) = {
	.name = "serial_msm_uart",
	.id = UCLASS_SERIAL,
	.of_match = msm_uart_ids,
	.priv_auto = sizeof(struct msm_uart_priv),
	.probe = msm_uart_probe,
	.ops = &msm_uart_ops,
	.flags = DM_FLAG_PRE_RELOC,
};
