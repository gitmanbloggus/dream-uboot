// SPDX-License-Identifier: GPL-2.0+
/*
 * bootxnu: boot an iPhoneOS 1.x XNU kernel (decrypted, decompressed Mach-O
 * from a kernelcache) on the HTC Dream, doing iBoot's job:
 *
 *   - copy the Mach-O segments to PA XNU_PHYS (VA XNU_VIRT),
 *   - copy the Apple DeviceTree (raw, or IMG2-wrapped) after the kernel and
 *     fill in what iBoot fills: /memory, /chosen/memory-map DeviceTree,
 *     cpu0 frequencies, debug-enabled,
 *   - build boot_args (Revision 1, Version 4) and enter the kernel with the
 *     MMU and caches off, r0 = boot_args.
 *
 *   bootxnu <macho addr> <devicetree addr> [xmon addr [ramdisk addr size]]
 *
 * A ramdisk (raw HFS+, e.g. the decrypted restore ramdisk) goes right after
 * xmon, below topOfKernelData, and is published the way iBoot does it: a
 * /chosen/memory-map MemoryMapReserved-0 entry renamed "RAMDisk" holding
 * (VA, length).  Boot it with xnu_bootargs "rd=md0 ...".  It is copied last
 * (its destination may overlap where the kernel file was loaded), so load it
 * above the end of that destination.
 *
 * With xmon (ios-port/monitor: the S5L8900 -> MSM7201A translation
 * monitor), the image goes to MON_PA inside [physBase, topOfKernelData) and
 * the arm_init literal XNU's entry code jumps through is pointed at it.
 *
 * The command line comes from ${xnu_bootargs}.  XNU only gets the memory
 * Linux gets (the modem, GPU and ADSP carve-outs stay untouched):
 *   0x10000000-0x16300000  XNU RAM
 *   0x16300000-0x16400000  XNU framebuffer (320x480x32)
 * The same layout as ios-port/tools/mkboot.py.
 */

#include <command.h>
#include <cpu_func.h>
#include <env.h>
#include <irq_func.h>
#include <asm/u-boot-arm.h>
#include <vsprintf.h>
#include <linux/string.h>
#include <linux/types.h>

#define XNU_PHYS	0x10000000UL
#define XNU_VIRT	0xc0000000UL
#define APPS_END	0x16400000UL
#define FB_PA		(APPS_END - 0x100000)
#define FB_W		320
#define FB_H		480
#define FB_BPP		32
#define XNU_MEMSIZE	(FB_PA - XNU_PHYS)

#define MON_PA		0x10700000UL	/* xmon is linked at VA 0xc0700000 */
#define XMON_MAGIC	0x4e4f4d58	/* 'XMON' */

#define PAGE16K(x)	(((x) + 0x3fff) & ~0x3fffUL)

struct xnu_boot_args {
	u16 revision;
	u16 version;
	u32 virt_base;
	u32 phys_base;
	u32 mem_size;
	u32 top_of_kernel_data;
	u32 v_base, v_display, v_row_bytes, v_width, v_height, v_depth;
	u32 machine_type;
	u32 device_tree_p;	/* virtual */
	u32 device_tree_len;
	char cmdline[256];
} __packed;

struct mh32 {
	u32 magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags;
};

struct seg32 {
	u32 cmd, cmdsize;
	char segname[16];
	u32 vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, flags;
};

/* Apple DeviceTree: node = nprops, nchildren, props..., children...;
 * prop = name[32], u32 length (bit 31 = placeholder), value padded to 4. */
struct adt_prop {
	char name[32];
	u32 len;
	u8 val[];
};

static u8 *adt_skip(u8 *n)
{
	u32 np = ((u32 *)n)[0], nc = ((u32 *)n)[1], i;
	u8 *p = n + 8;

	for (i = 0; i < np; i++) {
		struct adt_prop *pr = (struct adt_prop *)p;

		p += sizeof(*pr) + (((pr->len & 0x7fffffff) + 3) & ~3);
	}
	for (i = 0; i < nc; i++)
		p = adt_skip(p);
	return p;
}

static struct adt_prop *adt_prop(u8 *n, const char *name)
{
	u32 np = ((u32 *)n)[0], i;
	u8 *p = n + 8;

	for (i = 0; i < np; i++) {
		struct adt_prop *pr = (struct adt_prop *)p;

		if (!strncmp(pr->name, name, sizeof(pr->name)))
			return pr;
		p += sizeof(*pr) + (((pr->len & 0x7fffffff) + 3) & ~3);
	}
	return NULL;
}

