// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generated with linux-mdss-dsi-panel-driver-generator from vendor device tree.
 * Copyright (c) 2026 Cristian Cozzolino <cristian_ci@protonmail.com>
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/workqueue.h>

#include <video/mipi_display.h>

#include <drm/drm_bridge.h>
#include <drm/drm_bridge_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

struct novatek_nt35532 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct regulator_bulk_data *supplies;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *backlight_gpio;
	const struct nt35532_panel_desc *desc;
	/* Content adaptive backlight: 0 off, 1 UI, 2 still picture, 3 moving image */
	u8 cabc;
	struct delayed_work esd_work;
	struct work_struct esd_recover;
	unsigned int esd_fails;
	unsigned int esd_recoveries;
};

/*
 * Period of the panel status check; 0 switches it off. Off by default: the
 * restart trips a warning in mtk_dsi_poweroff(), and a boot with the check
 * running hung under a compositor (2026-11-17).
 */
static unsigned int esd_period_ms;
module_param(esd_period_ms, uint, 0644);

/*
 * The Redmi Note 4 (MediaTek) was built with one of three panels. Its
 * bootloader tells them apart by reading the controller and names the vendor
 * driver it chose on the command line: "lcm=1-<name>" ("0-" if none answered).
 * Built as a module, the same value can be given as the "lcm" parameter.
 */
static char nikel_lcm[64];
module_param_string(lcm, nikel_lcm, sizeof(nikel_lcm), 0444);

#ifndef MODULE
static int __init nikel_lcm_setup(char *str)
{
	strscpy(nikel_lcm, str, sizeof(nikel_lcm));
	return 1;
}
__setup("lcm=", nikel_lcm_setup);
#endif

struct nt35532_panel_desc {
	const struct drm_display_mode *mode;
	unsigned long mode_flags;
	/* Check the panel's status while it is on and restart the output if it is lost */
	bool esd_check;
	/* Brightness is set through the panel (DCS), not a separate device */
	bool dcs_backlight;
	/*
	 * Switch the display on only after the host has started the video
	 * stream; otherwise the panel shows its memory content for a moment.
	 */
	bool display_on_in_enable;
	/* Between display off and sleep in; 50 ms if not given */
	unsigned int off_delay_ms;
	/* Reset pulses before the init sequence; nt35532_reset() if not given */
	void (*reset)(struct novatek_nt35532 *ctx);
	int (*on)(struct novatek_nt35532 *ctx);
};

static const struct regulator_bulk_data nt35532_supplies[] = {
	{ .supply = "vci" },
	{ .supply = "vddi" },
	{ .supply = "avee" },
	{ .supply = "avdd" },
};

static inline struct novatek_nt35532 *to_novatek_nt35532(struct drm_panel *panel)
{
	return container_of_const(panel, struct novatek_nt35532, panel);
}

static void nt35532_reset(struct novatek_nt35532 *ctx)
{
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(10000, 11000);
}

/*
 * As the stock kernel resumes the Tianma panels of the Redmi Note 4: a wait
 * for the LCD bias, two reset pulses, 22 ms before the first command.
 */
