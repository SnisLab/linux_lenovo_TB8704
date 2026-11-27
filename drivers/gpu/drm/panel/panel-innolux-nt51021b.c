// SPDX-License-Identifier: GPL-2.0-only
/*
 * Innolux 8" 1200x1920 video-mode DSI panel with Novatek NT51021B driver IC,
 * as used in the Lenovo Tab 4 8 Plus (TB-8704F).
 *
 * Init/off sequences, timings and the backlight register protocol were taken
 * from the TB-8704F stock device tree (qcom,mdss_dsi_innont51021b_1200p_video)
 * and the Lenovo P3590 mdss_dsi_panel.c behaviour:
 *   prepare  : lcd-enable high, 18 ms, supplies, 10 ms, backlight-enable high,
 *              on-sequence as LP writes (link in LP-11). An earlier grey panel
 *              with this order was caused by unreserved TZ memory, not by the
 *              panel (fixed in the board DT, t060/t071).
 *   disable  : off-sequence while the link is still up
 *   backlight: 8F A5 (unlock), 1 ms, 9F <level>, 8F 00 (lock) as DCS short
 *              writes in LP mode (HS writes are ignored, t034)
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>
#include <video/mipi_display.h>

struct nt51021b_cmd {
	u8 type, first, second, delay_ms;
};

#include "panel-innolux-nt51021b-seq.h"

struct nt51021b {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct regulator_bulk_data supplies[2];
	struct gpio_desc *enable_gpio;	/* LCD enable (TLMM 61) */
	struct gpio_desc *bl_gpio;	/* backlight enable (TLMM 46) */
	struct gpio_desc *reset_gpio;	/* optional, kept deasserted */
};

static inline struct nt51021b *to_nt51021b(struct drm_panel *panel)
{
	return container_of(panel, struct nt51021b, panel);
}

static int nt51021b_send(struct mipi_dsi_device *dsi,
			 const struct nt51021b_cmd *seq, size_t count)
{
	size_t i;
	int ret;

	for (i = 0; i < count; i++) {
		const struct nt51021b_cmd *cmd = &seq[i];
		const u8 payload[] = { cmd->first, cmd->second };

		switch (cmd->type) {
		case MIPI_DSI_GENERIC_SHORT_WRITE_2_PARAM:
			ret = mipi_dsi_generic_write(dsi, payload, sizeof(payload));
			break;
		case MIPI_DSI_DCS_SHORT_WRITE:
			ret = mipi_dsi_dcs_write(dsi, cmd->first, NULL, 0);
			break;
		default:
			ret = -EINVAL;
		}
		if (ret < 0) {
			dev_err(&dsi->dev, "seq[%zu] %02x %02x failed: %d\n",
				i, cmd->first, cmd->second, ret);
			return ret;
		}
		if (cmd->delay_ms)
			msleep(cmd->delay_ms);
	}
	return 0;
}

static int nt51021b_prepare(struct drm_panel *panel)
{
	struct nt51021b *ctx = to_nt51021b(panel);
	struct mipi_dsi_device *dsi = ctx->dsi;
	int ret;

	gpiod_set_value_cansleep(ctx->enable_gpio, 1);
	usleep_range(18000, 20000);

	ret = regulator_bulk_enable(ARRAY_SIZE(ctx->supplies), ctx->supplies);
	if (ret) {
		dev_err(panel->dev, "failed to enable supplies: %d\n", ret);
		return ret;
	}
	usleep_range(10000, 11000);

	if (ctx->reset_gpio)
		gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	gpiod_set_value_cansleep(ctx->bl_gpio, 1);

	/* the on-sequence is sent in LP mode while the host link is in LP-11 */
	dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = nt51021b_send(dsi, nt51021b_on, ARRAY_SIZE(nt51021b_on));
	if (ret) {
		gpiod_set_value_cansleep(ctx->bl_gpio, 0);
		regulator_bulk_disable(ARRAY_SIZE(ctx->supplies), ctx->supplies);
		return ret;
	}
	return 0;
}

/* off-sequence while the link is still up (in unprepare the host is gone: -ETIMEDOUT) */
static int nt51021b_disable(struct drm_panel *panel)
{
	struct nt51021b *ctx = to_nt51021b(panel);
	unsigned long saved = ctx->dsi->mode_flags;
	int ret;

	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = nt51021b_send(ctx->dsi, nt51021b_off, ARRAY_SIZE(nt51021b_off));
	ctx->dsi->mode_flags = saved;
	if (ret)
		dev_warn(panel->dev, "off sequence failed: %d\n", ret);
	return 0;
}