/* child of n called name */
static u8 *adt_child(u8 *n, const char *name)
{
	u32 nc = ((u32 *)n)[1], i;
	u8 *c = n + 8, *p;

	/* skip n's props to reach its first child */
	for (i = 0, p = c; i < ((u32 *)n)[0]; i++) {
		struct adt_prop *pr = (struct adt_prop *)p;

		p += sizeof(*pr) + (((pr->len & 0x7fffffff) + 3) & ~3);
	}
	for (i = 0; i < nc; i++) {
		struct adt_prop *pr = adt_prop(p, "name");

		if (pr && !strcmp((char *)pr->val, name))
			return p;
		p = adt_skip(p);
	}
	return NULL;
}

/*
 * DeviceTree nodes for S5L hardware the Dream doesn't have (or that xmon
 * doesn't model yet): their compatible is overwritten with "disabled" in
 * place, so no driver matches.  Same list as ios-port/tools/mkboot.py.
 */
static const char *const xnu_prune[] = {
	"fmc,", "adm,", "ceata,", "rsecc,", "nand",
	"mbx,", "clcd,", "tv-out,", "mpl-tx,", "lcd,",
	"camin,", "jpeg,", "h264bpd,", "mpvd,",
	"sdio,", "usb-otg,", "usb-device,", "usb-host,", "otgphyctrl,",
	"i2s,", "audio-", "accelerometer,", "als,", "temp-sens,", "pmu,",
	"wdt,", "multi-touch,", "dock,", "charger,",
};

static int adt_prune(u8 *n)
{
	struct adt_prop *pr = adt_prop(n, "compatible");
	u32 nc = ((u32 *)n)[1], i, cnt = 0, len;
	u8 *p;

	if (pr) {
		len = pr->len & 0x7fffffff;
		for (i = 0; i < ARRAY_SIZE(xnu_prune); i++)
			if (!strncmp((char *)pr->val, xnu_prune[i], strlen(xnu_prune[i]))) {
				memset(pr->val, 0, len);
				memcpy(pr->val, "disabled", len < 9 ? len : 9);
				cnt++;
				break;
			}
	}
	/* children start after n's props */
	p = n + 8;
	for (i = 0; i < ((u32 *)n)[0]; i++) {
		struct adt_prop *q = (struct adt_prop *)p;

		p += sizeof(*q) + (((q->len & 0x7fffffff) + 3) & ~3);
	}
	for (i = 0; i < nc; i++) {
		cnt += adt_prune(p);
		p = adt_skip(p);
	}
	return cnt;
}

/* "/a/b:prop" = words */
static int adt_set(u8 *root, const char *path, const u32 *w, int nw)
{
	char buf[64], *s = buf, *tok;
	struct adt_prop *pr;
	u8 *n = root;

	strlcpy(buf, path, sizeof(buf));
	tok = strchr(buf, ':');
	if (!tok)
		return -1;
	*tok++ = 0;
	while (*s == '/')
		s++;
	while (*s) {
		char *e = strchr(s, '/');

		if (e)
			*e = 0;
		n = adt_child(n, s);
		if (!n)
			goto missing;
		s = e ? e + 1 : s + strlen(s);
	}
	pr = adt_prop(n, tok);
	if (!pr || (pr->len & 0x7fffffff) < nw * 4)
		goto missing;
	memcpy(pr->val, w, nw * 4);
	return 0;
missing:
	printf("bootxnu: DeviceTree has no %s\n", path);
	return -1;
}

