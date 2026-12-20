// SPDX-License-Identifier: GPL-2.0+
/*
 * bootsel: a boot image selector for the HTC Dream.
 *
 * Scans the SD card's first partition (/ and /boot) for Android boot
 * images, turns each into a bootmenu entry (fatload + bootm), adds the
 * fixed entries and runs bootmenu.  The last choice becomes the default
 * (saved to the environment only when it changes).
 */

#include <command.h>
#include <asm/cache.h>
#include <env.h>
#include <fs.h>
#include <log.h>
#include <malloc.h>
#include <vsprintf.h>
#include <linux/ctype.h>
#include <linux/string.h>

#define BOOTSEL_DEV	"mmc"
#define BOOTSEL_PART	"0:1"
#define BOOTSEL_MAX	24
#define ABOOT_MAGIC	"ANDROID!"

static const char *const bootsel_dirs[] = { "/", "/boot" };

static bool has_img_suffix(const char *name)
{
	size_t n = strlen(name);

	return n > 4 && !strcasecmp(name + n - 4, ".img");
}

/* Android boot image? Fill in the header's board name if there is one. */
static bool is_bootimg(const char *path, char *bname, size_t blen)
{
	char hdr[0x40] __aligned(ARCH_DMA_MINALIGN);
	loff_t got;
	int i;

	if (fs_set_blk_dev(BOOTSEL_DEV, BOOTSEL_PART, FS_TYPE_ANY))
		return false;
	if (fs_read(path, (ulong)hdr, 0, sizeof(hdr), &got) ||
	    got < sizeof(hdr) || memcmp(hdr, ABOOT_MAGIC, 8))
		return false;

	/* boot_img_hdr_v0.name: 16 bytes at 0x30 */
	for (i = 0; i < 16 && i < blen - 1 && hdr[0x30 + i]; i++)
		bname[i] = isprint(hdr[0x30 + i]) ? hdr[0x30 + i] : '?';
	bname[i] = '\0';

	return true;
}

static int add_entry(int n, const char *title, const char *cmd)
{
	char var[16];
	char *val;

	val = malloc(strlen(title) + strlen(cmd) + 2);
	if (!val)
		return n;
	sprintf(val, "%s=%s", title, cmd);
	snprintf(var, sizeof(var), "bootmenu_%d", n);
	env_set(var, val);
	free(val);

	return n + 1;
}

/* the command an entry runs: remember it as the default, then boot */
static void entry_cmd(char *buf, size_t len, int n, const char *action)
{
	snprintf(buf, len,
		 "if test \"${bootmenu_default}\" != %d; then "
		 "setenv bootmenu_default %d; saveenv; fi; %s",
		 n, n, action);
}

static int scan_images(int n)
{
	char path[FS_DIRENT_NAME_LEN + 8], title[96], bname[17];
	char action[FS_DIRENT_NAME_LEN + 96], cmd[sizeof(action) + 96];
	char *found[BOOTSEL_MAX];
	int nfound = 0, d, i;

	for (d = 0; d < ARRAY_SIZE(bootsel_dirs); d++) {
		struct fs_dir_stream *dirs;
		struct fs_dirent *de;

		if (fs_set_blk_dev(BOOTSEL_DEV, BOOTSEL_PART, FS_TYPE_ANY))
			return n;
		dirs = fs_opendir(bootsel_dirs[d]);
		if (!dirs)
			continue;
		while ((de = fs_readdir(dirs)) && nfound < BOOTSEL_MAX) {
			if (de->type != FS_DT_REG || !has_img_suffix(de->name))
				continue;
			snprintf(path, sizeof(path), "%s%s%s", bootsel_dirs[d],
				 d ? "/" : "", de->name);
			found[nfound] = strdup(path);
			if (found[nfound])
				nfound++;
		}
		fs_closedir(dirs);
	}

	/* fs_read needs the directory streams closed: check headers now */
	for (i = 0; i < nfound; i++) {
		if (is_bootimg(found[i], bname, sizeof(bname))) {
			if (*bname && strcmp(bname, "u-boot"))
				snprintf(title, sizeof(title), "%s  (%s)",
					 found[i], bname);
			else
				snprintf(title, sizeof(title), "%s", found[i]);
			if (strcmp(bname, "u-boot")) {
				snprintf(action, sizeof(action),
					 "fatload " BOOTSEL_DEV " " BOOTSEL_PART
					 " ${loadaddr} %s && bootm ${loadaddr}",
					 found[i]);
				entry_cmd(cmd, sizeof(cmd), n, action);
				n = add_entry(n, title, cmd);
			}
		}
		free(found[i]);
	}

	return n;
}