static int nt51021b_unprepare(struct drm_panel *panel)
{
	struct nt51021b *ctx = to_nt51021b(panel);

	gpiod_set_value_cansleep(ctx->bl_gpio, 0);
	regulator_bulk_disable(ARRAY_SIZE(ctx->supplies), ctx->supplies);
	msleep(20);
	gpiod_set_value_cansleep(ctx->enable_gpio, 0);
	return 0;
}

/* 1349 x 1981 @ 60 Hz */
static const struct drm_display_mode nt51021b_mode = {
	.clock = (1200 + 88 + 1 + 60) * (1920 + 35 + 1 + 25) * 60 / 1000,
	.hdisplay = 1200,
	.hsync_start = 1200 + 88,
	.hsync_end = 1200 + 88 + 1,
	.htotal = 1200 + 88 + 1 + 60,
	.vdisplay = 1920,
	.vsync_start = 1920 + 35,
	.vsync_end = 1920 + 35 + 1,
	.vtotal = 1920 + 35 + 1 + 25,
	.width_mm = 108,
	.height_mm = 172,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int nt51021b_get_modes(struct drm_panel *panel,
			      struct drm_connector *connector)
{
	return drm_connector_helper_get_modes_fixed(connector, &nt51021b_mode);
}

static const struct drm_panel_funcs nt51021b_panel_funcs = {
	.prepare = nt51021b_prepare,
	.disable = nt51021b_disable,
	.unprepare = nt51021b_unprepare,
	.get_modes = nt51021b_get_modes,
};

static int nt51021b_reg_write(struct mipi_dsi_device *dsi, u8 reg, u8 val)
{
	return mipi_dsi_dcs_write(dsi, reg, &val, 1);
}

static int nt51021b_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u8 level = backlight_get_brightness(bl);
	unsigned long saved = dsi->mode_flags;
	int ret;

	/* the panel ignores these writes in HS mode (t034) */
	dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	ret = nt51021b_reg_write(dsi, 0x8f, 0xa5);
	if (ret < 0)
		goto out;
	usleep_range(1000, 1500);
	ret = nt51021b_reg_write(dsi, 0x9f, level);
	if (ret < 0)
		goto out;
	ret = nt51021b_reg_write(dsi, 0x8f, 0x00);
out:
	dsi->mode_flags = saved;
	dev_dbg(&dsi->dev, "backlight level %u: %d\n", level, ret);
	return ret < 0 ? ret : 0;
}

static const struct backlight_ops nt51021b_bl_ops = {
	.update_status = nt51021b_bl_update_status,
};

static int nt51021b_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 128,
		.max_brightness = 255,
	};
	struct nt51021b *ctx;
	int ret;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->supplies[0].supply = "vdd";
	ctx->supplies[1].supply = "vddio";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(ctx->supplies), ctx->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	/* LK leaves the panel on (continuous splash): request lines high */
	ctx->enable_gpio = devm_gpiod_get(dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->enable_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->enable_gpio), "enable gpio\n");
	ctx->bl_gpio = devm_gpiod_get(dev, "backlight", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->bl_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->bl_gpio), "backlight gpio\n");
	ctx->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio), "reset gpio\n");

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			  MIPI_DSI_MODE_VIDEO_SYNC_PULSE | MIPI_DSI_MODE_LPM;

	drm_panel_init(&ctx->panel, dev, &nt51021b_panel_funcs,
		       DRM_MODE_CONNECTOR_DSI);
	ctx->panel.prepare_prev_first = true;

	ctx->panel.backlight = devm_backlight_device_register(dev, dev_name(dev),
							       dev, dsi,
							       &nt51021b_bl_ops,
							       &props);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "failed to register backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		dev_err(dev, "failed to attach to DSI host: %d\n", ret);
		drm_panel_remove(&ctx->panel);
		return ret;
	}
	return 0;
}

static void nt51021b_remove(struct mipi_dsi_device *dsi)
{
	struct nt51021b *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id nt51021b_of_match[] = {
	{ .compatible = "lenovo,tb8704f-innolux-nt51021b" },
	{ }
};
MODULE_DEVICE_TABLE(of, nt51021b_of_match);

static struct mipi_dsi_driver nt51021b_driver = {
	.probe = nt51021b_probe,
	.remove = nt51021b_remove,
	.driver = {
		.name = "panel-innolux-nt51021b",
		.of_match_table = nt51021b_of_match,
	},
};
module_mipi_dsi_driver(nt51021b_driver);

MODULE_DESCRIPTION("Innolux NT51021B 1200x1920 DSI panel (Lenovo TB-8704F)");
MODULE_LICENSE("GPL");
