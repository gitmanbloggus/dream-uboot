/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * HTC Dream (T-Mobile G1), Qualcomm MSM7201A
 */
#ifndef __CONFIG_HTC_DREAM_H
#define __CONFIG_HTC_DREAM_H

#define CFG_SYS_SDRAM_BASE	0x10000000

/*
 * udelay() runs schedule() once per CFG_WD_PERIOD us: keep that short so
 * the trackball's cyclic poll sees every Gray-code edge (2 ms apart in
 * dreamyemu) while bootmenu sleeps in mdelay(10).
 */
#define CFG_WD_PERIOD		250

/*
 * EBI1 holds 0x10000000-0x16500000 for Linux.  zImage is loaded high and
 * decompresses itself to 0x10008000, where U-Boot itself starts (it has
 * relocated to the top of RAM by then).
 */
#define CFG_EXTRA_ENV_SETTINGS \
	"kernel_addr_r=0x10800000\0" \
	"fdt_addr_r=0x11800000\0" \
	"fdtoverlay_addr_r=0x11900000\0" \
	"ramdisk_addr_r=0x11a00000\0" \
	"scriptaddr=0x11700000\0" \
	"pxefile_addr_r=0x11600000\0" \
	"fdtfile=qcom-msm7201a-htc-dream.dtb\0" \
	"bootm_size=0x06000000\0" \
	"fdt_high=0xffffffff\0" \
	"bootsel_delay=5\0"

#endif