static void nikel_tianma_reset(struct novatek_nt35532 *ctx)
{
	usleep_range(15000, 16000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(3000, 4000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(3000, 4000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(3000, 4000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(3000, 4000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(22000, 23000);
}

static int rimob_panel_on(struct novatek_nt35532 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6e, 0x80);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x68, 0x13);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x05);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x31);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0x7e);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x01, 0x55);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x04, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x05, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x06, 0x50);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x07, 0xd0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0a, 0x0f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0c, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0d, 0x6b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0e, 0x6b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0f, 0x70);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x10, 0x63);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x11, 0x3c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x12, 0x5c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x15, 0x60);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x16, 0x15);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x17, 0x15);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5b, 0xca);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5c, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5d, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5f, 0x1b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x60, 0xd5);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x61, 0xf0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6c, 0xab);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6d, 0x44);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6e, 0x80);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x05);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x00, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x01, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x02, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x03, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x04, 0x38);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x05, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x06, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x07, 0x19);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x08, 0x1b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x09, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0a, 0x1d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0b, 0x17);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0c, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0d, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0e, 0x08);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0f, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x10, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x11, 0x10);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x12, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x13, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x14, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x15, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x16, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x17, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x18, 0x38);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x19, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1a, 0x1a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1b, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1c, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1d, 0x1c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1e, 0x16);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1f, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x20, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x21, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x22, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x23, 0x0a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x24, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x25, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x26, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x27, 0x3f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x54, 0x08);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x55, 0x07);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x56, 0x1a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x58, 0x19);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x59, 0x36);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5a, 0x1b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5b, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5c, 0x32);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5e, 0x27);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5f, 0x28);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x60, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x61, 0x2c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x62, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x63, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x64, 0x32);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x65, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x66, 0x44);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x67, 0x11);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x68, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x69, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6a, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6b, 0x22);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6c, 0x08);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6d, 0x08);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x78, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7e, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x80, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8d, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8e, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8f, 0xc0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x90, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x91, 0x10);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x92, 0x09);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x96, 0x11);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x97, 0x14);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x98, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x99, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9a, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9b, 0x61);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9c, 0x15);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9d, 0x30);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9f, 0x0f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa2, 0xb0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa7, 0x0a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaa, 0x70);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xab, 0xda);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xac, 0xff);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xae, 0xf4);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaf, 0x40);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0x7f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x16);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0x53);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x2a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0xf0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0x3b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x13);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x77);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0xaa);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x2a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0xaa);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x92);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x88);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0xaa);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xed, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xee, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xef, 0x70);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfa, 0x03);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x76, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x78, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7a, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7b, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7c, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7d, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7e, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x80, 0x91);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x82, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x84, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x85, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x86, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x87, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x88, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8a, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8c, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8d, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8e, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8f, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x90, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x92, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x94, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x96, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x97, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x98, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x99, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9a, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9b, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9c, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9d, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9e, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa0, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa3, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa5, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa7, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaa, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xac, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xae, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0x91);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xeb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xec, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xed, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xee, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xef, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf2, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf4, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf6, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf8, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfa, 0x91);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x00, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x01, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x02, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x03, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x04, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x05, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x06, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x07, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x09, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0a, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0b, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0c, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0d, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0e, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x0f, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x10, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x11, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x12, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x13, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x14, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x15, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x16, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x17, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x18, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x19, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1a, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1b, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1c, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1d, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1e, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x1f, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x20, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x21, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x22, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x23, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x24, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x25, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x26, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x27, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x28, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x29, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x2a, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x2b, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x2d, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x2f, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x30, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x31, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x32, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x33, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x34, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x35, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x37, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x38, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x39, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x3a, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x3b, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x3d, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x3f, 0x91);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x40, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x41, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x42, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x43, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x44, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x45, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x46, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x47, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x48, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x49, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4a, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4b, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4c, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4d, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4e, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x4f, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x50, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x51, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x52, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x53, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x54, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x55, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x56, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x58, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x59, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5a, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5b, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5c, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5d, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5e, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x5f, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x60, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x61, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x62, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x63, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x64, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x65, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x66, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x67, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x68, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x69, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6a, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6b, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6c, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6d, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6e, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x6f, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x70, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x71, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x72, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x73, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x74, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x76, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x78, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7a, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7b, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7c, 0x91);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7d, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7e, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x80, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x82, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x84, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x85, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x86, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x87, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x88, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8a, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8c, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8d, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8e, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x8f, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x90, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x92, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x94, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x96, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x97, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x98, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x99, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9a, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9b, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9c, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9d, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9e, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa0, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa3, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa5, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa7, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaa, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xac, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xae, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xaf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x49);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x91);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0xb3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0xc1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0xf1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0x18);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0x54);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x85);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0xd1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x0c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x43);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x7d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0xd7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0xf8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0x3a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x4b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x5d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x8e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0xcd);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0xee);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x02, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x40, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x02, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x41, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x02, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x42, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x10);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x0f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x0f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x48);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, MIPI_DCS_EXIT_SLEEP_MODE, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 120);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_DISPLAY_ON, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 50);

	return dsi_ctx.accum_err;
}

/*
 * BOE panel of the Xiaomi Redmi Note 4 (MediaTek). Sequence from the vendor
 * kernel, which sends registers below 0xb0 as DCS and the rest as generic
 * writes. It leaves the panel's backlight controller enabled (0x53) at a
 * very low level (0x51); the backlight device sets the real one.
 */
