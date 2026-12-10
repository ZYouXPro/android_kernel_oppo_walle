// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ilitek ILI7807S FHD+ TFT LCD DSI video-mode DSC panel drive
 * Supports:
 *   - OPPO K9s / K10 Vitality Edition (walle, 21075/22831, 1080x2412 @ 120Hz)
 *   - realme Q3s / realme 9 5G SE (ice, 21643, 1080x2412 @ 144Hz)
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/input/ili7807s_tddi.h>
#include <linux/notifier.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include "martini-panel-oplus-power-status.inc"


static BLOCKING_NOTIFIER_HEAD(ili7807s_tddi_notifier_list);

int ili7807s_tddi_register_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&ili7807s_tddi_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(ili7807s_tddi_register_notifier);

int ili7807s_tddi_unregister_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&ili7807s_tddi_notifier_list, nb);
}
EXPORT_SYMBOL_GPL(ili7807s_tddi_unregister_notifier);

struct ili7807s_desc {
	const struct drm_display_mode *modes;
	unsigned int num_modes;
	u8 fr_sel;
};

struct ili7807s_panel {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	const struct ili7807s_desc *desc;
	struct drm_dsc_config dsc;
	struct gpio_desc *reset_gpio;
	struct regulator *vddio;
	struct regulator *lab;
	struct regulator *ibb;
	struct backlight_device *wled;
};

static inline struct ili7807s_panel *to_ili7807s(struct drm_panel *panel)
{
	return container_of(panel, struct ili7807s_panel, panel);
}

static void ili7807s_reset(struct ili7807s_panel *ctx)
{
	if (!ctx->reset_gpio)
		return;

	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(15000, 16000);
}

static int ili7807s_on(struct ili7807s_panel *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x20);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x83, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x84, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x86, 0x47);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x87, 0x56);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xaf, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8c, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8d, 0xe3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8e, 0xe5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x8f, 0xe6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0xe9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91, 0xeb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0xee);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x93, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x94, 0xf6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x95, 0xfa);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x96, 0xbf);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x97, 0xc4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x99, 0xc9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9a, 0xcf);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9b, 0xd4);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9c, 0xda);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9e, 0xeb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9f, 0xfa);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x06);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3e, 0xe2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x48, 0x0f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4d, 0x80);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x4e, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc7, 0x05);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x2c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x0f, 0xff);
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 80);

	/* DSC 1.1 PPS table */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00,
		0x89, 0x30, 0x80, 0x09, 0x6c, 0x04, 0x38, 0x00,
		0x0c, 0x02, 0x1c, 0x02, 0x1c, 0x02, 0x00, 0x02,
		0x0e, 0x00, 0x20, 0x01, 0x1f, 0x00, 0x07, 0x00,
		0x0c, 0x08, 0xbb, 0x08, 0x7a, 0x18, 0x00, 0x10,
		0xf0, 0x03, 0x0c, 0x20, 0x00, 0x06, 0x0b, 0x0b,
		0x33, 0x0e, 0x1c, 0x2a, 0x38, 0x46, 0x54, 0x62,
		0x69, 0x70, 0x77, 0x79, 0x7b, 0x7d, 0x7e, 0x01,
		0x02, 0x01, 0x00, 0x09, 0x40, 0x09, 0xbe, 0x19,
		0xfc, 0x19, 0xfa, 0x19, 0xf8, 0x1a, 0x38, 0x1a,
		0x78, 0x1a, 0xb6, 0x2a, 0xf6, 0x2b, 0x34, 0x2b,
		0x74, 0x3b, 0x74, 0x6b, 0xf4, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00);

	/* Digital SSC setting */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x0b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xe7, 0x4b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xe8, 0x03);

	/* LCD120/TP240 timing */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x03, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x11);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x27, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0x58);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2d, 0x5b);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x41, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x43, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0x2e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa4, 0x1d);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa5, 0x7f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa6, 0x7f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xa7, 0x53);

	/* Frame rate select: 0x00 = 120Hz (K9s), 0x01 = 144Hz (Q3s) */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x02);
	{
		const u8 fr_cmd[2] = { 0x1b, ctx->desc->fr_sel };
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, fr_cmd, sizeof(fr_cmd));
	}
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbd, 0x01);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x00);
	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x0f);

	return dsi_ctx.accum_err;
}

