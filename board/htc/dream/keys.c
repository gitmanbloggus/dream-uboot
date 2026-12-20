// SPDX-License-Identifier: GPL-2.0+
/*
 * "dreamkeys": the HTC Dream's navigation keys as a polled stdio input,
 * for bootmenu and the shell without a serial cable.
 *
 *   volume up / trackball up       ESC [ A (up)
 *   volume down / trackball down   ESC [ B (down), one per detent
 *   trackball press / Enter / Power   CR
 *   Back                           ESC (leaves bootmenu for the shell)
 *
 * Wiring from the mainline DT: the QWERTY matrix (rows in, pulled up;
 * columns driven low one at a time), the trackball's toggling lines on
 * MSM GPIOs, its press and JOG_EN on the CPLD, Power on GPIO 20.
 */

#include <cyclic.h>
#include <stdio_dev.h>
#include <time.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/string.h>
#include "proc_comm.h"

#define GPIO1_BASE	0xa9200800
#define GPIO2_BASE	0xa9300c00
#define CPLD_BASE	0x98000000

struct gpio_bank {
	u8 block, first, last;
	u16 out, oe, in;
};

/* gpio-msm7201a.c's bank table, without the interrupt registers */
static const struct gpio_bank banks[] = {
	{ 0,   0,  15, 0x00, 0x10, 0x34 },
	{ 1,  16,  42, 0x00, 0x08, 0x20 },
	{ 0,  43,  67, 0x04, 0x14, 0x38 },
	{ 0,  68,  94, 0x08, 0x18, 0x3c },
	{ 0,  95, 106, 0x0c, 0x1c, 0x40 },
	{ 0, 107, 121, 0x50, 0x54, 0x44 },
};

static unsigned long gpio_reg(unsigned int gpio, int which, u32 *bit)
{
	const struct gpio_bank *b = banks;

	while (gpio > b->last)
		b++;
	*bit = BIT(gpio - b->first);

	return (b->block ? GPIO2_BASE : GPIO1_BASE) +
	       (which == 0 ? b->out : which == 1 ? b->oe : b->in);
}

static int gpio_in(unsigned int gpio)
{
	u32 bit;

	return !!(readl(gpio_reg(gpio, 2, &bit)) & bit);
}

static void gpio_rmw(unsigned int gpio, int which, int set)
{
	u32 bit;
	unsigned long r = gpio_reg(gpio, which, &bit);

	writel(set ? readl(r) | bit : readl(r) & ~bit, r);
}

/* a column active (driven low) or released (input) */
static void col_drive(unsigned int gpio, bool active)
{
	if (active) {
		gpio_rmw(gpio, 0, 0);
		gpio_rmw(gpio, 1, 1);
	} else {
		gpio_rmw(gpio, 1, 0);
	}
}

/* matrix keys used here: { row gpio, column gpio } */
enum { K_BACK, K_VOLUP, K_VOLDOWN, K_ENTER, K_NKEYS };
static const u8 matrix[K_NKEYS][2] = {
	[K_BACK]	= { 42, 35 },	/* row 0, col 0 */
	[K_VOLUP]	= { 39, 23 },	/* row 3, col 5 */
	[K_VOLDOWN]	= { 39, 109 },	/* row 3, col 7 */
	[K_ENTER]	= { 38, 35 },	/* row 4, col 0 */
};
static const u8 matrix_cols[] = { 35, 23, 109 };

#define TB_UP_GPIO	94
#define TB_DOWN_GPIO	90
#define POWER_GPIO	20
#define CPLD_INT2	0x08	/* lines 32..39 */
#define CPLD_TB_PRESS	BIT(0)	/* line 32, low = pressed */
#define CPLD_MISC3	0x02	/* lines 8..15, write-only */
#define CPLD_JOG_EN	BIT(5)	/* line 13 */
#define CPLD_MISC3_DEF	0x04	/* the kernel's default for MISC3 */

#define SCAN_MS		20	/* also the debounce time */
#define TB_EDGES	4	/* Gray-code edges per cursor key: one detent */

static char queue[16];
static int q_head, q_tail;
static ulong last_scan;
static u32 pressed;		/* debounced: bit per key below */
static int tb_pos, tb_count;

enum { B_BACK, B_VOLUP, B_VOLDOWN, B_ENTER, B_POWER, B_TBPRESS };

static bool tb_ok = true;

static void put_src(const char *src, const char *s);
#define put(s) put_src(__func__, s)

static void put_src(const char *src, const char *s)
{

	while (*s) {
		int next = (q_tail + 1) % sizeof(queue);

		if (next == q_head)
			return;
		queue[q_tail] = *s++;
		q_tail = next;
	}
}

static u32 read_keys(void)
{
	u32 now = 0;
	int c, k;

	for (c = 0; c < ARRAY_SIZE(matrix_cols); c++) {
		col_drive(matrix_cols[c], true);
		udelay(40);	/* col-scan-delay-us */
		for (k = 0; k < K_NKEYS; k++)
			if (matrix[k][1] == matrix_cols[c] &&
			    !gpio_in(matrix[k][0]))
				now |= BIT(k);
		col_drive(matrix_cols[c], false);
	}
	if (!gpio_in(POWER_GPIO))
		now |= BIT(B_POWER);
	if (!(readb(CPLD_BASE + CPLD_INT2) & CPLD_TB_PRESS))
		now |= BIT(B_TBPRESS);

	return now;
}