static int nikel_boe_panel_on(struct novatek_nt35532 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_msleep(&dsi_ctx, 10);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x59);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x04, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x3a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0xd5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0d, 0x9d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0x9d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0xe0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x50);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x60);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x17, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x44, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x45, 0x88);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x46, 0x78);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x68, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x33);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x78, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0x51);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x73);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x8d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x80, 0xa4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0xb8);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0xca);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x85, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0xd9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x87, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x88, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8a, 0x36);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8c, 0x75);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8d, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8e, 0xa7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8f, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0xf2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x2b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0x2b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x96, 0x61);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x9d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9a, 0xc6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9e, 0x27);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa0, 0x63);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa3, 0x6b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa5, 0x72);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa7, 0x7e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaa, 0x87);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xac, 0x93);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xae, 0x9b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0xff);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0x22);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x51);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x73);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x8d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0xa4);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0xb8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0xca);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0xd9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0x0d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x36);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0x75);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0xa7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0xf2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x2b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x61);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x9d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0xc6);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0x27);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x63);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x6b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x72);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x7e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0x87);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0x93);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0x9b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xeb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xec, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xed, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xee, 0xff);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xef, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf0, 0xd6);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf2, 0xdd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf4, 0xea);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf6, 0xf7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf8, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfa, 0x0d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x02);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x03, 0x21);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x04, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x2a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x4b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0b, 0x98);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0d, 0xc0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x13, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x14, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x17, 0xa4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0xcc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x2f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x6a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x71);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x22, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x85);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x24, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x9a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x27, 0xb2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x28, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0xca);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2a, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2f, 0xf5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x32, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x33, 0xd6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x34, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0xdd);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x37, 0xea);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x39, 0xf7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3d, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3f, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x40, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x41, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x42, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x43, 0x21);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x44, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x45, 0x2a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x46, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x47, 0x4b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x48, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x49, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4b, 0x98);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4d, 0xc0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4e, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x50, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x52, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x54, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x56, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x58, 0xa4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x59, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0xcc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5c, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5e, 0x2f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x60, 0x6a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x61, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x62, 0x71);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x63, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x64, 0x85);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x66, 0x9a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x67, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x68, 0xb2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x69, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6a, 0xca);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6c, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6e, 0xf5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x70, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x71, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x72, 0xcd);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x73, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x74, 0xd5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0xe3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x78, 0xef);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0xfb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x80, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0x46);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x85, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0x63);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x87, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x88, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8a, 0xbb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8c, 0xfc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8d, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8e, 0x32);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0x32);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x66);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0xa3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x96, 0xcc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9a, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x8a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9e, 0x97);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa0, 0x97);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa3, 0x99);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa5, 0x9b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa7, 0x9d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaa, 0x9f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xac, 0xa1);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xae, 0xa2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0xcd);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0xd5);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0xe3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0xef);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0xfb);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x11);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0x1b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0x24);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0x46);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0x63);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0x94);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0xbb);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0xfc);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x32);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0x32);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0xcc);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x0b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0x38);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0x8a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0x97);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x97);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x99);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x9b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x9d);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0x9f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0xa1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x05);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x03, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x04, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x1a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x1a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0a, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0b, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0c, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0d, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x13, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x14, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x09);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x17, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x22, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x24, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x27, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x28, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2a, 0x09);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2d, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2f, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x32, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x33, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x34, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x37, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x39, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3a, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3d, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3f, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x40, 0x35);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x41, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x42, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x43, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x44, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x45, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x46, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x47, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x48, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x49, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4a, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4b, 0x1a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4c, 0x1a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4d, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4e, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4f, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x50, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x52, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x54, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x56, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x58, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x59, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5b, 0x48);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5c, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x66, 0x44);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x67, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x68, 0x48);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x69, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6a, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6b, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6c, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x78, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x0d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x33);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x33);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x80, 0x33);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0x30);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x85, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0xff);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x88);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0xff);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x13);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x95);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0xaa);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0x08);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0xa3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x12);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x44);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x15);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0xbf);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0x78);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x68);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x0a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6e, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x04);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 1);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x12);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);
	/* Display on follows in nt35532_enable(), once video is streaming */

	return dsi_ctx.accum_err;
}

