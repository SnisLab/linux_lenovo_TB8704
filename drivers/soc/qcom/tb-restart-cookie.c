// SPDX-License-Identifier: GPL-2.0-only
/*
 * Test aid for unattended bring-up: write a bootloader restart-reason cookie
 * into IMEM very early, so any later warm reset (panic, watchdog, reboot)
 * lands in a known boot mode (e.g. recovery) instead of normal boot.
 *   tb_restart_cookie=<phys-addr>,<value>
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/printk.h>

static phys_addr_t cookie_addr;
static u32 cookie_val;

static int __init tb_restart_cookie_setup(char *s)
{
	unsigned long long a;
	unsigned int v;

	if (sscanf(s, "%llx,%x", &a, &v) == 2) {
		cookie_addr = a;
		cookie_val = v;
	}
	return 1;
}
__setup("tb_restart_cookie=", tb_restart_cookie_setup);

static int __init tb_restart_cookie_init(void)
{
	void __iomem *p;

	if (!cookie_addr)
		return 0;
	p = ioremap(cookie_addr, 4);
	if (!p)
		return -ENOMEM;
	writel(cookie_val, p);
	pr_info("tb-restart-cookie: [%pa] = 0x%08x (readback 0x%08x)\n",
		&cookie_addr, cookie_val, readl(p));
	iounmap(p);
	return 0;
}
early_initcall(tb_restart_cookie_init);