/*
 * The ball's vertical axis is a 2-bit Gray code on GPIO 94 (bit 0) and
 * GPIO 90 (bit 1): each edge is a quarter step, 00 -> 01 -> 11 -> 10 going
 * down.  That is how the stock kernel decodes it (its trout-nav axis map,
 * as dreamyemu modelled it); one detent is four edges.
 */
static const s8 gray_pos[4] = { 0, 1, 3, 2 };

static int tb_read(void)
{
	return gray_pos[gpio_in(TB_UP_GPIO) | gpio_in(TB_DOWN_GPIO) << 1];
}

static void trackball(void)
{
	if (!tb_ok)
		return;
	int pos = tb_read();
	int d = (pos - tb_pos) & 3;

	if (d == 1)
		tb_count++;
	else if (d == 3)
		tb_count--;
	/* d == 2: an edge was missed; the direction is unknown, skip it */
	tb_pos = pos;

	if (tb_count >= TB_EDGES) {
		put("\e[B");
		tb_count = 0;
	} else if (tb_count <= -TB_EDGES) {
		put("\e[A");
		tb_count = 0;
	}
}

/* every schedule(): the ball's edges come faster than bootmenu polls */
static struct cyclic_info tb_cyclic;

static void tb_cyclic_fn(struct cyclic_info *c)
{
	trackball();
}

#define DEBOUNCE	3	/* scans a key must read the same */
#define BACK_HOLD_MS	1000	/* Back must be held this long to send ESC */

static u32 raw_last;
static int raw_same;
static ulong back_since;
static bool back_sent;

static void scan(void)
{
	u32 now, down;

	trackball();
	if (get_timer(last_scan) < SCAN_MS)
		return;
	last_scan = get_timer(0);

	now = read_keys();
	if (now != raw_last) {
		raw_last = now;
		raw_same = 0;
	}
	if (raw_same < DEBOUNCE) {
		raw_same++;
		return;
	}

	down = now & ~pressed;		/* new presses only */
	pressed = now;

	/* the volume-down column ghosts in the emulator: up wins */
	if (down & BIT(B_VOLUP))
		put("\e[A");
	else if (down & BIT(B_VOLDOWN))
		put("\e[B");
	if (down & (BIT(B_ENTER) | BIT(B_POWER) | BIT(B_TBPRESS)))
		put("\r");

	/* Back leaves bootmenu for the shell: only on a deliberate hold */
	if (down & BIT(B_BACK)) {
		back_since = get_timer(0);
		back_sent = false;
	}
	if ((pressed & BIT(B_BACK)) && !back_sent &&
	    get_timer(back_since) >= BACK_HOLD_MS) {
		put("\e");
		back_sent = true;
	}
}

static int dreamkeys_tstc(struct stdio_dev *dev)
{
	scan();

	return q_head != q_tail;
}

static int dreamkeys_getc(struct stdio_dev *dev)
{
	char c;

	while (!dreamkeys_tstc(dev))
		;
	c = queue[q_head];
	q_head = (q_head + 1) % sizeof(queue);

	return c;
}

static int dreamkeys_start(struct stdio_dev *dev)
{
	int c;

	/* columns released, the trackball powered */
	for (c = 0; c < ARRAY_SIZE(matrix_cols); c++)
		col_drive(matrix_cols[c], false);
	writeb(CPLD_MISC3_DEF | CPLD_JOG_EN, CPLD_BASE + CPLD_MISC3);

	/* an untouched ball must hold still: a chattering one is ignored */
	{
		ulong t0 = get_timer(0);
		int flips = 0, p0 = tb_read(), p;

		while (get_timer(t0) < 200) {
			p = tb_read();
			if (p != p0)
				flips++;
			p0 = p;
		}
		tb_ok = flips <= 4;
		if (!tb_ok)
			printf("dreamkeys: trackball noisy (%d flips), disabled\n",
			       flips);
	}
	tb_pos = tb_read();
	tb_count = 0;
	cyclic_register(&tb_cyclic, tb_cyclic_fn, 0, "dreamkeys-trackball");
	/* keys held at power-on (HBOOT's combos) are not presses */
	pressed = read_keys();
	raw_last = pressed;
	raw_same = DEBOUNCE;
	back_sent = true;	/* a Back held from power-on never sends ESC */
	last_scan = get_timer(0);

	return 0;
}

int dreamkeys_register(void)
{
	struct stdio_dev dev;

	memset(&dev, 0, sizeof(dev));
	strcpy(dev.name, "dreamkeys");
	dev.flags = DEV_FLAGS_INPUT;
	dev.start = dreamkeys_start;
	dev.tstc = dreamkeys_tstc;
	dev.getc = dreamkeys_getc;

	return stdio_register(&dev);
}