static int ili7807s_off(struct ili7807s_panel *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x78, 0x07, 0x00);
	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	return dsi_ctx.accum_err;
}

static int ili7807s_prepare(struct drm_panel *panel)
{
	struct ili7807s_panel *ctx = to_ili7807s(panel);
	struct device *dev = &ctx->dsi->dev;
	struct drm_dsc_picture_parameter_set pps;
	int ret;

	if (ctx->vddio) {
		ret = regulator_enable(ctx->vddio);
		if (ret)
			return ret;
		msleep(20);
	}
	if (ctx->lab) {
		ret = regulator_enable(ctx->lab);
		if (ret)
			goto err_vddio;
	}
	if (ctx->ibb) {
		ret = regulator_enable(ctx->ibb);
		if (ret)
			goto err_lab;
		msleep(20);
	}

	ili7807s_reset(ctx);

	ret = ili7807s_on(ctx);
	if (ret) {
		dev_err(dev, "Failed to initialize panel: %d\n", ret);
		goto err_ibb;
	}

	drm_dsc_pps_payload_pack(&pps, &ctx->dsc);
	ret = mipi_dsi_picture_parameter_set(ctx->dsi, &pps);
	if (ret) {
		dev_err(dev, "Failed to send DSC PPS: %d\n", ret);
		goto err_ibb;
	}

	{
		struct mipi_dsi_multi_context post_ctx = { .dsi = ctx->dsi };
		mipi_dsi_dcs_write_seq_multi(&post_ctx, 0xff, 0x78, 0x07, 0x00);
	}
	martini_oplus_power_status_set(MARTINI_OPLUS_POWER_ON);
	blocking_notifier_call_chain(&ili7807s_tddi_notifier_list,
				     ILI7807S_PANEL_PREPARE_DONE, NULL);

	return 0;

err_ibb:
	if (ctx->ibb)
		regulator_disable(ctx->ibb);
err_lab:
	if (ctx->lab)
		regulator_disable(ctx->lab);
err_vddio:
	if (ctx->vddio)
		regulator_disable(ctx->vddio);
	return ret;
}

static int ili7807s_unprepare(struct drm_panel *panel)
{
	blocking_notifier_call_chain(&ili7807s_tddi_notifier_list,
				     ILI7807S_PANEL_UNPREPARE, NULL);
	struct ili7807s_panel *ctx = to_ili7807s(panel);

	martini_oplus_power_status_set(MARTINI_OPLUS_POWER_OFF);
	ili7807s_off(ctx);
	if (ctx->reset_gpio)
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	if (ctx->ibb)
		regulator_disable(ctx->ibb);
	if (ctx->lab)
		regulator_disable(ctx->lab);
	if (ctx->vddio)
		regulator_disable(ctx->vddio);

	return 0;
}

#define ILI7807S_MODE(clk_khz, vfp) { \
	.clock = (clk_khz), \
	.hdisplay = 1080, \
	.hsync_start = 1080 + 120, \
	.hsync_end = 1080 + 120 + 20, \
	.htotal = 1080 + 120 + 20 + 116, \
	.vdisplay = 2412, \
	.vsync_start = 2412 + (vfp), \
	.vsync_end = 2412 + (vfp) + 4, \
	.vtotal = 2412 + (vfp) + 4 + 36, \
	.width_mm = 68, \
	.height_mm = 153, \
}

/*
 * Stock K9s (21075) DFPS VFP modes: 120 / 90 / 60 / 50 / 48 / 45 / 30 Hz.
 * All modes share the same pixel clock (399517 kHz) and horizontal/VBP/VPW
 * timings; only VFP varies for seamless VFP dynamic refresh switching.
 */
