// SPDX-License-Identifier: GPL-2.0
/*
 * LOCAL: keep the bootloader's picture on the screen during a quiet boot.
 *
 * The bootloader leaves its logo in the simple-framebuffer of the device
 * tree. The console clears that buffer, and the display driver then brings
 * up a buffer of its own. With "keepsplash" on the command line the picture
 * is copied aside before any of that, the console log level drops to 1,
 * the picture is drawn into the first real framebuffer once the console has
 * it, and the console is told to keep off. Without the word nothing here
 * runs.
 */
#include <linux/console.h>
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kd.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/printk.h>
#include <linux/vmalloc.h>
#include <linux/vt_kern.h>
#include <linux/workqueue.h>

#include "fb_internal.h"

static void *splash;
static u32 splash_width, splash_height, splash_stride;
static int splash_tries;
static bool splash_wanted;

static int __init fb_keep_splash_setup(char *str)
{
	splash_wanted = true;
	return 1;
}
__setup("keepsplash", fb_keep_splash_setup);

static void fb_keep_splash_show(struct work_struct *work);
static DECLARE_DELAYED_WORK(splash_work, fb_keep_splash_show);

static void fb_keep_splash_show(struct work_struct *work)
{
	struct fb_info *info = NULL;
	u32 y, width, height;
	int i;

	console_lock();
	for (i = 0; i < FB_MAX; i++) {
		struct fb_info *fb = registered_fb[i];

		if (fb && fb->screen_buffer && !strstr(fb->fix.id, "simple")) {
			info = fb;
			break;
		}
	}
	if (!info) {
		console_unlock();
		if (++splash_tries < 100) {
			schedule_delayed_work(&splash_work, HZ / 10);
			return;
		}
		goto out;
	}

	if (info->var.bits_per_pixel == 32) {
		width = min(splash_width, info->var.xres);
		height = min(splash_height, info->var.yres);
		for (y = 0; y < height; y++)
			memcpy(info->screen_buffer + y * info->fix.line_length,
			       splash + y * splash_stride, width * 4);
		/* Nothing may draw text over it: emergencies still reach ramoops */
		vc_cons[fg_console].d->vc_mode = KD_GRAPHICS;
	}
	console_unlock();
out:
	vfree(splash);
	splash = NULL;
}

/* Before the simple-framebuffer driver and with it the console get the buffer */
static int __init fb_keep_splash_save(void)
{
	struct device_node *np;
	struct resource res;
	const char *format;
	void *src;

	if (!splash_wanted)
		return 0;
	console_loglevel = 1;

	np = of_find_compatible_node(NULL, NULL, "simple-framebuffer");
	if (!np)
		return 0;
	if (of_address_to_resource(np, 0, &res) ||
	    of_property_read_u32(np, "width", &splash_width) ||
	    of_property_read_u32(np, "height", &splash_height) ||
	    of_property_read_u32(np, "stride", &splash_stride) ||
	    of_property_read_string(np, "format", &format) ||
	    (strcmp(format, "a8r8g8b8") && strcmp(format, "x8r8g8b8")) ||
	    splash_stride < splash_width * 4 ||
	    (u64)splash_stride * splash_height > resource_size(&res))
		goto put;

	src = memremap(res.start, splash_stride * splash_height, MEMREMAP_WB);
	if (!src)
		goto put;
	splash = vmalloc(splash_stride * splash_height);
	if (splash)
		memcpy(splash, src, splash_stride * splash_height);
	memunmap(src);
put:
	of_node_put(np);
	return 0;
}
subsys_initcall(fb_keep_splash_save);

static int __init fb_keep_splash_start(void)
{
	if (splash)
		schedule_delayed_work(&splash_work, 0);
	return 0;
}
late_initcall(fb_keep_splash_start);