/*
 * First Tianma NT35596 panel of the Redmi Note 4 (MediaTek), the stock
 * "nt35596_fhd_tianma_phantom". Sequence from the stock LK and kernel, which
 * carry the same table; registers below 0xb0 go out as DCS, the rest as
 * generic writes, as with the BOE panel.
 */
static int nikel_tianma_panel_on(struct novatek_nt35532 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0xee);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x40);
	mipi_dsi_msleep(&dsi_ctx, 10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x00);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x31);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x0a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0b, 0x7d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0c, 0x7d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0xab);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0xa4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x14, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0x77);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x66, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x58, 0x81);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x59, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5c, 0x82);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0x82);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5e, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x72, 0x31);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x05);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x03, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x04, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0a, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0b, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0c, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0d, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0x15);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x13, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x14, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x0c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x17, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x15);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x22, 0x09);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x67);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x24, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0x58);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2a, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0x49);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x32, 0x23);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x33, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x34, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x6b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x37, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0x23);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x61, 0x15);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x69, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6c, 0x51);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x80);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0xd8);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8a, 0x33);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x0f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x80);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x78, 0x21);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0x4a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x66);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x7f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x80, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0xa7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0xb8);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x85, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x87, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x88, 0xfb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8a, 0x25);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8c, 0x61);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8d, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8e, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8f, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x96, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x9e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9a, 0xc9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9e, 0x28);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa0, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa3, 0x62);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa5, 0x6f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa7, 0x7e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaa, 0x8f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xac, 0x9c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xae, 0xa2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0xab);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0xb2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0x21);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x4a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x7f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0x94);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0xa7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0xb8);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0xc7);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0xfb);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x25);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0x61);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x94);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0xe2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x20);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x22);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x5c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x9e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0xc9);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0x28);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x55);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x62);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x6f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x7e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0x8f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0x9c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xeb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xec, 0xab);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xed, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xee, 0xb2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xef, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf2, 0x21);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf4, 0x4a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf6, 0x66);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf8, 0x7f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xf9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfa, 0x94);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x01, 0xa7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x02, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x03, 0xb8);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x04, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x06, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0xfb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x25);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0b, 0x61);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0d, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0e, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x0f, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x13, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x14, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x17, 0x9e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x18, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0xc9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x28);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x62);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x22, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x6f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x24, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x7e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x27, 0x8f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x28, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0x9c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2a, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0xa2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2f, 0xab);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0xb2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x32, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x33, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x34, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x21);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x37, 0x4a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x39, 0x66);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3a, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0x7f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3f, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x40, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x41, 0xa7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x42, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x43, 0xb8);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x44, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x45, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x46, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x47, 0xfb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x48, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x49, 0x25);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4a, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4b, 0x61);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4d, 0x94);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4e, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4f, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x50, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x52, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x54, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x5c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x56, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x58, 0x9e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x59, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0xc9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5c, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5e, 0x28);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x60, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x61, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x62, 0x62);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x63, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x64, 0x6f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x66, 0x7e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x67, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x68, 0x8f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x69, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6a, 0x9c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6c, 0xa2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6e, 0xab);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x70, 0xb2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x71, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x72, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x73, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x74, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x75, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x48);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x77, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x78, 0x57);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x79, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7a, 0x6a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7b, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7c, 0x80);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7d, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7e, 0x90);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x7f, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x80, 0xa0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x81, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x82, 0xae);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0xe3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x85, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x87, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x88, 0x50);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x89, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8a, 0x88);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8b, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8c, 0xda);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8d, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8e, 0x19);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8f, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0x1b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x58);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0x9c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x96, 0xc6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9a, 0x28);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9e, 0x62);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9f, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa0, 0x6f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa2, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa3, 0x7e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa5, 0x8f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa6, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa7, 0x9c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa9, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaa, 0xa2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xab, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xac, 0xab);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xad, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xae, 0xb2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb0, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb2, 0x1e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb4, 0x48);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb5, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb6, 0x57);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb7, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb8, 0x6a);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xb9, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xba, 0x80);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbb, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbc, 0x90);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbd, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbe, 0xa0);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xbf, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc0, 0xae);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc1, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc2, 0xe3);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc3, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc4, 0x0e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc5, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc6, 0x50);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc7, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc8, 0x88);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xc9, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xca, 0xda);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcb, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcc, 0x19);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcd, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xce, 0x1b);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xcf, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd0, 0x58);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd1, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd2, 0x9c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x02);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0xc6);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd6, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd8, 0x28);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xda, 0x55);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdb, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdc, 0x62);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdd, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xde, 0x6f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xdf, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe0, 0x7e);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe1, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe2, 0x8f);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe3, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe4, 0x9c);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe5, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe6, 0xa2);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe8, 0xab);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe9, 0x03);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xea, 0xb2);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x05);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xe7, 0x00);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x04);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x06);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x16);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x00);
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);
	/* Display on follows in nt35532_enable(), once video is streaming */

	return dsi_ctx.accum_err;
}

