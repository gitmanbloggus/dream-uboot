// SPDX-License-Identifier: GPL-2.0+
/*
 * HTC Dream (T-Mobile G1, "trout"), Qualcomm MSM7201A
 *
 * U-Boot runs as the kernel of an Android boot image: HBOOT has set up
 * SDRAM, the clocks, MDDI and UART3 and jumps here with the MMU off.
 */

#include <command.h>
#include <env.h>
#include <fdtdec.h>
#include <init.h>
#include <hang.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <asm/io.h>
#include <asm/setup.h>
#include <asm/global_data.h>
#include "proc_comm.h"

DECLARE_GLOBAL_DATA_PTR;

/* where HBOOT leaves its ATAGs (r2) */
#define HBOOT_ATAGS		0x10000100

int dram_init(void)
{
	return fdtdec_setup_mem_size_base();
}

int dram_init_banksize(void)
{
	return fdtdec_setup_memory_banksize();
}

/*
 * The microSD slot (SDC2): pins 62-67 to alt2, gp6 at 2.85 V, the
 * controller's clocks on.  As the mainline DT's sdc2_default state and
 * vreg_gp6 do it.
 */
static char sdc2_log[96];
static int sdc2_len;
#define SDLOG(...) (sdc2_len += snprintf(sdc2_log + sdc2_len, \
		    sizeof(sdc2_log) - sdc2_len, __VA_ARGS__))

static int sdc2_failed;

static void dream_sdc2_power(void)
{
	static const u32 pins[] = {
		TLMM_CFG(62, 2, 1, TLMM_PULL_NONE, 8),
		TLMM_CFG(63, 2, 1, TLMM_PULL_UP, 8),
		TLMM_CFG(64, 2, 1, TLMM_PULL_UP, 8),
		TLMM_CFG(65, 2, 1, TLMM_PULL_UP, 8),
		TLMM_CFG(66, 2, 1, TLMM_PULL_UP, 4),
		TLMM_CFG(67, 2, 1, TLMM_PULL_UP, 4),
	};
	u32 a, b;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(pins); i++) {
		a = pins[i];
		ret = proc_comm(PCOM_RPC_GPIO_TLMM_CONFIG_EX, &a, NULL);
		if (ret) {
			SDLOG("pin%d:%d ", 62 + i, ret);
			sdc2_failed = 1;
		}
	}

	a = PCOM_VREG_GP6;
	b = 2850;
	ret = proc_comm(PCOM_VREG_SET_LEVEL, &a, &b);
	a = PCOM_VREG_GP6;
	b = 1;
	SDLOG("sdc2: gp6 level %d", ret);
	ret = proc_comm(PCOM_VREG_SWITCH, &a, &b);
	SDLOG(", on %d", ret);
	if (ret)
		sdc2_failed = 1;

	a = PCOM_SDC2_PCLK;
	ret = proc_comm(PCOM_CLKCTL_RPC_ENABLE, &a, NULL);
	SDLOG(", pclk %d", ret);
	a = PCOM_SDC2_CLK;
	ret = proc_comm(PCOM_CLKCTL_RPC_ENABLE, &a, NULL);
	SDLOG(", clk %d", ret);
}

int board_init(void)
{
	gd->bd->bi_boot_params = HBOOT_ATAGS;
	dream_sdc2_power();

	return 0;
}

/* SDC2's card clock is set by the modem; the SDCC driver calls this */
int msm_sdcc_set_clock(unsigned long base, unsigned int hz)
{
	u32 id, rate = hz;

	if (base != 0xa0500000)
		return -ENODEV;
	id = PCOM_SDC2_CLK;

	{
		int r = proc_comm(PCOM_CLKCTL_RPC_SET_RATE, &id, &rate);

		if (r)
			printf("sdc2: set rate %u Hz: %d\n", hz, r);
		return r;
	}
}

/*
 * HBOOT's ATAGs: bootm writes its own list over them at HBOOT_ATAGS, so
 * keep a copy.  Its tags other than core/mem/cmdline/initrd (the MSM
 * partition table, board and SMI info...) are passed on to the next
 * kernel; the old trout kernels need them, mainline ones boot from the
 * DT and ignore ATAGs.
 */