static int do_bootxnu(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	static const struct { const char *p; u32 hz; } freqs[] = {
		{ "/cpus/cpu0:clock-frequency", 384000000 },
		{ "/cpus/cpu0:bus-frequency", 96000000 },
		{ "/cpus/cpu0:memory-frequency", 96000000 },
		{ "/cpus/cpu0:peripheral-frequency", 48000000 },
		{ "/cpus/cpu0:fixed-frequency", 24000000 },
		{ "/cpus/cpu0:timebase-frequency", 19200000 },
	};
	struct mh32 *mh;
	struct xnu_boot_args *ba;
	ulong kend = 0, entry = 0, dt_pa, ba_pa, top, dt_len;
	u8 *macho, *dt, *cmd, *mon = NULL, *rd = NULL;
	ulong rd_pa = 0, rd_len = 0;
	u32 *mh_mon = NULL;
	u32 w[2], i;
	const char *cl;
	void (*kernel)(struct xnu_boot_args *);

	if (argc < 3)
		return CMD_RET_USAGE;
	macho = (u8 *)hextoul(argv[1], NULL);
	dt = (u8 *)hextoul(argv[2], NULL);
	mh = (struct mh32 *)macho;
	if (mh->magic != 0xfeedface) {
		printf("bootxnu: no 32-bit Mach-O at %p\n", macho);
		return CMD_RET_FAILURE;
	}
	if (!memcmp(dt, "2gmI", 4))		/* IMG2 wrapper */
		dt += 0x400;

	/* the DeviceTree goes after the kernel, so find the kernel's end first */
	cmd = macho + sizeof(*mh);
	for (i = 0; i < mh->ncmds; i++, cmd += ((u32 *)cmd)[1]) {
		struct seg32 *s = (struct seg32 *)cmd;

		if (s->cmd == 1 && s->vmsize && s->vmaddr >= XNU_VIRT &&
		    s->vmaddr + s->vmsize - XNU_VIRT + XNU_PHYS > kend)
			kend = s->vmaddr + s->vmsize - XNU_VIRT + XNU_PHYS;
		if (s->cmd == 5)		/* LC_UNIXTHREAD: r15 */
			entry = ((u32 *)cmd)[4 + 15];
	}
	if (!kend || !entry) {
		printf("bootxnu: no segments or entry point\n");
		return CMD_RET_FAILURE;
	}
	dt_len = adt_skip(dt) - dt;
	dt_pa = PAGE16K(kend);
	ba_pa = PAGE16K(dt_pa + dt_len);
	top = PAGE16K(ba_pa + sizeof(*ba));
	if (argc > 3) {
		mon = (u8 *)hextoul(argv[3], NULL);
		mh_mon = (u32 *)mon;
		if (mh_mon[0] != XMON_MAGIC) {
			printf("bootxnu: no xmon image at %p\n", mon);
			return CMD_RET_FAILURE;
		}
		if (top > MON_PA) {
			printf("bootxnu: kernel data reaches %#lx, past xmon at %#lx\n",
			       top, MON_PA);
			return CMD_RET_FAILURE;
		}
		top = PAGE16K(MON_PA + mh_mon[3]);
		if ((ulong)mon < top + 0x5000) {
			printf("bootxnu: load xmon above %#lx\n", top + 0x5000);
			return CMD_RET_FAILURE;
		}
	}
	if (argc > 5 && mon) {
		rd = (u8 *)hextoul(argv[4], NULL);
		rd_len = hextoul(argv[5], NULL);
		rd_pa = top;
		if (rd_pa + rd_len + 0x5000 > FB_PA) {
			printf("bootxnu: ramdisk too big (%#lx)\n", rd_len);
			return CMD_RET_FAILURE;
		}
		if ((ulong)rd < PAGE16K(rd_pa + rd_len) + 0x5000) {
			printf("bootxnu: load the ramdisk above %#lx\n",
			       PAGE16K(rd_pa + rd_len) + 0x5000);
			return CMD_RET_FAILURE;
		}
	}
	if ((ulong)macho < top + 0x5000 || (ulong)dt < top + 0x5000) {
		printf("bootxnu: load the files above %#lx\n", top + 0x5000);
		return CMD_RET_FAILURE;
	}

	/* DeviceTree first: the kernel copy below may overwrite nothing of it,
	 * since both sources sit above top (checked) */
	memmove((void *)dt_pa, dt, dt_len);
	dt = (u8 *)dt_pa;
	w[0] = XNU_PHYS; w[1] = XNU_MEMSIZE;
	if (adt_set(dt, "/memory:reg", w, 2))
		return CMD_RET_FAILURE;
	/* memory-map entries are kernel virtual addresses on ARM */
	w[0] = dt_pa - XNU_PHYS + XNU_VIRT; w[1] = dt_len;
	adt_set(dt, "/chosen/memory-map:DeviceTree", w, 2);
	if (rd) {
		u8 *mm = adt_child(adt_child(dt, "chosen"), "memory-map");
		struct adt_prop *pr = mm ? adt_prop(mm, "MemoryMapReserved-0") : NULL;

		if (!pr) {
			printf("bootxnu: no MemoryMapReserved-0 for the ramdisk\n");
			return CMD_RET_FAILURE;
		}
		memset(pr->name, 0, sizeof(pr->name));
		strcpy(pr->name, "RAMDisk");
		w[0] = rd_pa - XNU_PHYS + XNU_VIRT; w[1] = rd_len;
		memcpy(pr->val, w, 8);
		top = PAGE16K(rd_pa + rd_len);
	}
	for (i = 0; i < ARRAY_SIZE(freqs); i++)
		adt_set(dt, freqs[i].p, &freqs[i].hz, 1);
	w[0] = 1;
	adt_set(dt, "/chosen:debug-enabled", w, 1);
	if (env_get_yesno("xnu_noprune") != 1)
		printf("bootxnu: disabled %d DeviceTree nodes\n", adt_prune(dt));

	ba = (struct xnu_boot_args *)ba_pa;
	memset(ba, 0, sizeof(*ba));
	ba->revision = 1;
	ba->version = 4;	/* pe_identify_machine: "Epoch Mismatch" otherwise */
	ba->virt_base = XNU_VIRT;
	ba->phys_base = XNU_PHYS;
	ba->mem_size = XNU_MEMSIZE;
	ba->top_of_kernel_data = top;	/* XNU builds its page tables here */
	ba->v_base = FB_PA;
	ba->v_display = 1;
	ba->v_row_bytes = FB_W * FB_BPP / 8;
	ba->v_width = FB_W;
	ba->v_height = FB_H;
	ba->v_depth = FB_BPP;
	ba->device_tree_p = dt_pa - XNU_PHYS + XNU_VIRT;
	ba->device_tree_len = dt_len;
	cl = env_get("xnu_bootargs");
	strlcpy(ba->cmdline, cl ? cl : "-v serial=3", sizeof(ba->cmdline));

	/* segments: file part, then zero the rest (bss) */
	cmd = macho + sizeof(*mh);
	for (i = 0; i < mh->ncmds; i++, cmd += ((u32 *)cmd)[1]) {
		struct seg32 *s = (struct seg32 *)cmd;
		u8 *d;

		if (s->cmd != 1 || !s->vmsize || s->vmaddr < XNU_VIRT)
			continue;
		d = (u8 *)(s->vmaddr - XNU_VIRT + XNU_PHYS);
		memmove(d, macho + s->fileoff, s->filesize);
		memset(d + s->filesize, 0, s->vmsize - s->filesize);
	}

	if (mon) {
		/* entry code starts with ldr lr, [pc, #imm]: the arm_init literal */
		u32 *e = (u32 *)(entry - XNU_VIRT + XNU_PHYS), *lit;

		if ((*e & 0xfffff000) != 0xe59fe000) {
			printf("bootxnu: unexpected entry insn %#x, not using xmon\n", *e);
		} else {
			lit = (u32 *)((u8 *)e + 8 + (*e & 0xfff));
			memmove((void *)MON_PA, mon, mh_mon[3]);
			((u32 *)MON_PA)[2] = *lit;	/* original arm_init */
			*lit = MON_PA - XNU_PHYS + XNU_VIRT + mh_mon[1];
			printf("bootxnu: xmon at %#lx (%#x bytes), arm_init %#x\n",
			       MON_PA, mh_mon[3], ((u32 *)MON_PA)[2]);
		}
	}

	if (rd) {
		memmove((void *)rd_pa, rd, rd_len);	/* last: may overlap the macho */
		printf("bootxnu: ramdisk at %#lx (%#lx bytes)\n", rd_pa, rd_len);
	}

	printf("bootxnu: kernel %#lx-%#lx entry %#lx, DT %#lx (%#lx), boot_args %#lx, top %#lx\n",
	       XNU_PHYS, kend, entry, dt_pa, dt_len, ba_pa, top);
	printf("bootxnu: cmdline \"%s\"\n", ba->cmdline);

	kernel = (void *)(entry - XNU_VIRT + XNU_PHYS);
	disable_interrupts();
	cleanup_before_linux();		/* caches off and clean */
	kernel(ba);
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(bootxnu, 6, 0, do_bootxnu,
	   "boot an iPhoneOS 1.x XNU kernel (Mach-O + Apple DeviceTree)",
	   "<macho addr> <devicetree addr> [xmon addr [ramdisk addr size]]\n"
	   "    command line from ${xnu_bootargs} (default \"-v serial=3\")");