/*
 * Second Tianma NT35596 panel ("nt35596_fhd_tianma_phantom_2"), the one
 * whose controller reads 1 at register 0x23 of command page 1; it needs
 * only a few settings.
 */
static int nikel_tianma2_panel_on(struct novatek_nt35532 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x2c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x00);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x01);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x6d, 0x33);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x04);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x06);

	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xff, 0x00);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd3, 0x06);
	mipi_dsi_generic_write_seq_multi(&dsi_ctx, 0xd4, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);
	/* Display on follows in nt35532_enable(), once video is streaming */

	return dsi_ctx.accum_err;
}

static int nt35532_off(struct novatek_nt35532 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, ctx->desc->off_delay_ms ?: 50);
	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	return dsi_ctx.accum_err;
}

static int nt35532_prepare(struct drm_panel *panel)
{
	struct novatek_nt35532 *ctx = to_novatek_nt35532(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(nt35532_supplies), ctx->supplies);
	if (ret < 0) {
		dev_err(dev, "Failed to enable regulators: %d\n", ret);
		return ret;
	}

	if (ctx->desc->reset)
		ctx->desc->reset(ctx);
	else
		nt35532_reset(ctx);

	ret = ctx->desc->on(ctx);
	if (ret < 0) {
		dev_err(dev, "Failed to initialize panel: %d\n", ret);
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
		regulator_bulk_disable(ARRAY_SIZE(nt35532_supplies), ctx->supplies);
		return ret;
	}

	return 0;
}

static int nt35532_unprepare(struct drm_panel *panel)
{
	struct novatek_nt35532 *ctx = to_novatek_nt35532(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	ret = nt35532_off(ctx);
	if (ret < 0)
		dev_err(dev, "Failed to un-initialize panel: %d\n", ret);

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(nt35532_supplies), ctx->supplies);

	return 0;
}

static int nt35532_enable(struct drm_panel *panel)
{
	struct novatek_nt35532 *ctx = to_novatek_nt35532(panel);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	if (ctx->desc->display_on_in_enable) {
		/* Two frames of valid video first */
		mipi_dsi_msleep(&dsi_ctx, 40);
		mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
		mipi_dsi_msleep(&dsi_ctx, 20);
	}

	/* The init sequence leaves it off */
	if (ctx->desc->dcs_backlight && ctx->cabc)
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, (u8[]){ MIPI_DCS_WRITE_POWER_SAVE, ctx->cabc }, 2);

	if (ctx->desc->esd_check && esd_period_ms && !dsi_ctx.accum_err) {
		ctx->esd_fails = 0;
		schedule_delayed_work(&ctx->esd_work, msecs_to_jiffies(esd_period_ms));
	}

	return dsi_ctx.accum_err;
}

/*
 * A panel hit by an electrostatic discharge falls back to its reset state and
 * stays dark. The vendor kernel watches the panel's tearing signal for that;
 * here the control register and the power mode are read. Two bad readings in
 * a row restart the whole output,
 * which takes the panel through reset and its init sequence again.
 */
static void nt35532_esd_work(struct work_struct *work)
{
	struct novatek_nt35532 *ctx = container_of(work, struct novatek_nt35532,
						   esd_work.work);
	u8 ctrl = 0, mode = 0;
	int ret;

	if (!esd_period_ms)
		return;

	ret = mipi_dsi_dcs_read(ctx->dsi, MIPI_DCS_GET_CONTROL_DISPLAY, &ctrl, sizeof(ctrl));
	if (ret >= 0)
		ret = mipi_dsi_dcs_get_power_mode(ctx->dsi, &mode);

	if (ret >= 0 && (ctrl & 0x24) == 0x24 && (mode & 0x14) == 0x14) {
		ctx->esd_fails = 0;
	} else if (++ctx->esd_fails >= 2) {
		dev_warn(&ctx->dsi->dev, "panel lost (%d, control %#x, power %#x), restarting the output\n",
			 ret < 0 ? ret : 0, ctrl, mode);
		ctx->esd_fails = 0;
		schedule_work(&ctx->esd_recover);
		return;
	}

	schedule_delayed_work(&ctx->esd_work, msecs_to_jiffies(esd_period_ms));
}

