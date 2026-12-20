/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * MSM7x01 proc_comm: a mailbox in SMEM through which the modem (AMSS)
 * switches clocks, rails and pins for the applications processor.
 */
#ifndef __DREAM_PROC_COMM_H
#define __DREAM_PROC_COMM_H

#include <linux/types.h>

#define PCOM_RESET_CHIP			3
#define PCOM_POWER_DOWN			10
#define PCOM_CLKCTL_RPC_ENABLE		20
#define PCOM_CLKCTL_RPC_DISABLE		21
#define PCOM_CLKCTL_RPC_SET_RATE	24
#define PCOM_VREG_SWITCH		30
#define PCOM_VREG_SET_LEVEL		31
#define PCOM_RPC_GPIO_TLMM_CONFIG_EX	37

#define PCOM_SDC2_CLK			21
#define PCOM_SDC2_PCLK			22

#define PCOM_VREG_GP6			23

/* PCOM_RPC_GPIO_TLMM_CONFIG_EX word */
#define TLMM_CFG(gpio, func, out, pull, drv_ma)			\
	(((func) & 0xf) | (((gpio) & 0x3ff) << 4) |		\
	 ((out) ? BIT(14) : 0) | (((pull) & 3) << 15) |		\
	 ((((drv_ma) / 2 - 1) & 0xf) << 17))
#define TLMM_PULL_NONE		0
#define TLMM_PULL_DOWN		1
#define TLMM_PULL_KEEPER	2
#define TLMM_PULL_UP		3

/* restart reasons HBOOT reads after PCOM_RESET_CHIP */
#define RESTART_REASON_BOOTLOADER	0x77665500
#define RESTART_REASON_NORMAL		0x77665501
#define RESTART_REASON_RECOVERY		0x77665502

int proc_comm(u32 cmd, u32 *data1, u32 *data2);

#endif