/*
 * iPhoneOS (XNU) on the SD card: /xnu/kernel.mo (decrypted kernelcache
 * Mach-O), /xnu/devtree.img2, /xnu/xmon.bin (S5L8900 translation monitor)
 * and optionally /xnu/restore.hfs (ramdisk root).  See ios-port/.
 */
#define XNU_DIR "/xnu/"

static bool sd_has(const char *path)
{
	return !fs_set_blk_dev(BOOTSEL_DEV, BOOTSEL_PART, FS_TYPE_ANY) &&
	       fs_exists(path);
}

static int add_xnu(int n)
{
	bool rd;
	char cmd[256];

	if (!sd_has(XNU_DIR "kernel.mo") || !sd_has(XNU_DIR "devtree.img2") ||
	    !sd_has(XNU_DIR "xmon.bin"))
		return n;
	rd = sd_has(XNU_DIR "restore.hfs");
	if (!env_get("xnu_bootargs"))
		env_set("xnu_bootargs", rd ? "rd=md0 -v serial=3" : "-v serial=3");
	env_set("xnu_boot",
		"fatload " BOOTSEL_DEV " " BOOTSEL_PART " 0x11000000 " XNU_DIR "kernel.mo && "
		"fatload " BOOTSEL_DEV " " BOOTSEL_PART " 0x11800000 " XNU_DIR "devtree.img2 && "
		"fatload " BOOTSEL_DEV " " BOOTSEL_PART " 0x11c00000 " XNU_DIR "xmon.bin && "
		"if fatload " BOOTSEL_DEV " " BOOTSEL_PART " 0x12000000 " XNU_DIR "restore.hfs; then "
		"bootxnu 0x11000000 0x11800000 0x11c00000 0x12000000 ${filesize}; else "
		"bootxnu 0x11000000 0x11800000 0x11c00000; fi");
	entry_cmd(cmd, sizeof(cmd), n, "run xnu_boot");
	return add_entry(n, rd ? "iPhoneOS 1.1.5 (XNU, ramdisk)" : "iPhoneOS 1.1.5 (XNU)",
			 cmd);
}

static int do_bootsel(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	char cmd[256];
	int n = 0, nimg, i;
	char var[16];

	/* drop a previous run's entries */
	for (i = 0; i < 64; i++) {
		snprintf(var, sizeof(var), "bootmenu_%d", i);
		if (!env_get(var))
			break;
		env_set(var, NULL);
	}

	n = scan_images(n);
	n = add_xnu(n);
	nimg = n;

	entry_cmd(cmd, sizeof(cmd), n, "bootflow scan -lb");
	n = add_entry(n, "Standard boot (extlinux)", cmd);
	n = add_entry(n, "HBOOT fastboot", "reboot bootloader");
	n = add_entry(n, "Recovery", "reboot recovery");
	n = add_entry(n, "U-Boot shell", "echo; echo type 'bootsel' for the menu");
	n = add_entry(n, "Power off", "poweroff");

	printf("bootsel: %d boot image%s on " BOOTSEL_DEV " " BOOTSEL_PART "\n",
	       nimg, nimg == 1 ? "" : "s");

	if (!nimg) {
		printf("bootsel: no images, SD diagnostics:\n");
		run_command("echo ${sdc2_log}; mmc rescan; mmc info", 0);
		run_command("sleep 10", 0);
	}

	/* a stale default (an image that is gone) falls back to the first */
	i = env_get_ulong("bootmenu_default", 10, 0);
	if (i >= n)
		env_set("bootmenu_default", "0");

	return run_command("bootmenu ${bootsel_delay}", 0) ?
	       CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(bootsel, 1, 0, do_bootsel,
	   "choose a boot image from the SD card",
	   "- list the Android boot images in " BOOTSEL_DEV " " BOOTSEL_PART
	   " (/ and /boot)\n"
	   "    and boot the one chosen; the choice is remembered");