#define ILI7807S_K9S_CLK_KHZ ((1080 + 120 + 20 + 116) * (2412 + 40 + 4 + 36) * 120 / 1000)
static const struct drm_display_mode ili7807s_k9s_modes[] = {
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 40),   /* 120 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 871),  /*  90 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 2532), /*  60 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 3529), /*  50 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 3778), /*  48 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 4193), /*  45 Hz */
	ILI7807S_MODE(ILI7807S_K9S_CLK_KHZ, 7516), /*  30 Hz */
};

/* Stock Q3s (21643) DFPS VFP modes: 144 / 120 / 90 / 60 / 50 / 48 / 30 Hz. */
#define ILI7807S_Q3S_CLK_KHZ ((1080 + 120 + 20 + 116) * (2412 + 40 + 4 + 36) * 144 / 1000)
static const struct drm_display_mode ili7807s_q3s_modes[] = {
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 40),   /* 144 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 538),  /* 120 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 1535), /*  90 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 3529), /*  60 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 4725), /*  50 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 5024), /*  48 Hz */
	ILI7807S_MODE(ILI7807S_Q3S_CLK_KHZ, 9509), /*  30 Hz */
};

static const struct ili7807s_desc ili7807s_k9s_desc = {
	.modes = ili7807s_k9s_modes,
	.num_modes = ARRAY_SIZE(ili7807s_k9s_modes),
	.fr_sel = 0x00,
};

static const struct ili7807s_desc ili7807s_q3s_desc = {
	.modes = ili7807s_q3s_modes,
	.num_modes = ARRAY_SIZE(ili7807s_q3s_modes),
	.fr_sel = 0x01,
};

static int ili7807s_get_modes(struct drm_panel *panel,
			      struct drm_connector *connector)
{
	struct ili7807s_panel *ctx = to_ili7807s(panel);
	unsigned int i;
	int count = 0;

	for (i = 0; i < ctx->desc->num_modes; i++) {
		struct drm_display_mode *mode;

		mode = drm_mode_duplicate(connector->dev, &ctx->desc->modes[i]);
		if (!mode)
			return count ? count : -ENOMEM;

		drm_mode_set_name(mode);
		mode->type = DRM_MODE_TYPE_DRIVER;
		if (i == 0) {
			mode->type |= DRM_MODE_TYPE_PREFERRED;
			connector->display_info.width_mm = mode->width_mm;
			connector->display_info.height_mm = mode->height_mm;
		}
		drm_mode_probed_add(connector, mode);
		count++;
	}

	return count;
}

static int ili7807s_bl_update_status(struct backlight_device *bl)
{
	struct ili7807s_panel *ctx = bl_get_data(bl);
	int level = backlight_get_brightness(bl);

	if (!ctx->wled)
		return 0;

	return backlight_device_set_brightness(ctx->wled, level);
}

static int ili7807s_bl_get_brightness(struct backlight_device *bl)
{
	struct ili7807s_panel *ctx = bl_get_data(bl);

	if (!ctx->wled)
		return bl->props.brightness;

	return ctx->wled->props.brightness;
}

static const struct backlight_ops ili7807s_bl_ops = {
	.update_status = ili7807s_bl_update_status,
	.get_brightness = ili7807s_bl_get_brightness,
};

static const struct drm_panel_funcs ili7807s_panel_funcs = {
	.prepare = ili7807s_prepare,
	.unprepare = ili7807s_unprepare,
	.get_modes = ili7807s_get_modes,
};

