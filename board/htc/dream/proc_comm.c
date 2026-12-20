// SPDX-License-Identifier: GPL-2.0+
/*
 * MSM7x01 proc_comm, polled.
 *
 * Protocol from the Android msm kernels (arch/arm/mach-msm/proc_comm.c,
 * Copyright (C) 2007-2008 Google, Inc.) by way of the mainline port's
 * drivers/soc/qcom/msm_proc_comm.c.
 */

#include <time.h>
#include <asm/io.h>
#include <linux/errno.h>
#include <time.h>
#include <asm/global_data.h>
#include "proc_comm.h"

DECLARE_GLOBAL_DATA_PTR;

#define PCOM_BASE		0x01f00000
#define PCOM_DOORBELL		0xc0100418

#define APP_COMMAND		(PCOM_BASE + 0x00)
#define APP_STATUS		(PCOM_BASE + 0x04)
#define APP_DATA1		(PCOM_BASE + 0x08)
#define APP_DATA2		(PCOM_BASE + 0x0c)
#define MDM_STATUS		(PCOM_BASE + 0x14)

#define PCOM_CMD_IDLE		0
#define PCOM_CMD_DONE		1
#define PCOM_READY		1
#define PCOM_CMD_FAIL		4

/*
 * Before the timer is up (board_init_f) get_timer() is not usable, so
 * count iterations: a million readl()s is well over the 2 s the kernel
 * allows.
 */
static int pcom_wait(unsigned long reg, u32 want)
{
	unsigned int n;
	ulong start;

	if (gd->flags & GD_FLG_RELOC) {
		/* the modem can take a while right after HBOOT: 2 s, timed */
		start = get_timer(0);
		while (get_timer(start) < 2000)
			if (readl(reg) == want)
				return 0;
		return -ETIMEDOUT;
	}
	for (n = 0; n < 30000000; n++)
		if (readl(reg) == want)
			return 0;
	return -ETIMEDOUT;
}

int proc_comm(u32 cmd, u32 *data1, u32 *data2)
{
	int ret;

	ret = pcom_wait(MDM_STATUS, PCOM_READY);
	if (ret)
		return ret;

	writel(cmd, APP_COMMAND);
	writel(data1 ? *data1 : 0, APP_DATA1);
	writel(data2 ? *data2 : 0, APP_DATA2);
	writel(1, PCOM_DOORBELL);

	ret = pcom_wait(APP_COMMAND, PCOM_CMD_DONE);
	if (ret)
		return ret;

	if (readl(APP_STATUS) == PCOM_CMD_FAIL) {
		ret = -EIO;
	} else {
		if (data1)
			*data1 = readl(APP_DATA1);
		if (data2)
			*data2 = readl(APP_DATA2);
	}
	writel(PCOM_CMD_IDLE, APP_COMMAND);

	return ret;
}