static void nt35532_esd_recover(struct work_struct *work)
{
	struct novatek_nt35532 *ctx = container_of(work, struct novatek_nt35532,
						   esd_recover);
	struct drm_bridge *bridge = of_drm_find_bridge(ctx->dsi->dev.of_node);
	struct drm_modeset_acquire_ctx actx;
	int ret;

	if (!bridge)
		return;

	drm_modeset_acquire_init(&actx, 0);
retry:
	ret = drm_bridge_helper_reset_crtc(bridge, &actx);
	if (ret == -EDEADLK) {
		drm_modeset_backoff(&actx);
		goto retry;
	}
	drm_modeset_drop_locks(&actx);
	drm_modeset_acquire_fini(&actx);

	ctx->esd_recoveries++;
	if (ret)
		dev_err(&ctx->dsi->dev, "restarting the output failed: %d\n", ret);
}

static int nt35532_disable(struct drm_panel *panel)
{
	struct novatek_nt35532 *ctx = to_novatek_nt35532(panel);

	if (ctx->desc->esd_check)
		cancel_delayed_work_sync(&ctx->esd_work);

	return 0;
}

static const struct drm_display_mode rimob_panel_mode = {
	.clock = (1080 + 100 + 6 + 94) * (1920 + 15 + 6 + 10) * 60 / 1000,
	.hdisplay = 1080,
	.hsync_start = 1080 + 100,
	.hsync_end = 1080 + 100 + 6,
	.htotal = 1080 + 100 + 6 + 94,
	.vdisplay = 1920,
	.vsync_start = 1920 + 15,
	.vsync_end = 1920 + 15 + 6,
	.vtotal = 1920 + 15 + 6 + 10,
	.width_mm = 68,
	.height_mm = 121,
	.type = DRM_MODE_TYPE_DRIVER,
};

static int nt35532_get_modes(struct drm_panel *panel,
				struct drm_connector *connector)
{
	struct novatek_nt35532 *ctx = to_novatek_nt35532(panel);
	const struct drm_display_mode *mode = ctx->desc->mode;

	return drm_connector_helper_get_modes_fixed(connector, mode);
}

static const struct nt35532_panel_desc rimob_panel_desc = {
	.mode = &rimob_panel_mode,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
		      MIPI_DSI_MODE_VIDEO_HSE | MIPI_DSI_MODE_LPM,
	.on = rimob_panel_on,
};

/*
 * Timings as the stock firmware programs them (read from the DSI host
 * registers under Android): 962 Mbit/s per lane, about 63 Hz.
 */
static const struct drm_display_mode nikel_boe_panel_mode = {
	.clock = 160333,
	.hdisplay = 1080,
	.hsync_start = 1080 + 96,
	.hsync_end = 1080 + 96 + 5,
	.htotal = 1080 + 96 + 5 + 95,
	.vdisplay = 1920,
	.vsync_start = 1920 + 55,
	.vsync_end = 1920 + 55 + 2,
	.vtotal = 1920 + 55 + 2 + 17,
	.width_mm = 68,
	.height_mm = 121,
	.type = DRM_MODE_TYPE_DRIVER,
};

static const struct nt35532_panel_desc nikel_boe_panel_desc = {
	.mode = &nikel_boe_panel_mode,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
		      MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS,
	.dcs_backlight = true,
	.display_on_in_enable = true,
	.esd_check = true,
	.on = nikel_boe_panel_on,
};

/*
 * Timings of the stock drivers for both Tianma panels (for every board ID
 * but 3): burst video mode at 950 Mbit/s per lane, about 66 Hz here.
 */