static int ili7807s_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct ili7807s_panel *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct ili7807s_panel, panel,
				   &ili7807s_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->dsi = dsi;
	ctx->desc = of_device_get_match_data(dev);
	if (!ctx->desc)
		return -ENODEV;

	ctx->vddio = devm_regulator_get_optional(dev, "vddio");
	if (IS_ERR(ctx->vddio)) {
		if (PTR_ERR(ctx->vddio) == -ENODEV)
			ctx->vddio = NULL;
		else
			return dev_err_probe(dev, PTR_ERR(ctx->vddio),
					     "Failed to get vddio regulator\n");
	}
	ctx->lab = devm_regulator_get_optional(dev, "lab");
	if (IS_ERR(ctx->lab)) {
		if (PTR_ERR(ctx->lab) == -ENODEV)
			ctx->lab = NULL;
		else
			return dev_err_probe(dev, PTR_ERR(ctx->lab),
					     "Failed to get lab regulator\n");
	}
	ctx->ibb = devm_regulator_get_optional(dev, "ibb");
	if (IS_ERR(ctx->ibb)) {
		if (PTR_ERR(ctx->ibb) == -ENODEV)
			ctx->ibb = NULL;
		else
			return dev_err_probe(dev, PTR_ERR(ctx->ibb),
					     "Failed to get ibb regulator\n");
	}

	ctx->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			  MIPI_DSI_CLOCK_NON_CONTINUOUS | MIPI_DSI_MODE_LPM |
			  MIPI_DSI_MODE_DSC_ALL_SLICES_IN_PKT;

	ctx->panel.prepare_prev_first = true;

	ctx->dsc.dsc_version_major = 1;
	ctx->dsc.dsc_version_minor = 1;
	ctx->dsc.pic_width = ctx->desc->modes[0].hdisplay;
	ctx->dsc.pic_height = ctx->desc->modes[0].vdisplay;
	ctx->dsc.slice_height = 12;
	ctx->dsc.slice_width = 540;
	ctx->dsc.slice_count = 2;
	ctx->dsc.bits_per_component = 8;
	ctx->dsc.bits_per_pixel = 8 << 4;
	ctx->dsc.block_pred_enable = true;
	dsi->dsc = &ctx->dsc;

	mipi_dsi_set_drvdata(dsi, ctx);

	ctx->wled = devm_of_find_backlight(dev);
	if (IS_ERR(ctx->wled))
		return dev_err_probe(dev, PTR_ERR(ctx->wled), "Failed to find WLED backlight\n");
	if (ctx->wled) {
		struct device *bl_parent = dev;
		struct backlight_properties props = {
			.type = BACKLIGHT_RAW,
			.brightness = ctx->wled->props.brightness,
			.max_brightness = ctx->wled->props.max_brightness,
		};

		/*
		 * Register panel0-backlight under ae00000.qcom,mdss_mdp to match
		 * stock vendor_file_contexts (vendor_sysfs_graphics) so HWC can
		 * write brightness without SELinux denials.
		 */
		if (dev->parent && dev->parent->parent &&
		    of_device_is_compatible(dev->parent->parent->of_node,
					    "qcom,sc7280-mdss"))
			bl_parent = dev->parent->parent;

		ctx->panel.backlight = devm_backlight_device_register(
			dev, "panel0-backlight", bl_parent, ctx,
			&ili7807s_bl_ops, &props);
		if (IS_ERR(ctx->panel.backlight))
			return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
					     "Failed to register panel0-backlight\n");
	}

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static void ili7807s_remove(struct mipi_dsi_device *dsi)
{
	struct ili7807s_panel *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id ili7807s_of_match[] = {
	{ .compatible = "ilitek,ili7807s-oplus21075", .data = &ili7807s_k9s_desc },
	{ .compatible = "ilitek,ili7807s-oplus21643", .data = &ili7807s_q3s_desc },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, ili7807s_of_match);

static struct mipi_dsi_driver ili7807s_driver = {
	.driver = {
		.name = "panel-ilitek-ili7807s",
		.of_match_table = ili7807s_of_match,
	},
	.probe = ili7807s_probe,
	.remove = ili7807s_remove,
};
module_mipi_dsi_driver(ili7807s_driver);

MODULE_AUTHOR("ZYouXPro");
MODULE_DESCRIPTION("DRM driver for OPLUS ILI7807S FHD+ DSC TFT LCD panel");
MODULE_LICENSE("GPL");