#define HBOOT_TAGS_MAX	8192
static u32 hboot_tags[HBOOT_TAGS_MAX / 4];

static void dream_save_hboot_tags(void)
{
	struct tag *t = (struct tag *)HBOOT_ATAGS;
	u8 *out = (u8 *)hboot_tags;
	size_t used = 0, len;
	int n;

	if (t->hdr.tag != ATAG_CORE)
		return;

	for (n = 0; t->hdr.size && n < 64; n++, t = tag_next(t)) {
		switch (t->hdr.tag) {
		case ATAG_CMDLINE:
			/* HBOOT's command line (board_trout.*, androidboot.*) */
			env_set("hboot_bootargs", t->u.cmdline.cmdline);
			env_set("bootargs", t->u.cmdline.cmdline);
			continue;
		case ATAG_CORE:
		case ATAG_MEM:
		case ATAG_INITRD:
		case ATAG_INITRD2:
			continue;
		}
		len = t->hdr.size * 4;
		if (used + len + 8 > sizeof(hboot_tags))
			break;
		memcpy(out + used, t, len);
		used += len;
	}
	memset(out + used, 0, 8);	/* ATAG_NONE */
}

void setup_board_tags(struct tag **in_params)
{
	struct tag *src = (struct tag *)hboot_tags;
	struct tag *dst = *in_params;

	for (; src->hdr.size; src = tag_next(src)) {
		memcpy(dst, src, src->hdr.size * 4);
		dst = tag_next(dst);
	}
	*in_params = dst;
}

int dreamkeys_register(void);

int board_late_init(void)
{
	dream_save_hboot_tags();
	if (sdc2_failed) {
		/* the modem was not ready at board_init: power the slot now */
		sdc2_failed = 0;
		sdc2_len = 0;
		dream_sdc2_power();
		if (sdc2_failed)
			printf("sdc2: power-up failed: %s\n", sdc2_log);
		run_command("mmc rescan", 0);
	}
	env_set("sdc2_log", sdc2_log);

	/*
	 * The phone's keys and panel join the serial console.  Serial input
	 * only when UART3 is really in use: with no cable its RX line floats
	 * on the ExtUSB connector and the noise reads as keystrokes, which
	 * cancels autoboot and drives bootmenu.  HBOOT says disable_uart3=0
	 * when it is on (the emulator does); serial_input=1 forces it.
	 */
	if (!dreamkeys_register()) {
		const char *hb = env_get("hboot_bootargs");
		bool ser = env_get_yesno("serial_input") == 1 ||
			   (hb && strstr(hb, "board_trout.disable_uart3=0"));

		env_set("stdin", ser ? "serial,dreamkeys" : "dreamkeys");
	}
	if (IS_ENABLED(CONFIG_VIDEO)) {
		env_set("stdout", "serial,vidconsole");
		env_set("stderr", "serial,vidconsole");
	}

	return 0;
}

static void dream_restart(u32 reason)
{
	proc_comm(PCOM_RESET_CHIP, &reason, NULL);
	mdelay(1000);
}

void reset_cpu(void)
{
	dream_restart(RESTART_REASON_NORMAL);
	hang();
}

static int do_reboot_reason(struct cmd_tbl *cmdtp, int flag, int argc,
			    char *const argv[])
{
	u32 reason = RESTART_REASON_NORMAL;

	if (argc > 1 && !strcmp(argv[1], "bootloader"))
		reason = RESTART_REASON_BOOTLOADER;
	else if (argc > 1 && !strcmp(argv[1], "recovery"))
		reason = RESTART_REASON_RECOVERY;
	else if (argc > 1)
		return CMD_RET_USAGE;

	dream_restart(reason);
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(reboot, 2, 0, do_reboot_reason,
	   "restart the phone through the modem",
	   "[bootloader|recovery] - restart into HBOOT's fastboot, recovery,\n"
	   "    or a normal boot");

int do_poweroff(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	proc_comm(PCOM_POWER_DOWN, NULL, NULL);
	mdelay(1000);
	return CMD_RET_FAILURE;
}