static const struct drm_display_mode nikel_tianma_panel_mode = {
	.clock = 158333,
	.hdisplay = 1080,
	.hsync_start = 1080 + 72,
	.hsync_end = 1080 + 72 + 4,
	.htotal = 1080 + 72 + 4 + 72,
	.vdisplay = 1920,
	.vsync_start = 1920 + 22,
	.vsync_end = 1920 + 22 + 2,
	.vtotal = 1920 + 22 + 2 + 4,
	.width_mm = 68,
	.height_mm = 121,
	.type = DRM_MODE_TYPE_DRIVER,
};

static const struct nt35532_panel_desc nikel_tianma_panel_desc = {
	.mode = &nikel_tianma_panel_mode,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
		      MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS,
	.dcs_backlight = true,
	.display_on_in_enable = true,
	.esd_check = true,
	.off_delay_ms = 100,
	.reset = nikel_tianma_reset,
	.on = nikel_tianma_panel_on,
};

static const struct nt35532_panel_desc nikel_tianma2_panel_desc = {
	.mode = &nikel_tianma_panel_mode,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
		      MIPI_DSI_MODE_LPM | MIPI_DSI_CLOCK_NON_CONTINUOUS,
	.dcs_backlight = true,
	.display_on_in_enable = true,
	.esd_check = true,
	.off_delay_ms = 100,
	.reset = nikel_tianma_reset,
	.on = nikel_tianma2_panel_on,
};

static const struct {
	const char *lcm;
	const struct nt35532_panel_desc *desc;
} nikel_panels[] = {
	{ "nt35532_fhd_boe_vdo_lcm", &nikel_boe_panel_desc },
	{ "nt35596_fhd_tianma_phantom", &nikel_tianma_panel_desc },
	{ "nt35596_fhd_tianma_phantom_2", &nikel_tianma2_panel_desc },
};

static const struct nt35532_panel_desc *nikel_panel_desc(struct device *dev)
{
	const char *name = strchr(nikel_lcm, '-');
	unsigned int i;

	name = name ? name + 1 : nikel_lcm;
	for (i = 0; i < ARRAY_SIZE(nikel_panels); i++) {
		if (!strcmp(name, nikel_panels[i].lcm)) {
			dev_info(dev, "panel %s\n", name);
			return nikel_panels[i].desc;
		}
	}

	dev_warn(dev, "panel \"%s\" unknown, assuming %s\n", nikel_lcm,
		 nikel_panels[0].lcm);
	return nikel_panels[0].desc;
}

static int nt35532_bl_update_status(struct backlight_device *bl)
{
	struct novatek_nt35532 *ctx = bl_get_data(bl);
	u8 brightness = backlight_get_brightness(bl);
	int ret;

	/*
	 * The level is a DCS command: while the panel is off there is nobody
	 * to send it to. It is applied when the panel is enabled again.
	 */
	if (!ctx->panel.enabled)
		return 0;

	if (brightness)
		gpiod_set_value_cansleep(ctx->backlight_gpio, 1);

	/* One parameter, as a short write like the rest of the init sequence */
	ret = mipi_dsi_dcs_write(ctx->dsi, MIPI_DCS_SET_DISPLAY_BRIGHTNESS,
				 &brightness, sizeof(brightness));
	if (ret < 0)
		return ret;

	if (!brightness)
		gpiod_set_value_cansleep(ctx->backlight_gpio, 0);

	return 0;
}

static const struct backlight_ops nt35532_bl_ops = {
	.update_status = nt35532_bl_update_status,
};

static int nt35532_create_backlight(struct novatek_nt35532 *ctx)
{
	struct device *dev = &ctx->dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 160,
		.max_brightness = 255,
	};

	ctx->backlight_gpio = devm_gpiod_get_optional(dev, "backlight",
						      GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->backlight_gpio))
		return PTR_ERR(ctx->backlight_gpio);

	ctx->panel.backlight = devm_backlight_device_register(dev, dev_name(dev),
							      dev, ctx, &nt35532_bl_ops,
							      &props);
	return PTR_ERR_OR_ZERO(ctx->panel.backlight);
}

static const struct drm_panel_funcs novatek_nt35532_panel_funcs = {
	.prepare = nt35532_prepare,
	.enable = nt35532_enable,
	.disable = nt35532_disable,
	.unprepare = nt35532_unprepare,
	.get_modes = nt35532_get_modes,
};

static int nt35532_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct novatek_nt35532 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct novatek_nt35532, panel,
				   &novatek_nt35532_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->desc = device_get_match_data(dev);
	if (ctx->desc == &nikel_boe_panel_desc)
		ctx->desc = nikel_panel_desc(dev);
	INIT_DELAYED_WORK(&ctx->esd_work, nt35532_esd_work);
	INIT_WORK(&ctx->esd_recover, nt35532_esd_recover);

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(nt35532_supplies),
					    nt35532_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = ctx->desc->mode_flags;

	ctx->panel.prepare_prev_first = true;

	if (ctx->desc->dcs_backlight)
		ret = nt35532_create_backlight(ctx);
	else
		ret = drm_panel_of_backlight(&ctx->panel);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to get backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static ssize_t cabc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct novatek_nt35532 *ctx = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", ctx->cabc);
}

static ssize_t cabc_store(struct device *dev, struct device_attribute *attr, const char *buf,
			  size_t count)
{
	struct novatek_nt35532 *ctx = dev_get_drvdata(dev);
	u8 mode;
	int ret;

	ret = kstrtou8(buf, 0, &mode);
	if (ret)
		return ret;
	if (mode > 3 || !ctx->desc->dcs_backlight)
		return -EINVAL;

	ctx->cabc = mode;
	/* Like the brightness: with the panel off it is sent at the next enable */
	if (ctx->panel.enabled) {
		ret = mipi_dsi_dcs_write(ctx->dsi, MIPI_DCS_WRITE_POWER_SAVE, &mode, sizeof(mode));
		if (ret < 0)
			return ret;
	}

	return count;
}
static DEVICE_ATTR_RW(cabc);

/*
 * The control register (0x53), expected 0x24. Only on request: a read stops
 * the video stream for a moment.
 */
static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct novatek_nt35532 *ctx = dev_get_drvdata(dev);
	u8 ctrl = 0, mode = 0;
	int ret;

	if (!ctx->panel.enabled)
		return -ENODEV;

	ret = mipi_dsi_dcs_read(ctx->dsi, MIPI_DCS_GET_CONTROL_DISPLAY, &ctrl, sizeof(ctrl));
	if (ret < 0)
		return ret;
	ret = mipi_dsi_dcs_get_power_mode(ctx->dsi, &mode);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "control 0x%02x power 0x%02x\n", ctrl, mode);
}
static DEVICE_ATTR_RO(status);

/*
 * Reading: how often the output was restarted. Writing 1 puts the panel to
 * sleep behind the driver's back, which is what the status check looks for.
 */
static ssize_t esd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct novatek_nt35532 *ctx = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", ctx->esd_recoveries);
}

static ssize_t esd_store(struct device *dev, struct device_attribute *attr, const char *buf,
			 size_t count)
{
	struct novatek_nt35532 *ctx = dev_get_drvdata(dev);
	int ret;

	if (!sysfs_streq(buf, "1") || !ctx->panel.enabled)
		return -EINVAL;

	ret = mipi_dsi_dcs_set_display_off(ctx->dsi);
	if (!ret)
		ret = mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(esd);

static struct attribute *nt35532_attrs[] = {
	&dev_attr_cabc.attr,
	&dev_attr_esd.attr,
	&dev_attr_status.attr,
	NULL
};
ATTRIBUTE_GROUPS(nt35532);

static void nt35532_remove(struct mipi_dsi_device *dsi)
{
	struct novatek_nt35532 *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);
	cancel_delayed_work_sync(&ctx->esd_work);
	cancel_work_sync(&ctx->esd_recover);
}

static const struct of_device_id nt35532_of_match[] = {
	{ .compatible = "flipkart,rimob-panel-nt35532-cs", .data = &rimob_panel_desc },
	{ .compatible = "xiaomi,nikel-nt35532-boe", .data = &nikel_boe_panel_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, nt35532_of_match);

static struct mipi_dsi_driver nt35532_driver = {
	.probe = nt35532_probe,
	.remove = nt35532_remove,
	.driver = {
		.name = "panel-novatek-nt35532",
		.of_match_table = nt35532_of_match,
		.dev_groups = nt35532_groups,
	},
};
module_mipi_dsi_driver(nt35532_driver);

MODULE_DESCRIPTION("DRM driver for Novatek NT35532-based 1080p video mode DSI panel");
MODULE_LICENSE("GPL");
