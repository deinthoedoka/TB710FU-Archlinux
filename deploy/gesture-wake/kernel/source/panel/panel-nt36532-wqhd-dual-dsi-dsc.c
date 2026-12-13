// SPDX-License-Identifier: GPL-2.0-only
/*
 * Novatek NT36532 WQHD Dual-DSI Panel Driver
 *
 * Based on panel-novatek-nt36532e.c architecture,
 * integrating values from panel-nt36532-wqhd-dual-dsi-dsc.c
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/nt36532-panel.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/regulator/consumer.h>
#include <drm/drm_of.h>
#include <video/mipi_display.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_crtc.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#define DSI_NUM_MIN 1

static unsigned int preferred_fps = 144;
module_param(preferred_fps, uint, 0444);
MODULE_PARM_DESC(preferred_fps, "Preferred refresh rate (60, 90, 120, 144; default 144)");

static unsigned int dsc_minor = 2;
module_param(dsc_minor, uint, 0444);
MODULE_PARM_DESC(dsc_minor, "DSC minor version (1 or 2; default 2)");

/*
 * TB710FU double-tap wake: when set, unprepare() keeps the panel rails and
 * the reset line untouched across screen-off so the NT36532 touch die stays
 * powered (it is fed from the panel rails and loses its firmware RAM on any
 * power cycle).  The touch driver holds it in gesture mode while the panel
 * is off and a double tap then wakes the system.  Toggled at runtime by
 * tb-gesture-wake via /sys/module/.../parameters/gesture_keepalive; defaults
 * to off, which preserves the historical full power-down behaviour.
 */
static bool gesture_keepalive;
module_param(gesture_keepalive, bool, 0644);
MODULE_PARM_DESC(gesture_keepalive,
		 "Keep panel rails on across screen-off for touch double-tap wake");

/* set by unprepare() when the rails were kept alive; prepare() then wakes
 * the panel from DSI sleep instead of re-running the full power-on */
static bool panel_kept_alive;

struct panel_info {
	struct drm_panel panel;
	struct drm_connector *connector;
	struct mipi_dsi_device *dsi[2];
	struct panel_desc *desc;
	enum drm_panel_orientation orientation;

	struct gpio_desc *reset_gpio;
	/* vddio, vci, vdd, avdd, avee — 社区参考的 bias 是单路 aw37504，
	 * 本树主线 aw37503 拆成 VPOS/avdd 与 VNEG/avee 两路，故多一路 */
	struct regulator_bulk_data supplies[5];
	int last_vrefresh;
	ktime_t last_unprepare;
};

struct panel_desc {
	unsigned int width_mm;
	unsigned int height_mm;

	unsigned int bpc;
	unsigned int lanes;
	unsigned long mode_flags;
	enum mipi_dsi_pixel_format format;

	const struct drm_display_mode *modes;
	unsigned int num_modes;
	const struct mipi_dsi_device_info dsi_info;
	int (*init_sequence)(struct panel_info *pinfo);

	bool is_dual_dsi;

	struct drm_dsc_config dsc;
};

static inline struct panel_info *to_panel_info(struct drm_panel *panel)
{
	return container_of(panel, struct panel_info, panel);
}

static int nt36532_get_current_mode(struct panel_info *pinfo)
{
	struct drm_connector *connector = pinfo->connector;
	struct drm_crtc_state *crtc_state;
	int i;

	if (!connector || !connector->state || !connector->state->crtc) {
		for (i = 0; i < pinfo->desc->num_modes; i++) {
			if (drm_mode_vrefresh(&pinfo->desc->modes[i]) == preferred_fps)
				return i;
		}
		return 0;
	}

	crtc_state = connector->state->crtc->state;

	for (i = 0; i < pinfo->desc->num_modes; i++) {
		if (drm_mode_match(&crtc_state->mode,
				   &pinfo->desc->modes[i],
				   DRM_MODE_MATCH_TIMINGS | DRM_MODE_MATCH_CLOCK))
			return i;
	}

	return 0;
}

static int nt36532_wqhd_init_sequence(struct panel_info *pinfo)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = pinfo->dsi[0] };
	struct drm_dsc_picture_parameter_set pps;
	int cur_mode = nt36532_get_current_mode(pinfo);
	int cur_vrefresh = drm_mode_vrefresh(&pinfo->desc->modes[cur_mode]);
	u8 reg_b2 = 0x91, reg_b3 = 0x40;

	if (cur_vrefresh == 144) {
		reg_b2 = 0x80;
		reg_b3 = 0x00;
	} else if (cur_vrefresh == 90) {
		reg_b2 = 0x80;
		reg_b3 = 0x80;
	}

	dev_info(pinfo->panel.dev, "init_sequence: %dHz (b2=0x%02x b3=0x%02x dsc=1.%u bpc=%u)\n",
		 cur_vrefresh, reg_b2, reg_b3, pinfo->desc->dsc.dsc_version_minor,
		 pinfo->desc->bpc);

	/* Commands sent only to dsi0 here. qcom,sync-dual-dsi in dsi nodes will send them to both dsi ports */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x2a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbc, 0x66, 0x06);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfa, 0x05);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x16);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x27);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xd0, 0x13);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xd1, 0x54);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xd2, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xde, 0x40);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xdf, 0x02);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x23);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x00, 0x80);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x05, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x07, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x09, 0xc2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x10, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x11, 0x03);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0xeb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x15, 0x15);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x16, 0x13);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x32, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x33, 0xfc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x34, 0xf9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x35, 0xf5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x36, 0xf2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x37, 0xf0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x38, 0xed);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x39, 0xeb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3a, 0xe8);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0xe5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3d, 0xe3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3f, 0xe0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x40, 0xde);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x41, 0xdb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x58, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x59, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5a, 0xfa);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5b, 0xf7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5c, 0xf2);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5d, 0xeb);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5e, 0xe3);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x5f, 0xd9);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x60, 0xd1);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x61, 0xcc);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x62, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x63, 0xbf);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x64, 0xba);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x65, 0xb5);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x66, 0xb0);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x67, 0xab);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x19, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1a, 0x02);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1b, 0x04);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1c, 0x08);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1d, 0x0e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1e, 0x14);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x1f, 0x18);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x20, 0x1e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x21, 0x22);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x22, 0x26);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x23, 0x2a);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x24, 0x30);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x25, 0x34);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x26, 0x38);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x27, 0x3c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x28, 0x3f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x29, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x2b, 0x28);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x25);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc0, 0x0c);
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x98, 0x80);

	if (cur_vrefresh == 144 || cur_vrefresh == 90) {
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0xf0);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfa, 0x05);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x76, 0x16);
	}
	
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
	// Enable pwm
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x51, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x53, 0x24);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x55, 0x01);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x3b, 0x03, 0xea, 0x1a, 0x04, 0x04, 0x00);
	
	/* DSC Enable */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x90, 0x03);

	drm_dsc_pps_payload_pack(&pps, &pinfo->desc->dsc);
	mipi_dsi_picture_parameter_set_multi(&dsi_ctx, &pps);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x01);
	if (cur_vrefresh == 144) {
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x80);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x00);
	} else if (cur_vrefresh == 90) {
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x80);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x80);
	} else {
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x91);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x40);
	}
	
	/* Start Display */
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);

	return dsi_ctx.accum_err;
}

static const struct drm_display_mode nt36532_wqhd_modes[] = {
	{
		/* 144Hz: hfp=80 (40/link), bit_clk=1.1984 GHz @ 10bpc/30bpp */
		.clock = 1083064,
		.hdisplay = 3200,
		.hsync_start = 3200 + 80,
		.hsync_end = 3200 + 80 + 16,
		.htotal = 3200 + 80 + 16 + 32,
		.vdisplay = 2000,
		.vsync_start = 2000 + 26,
		.vsync_end = 2000 + 26 + 2,
		.vtotal = 2000 + 26 + 2 + 232,
	},
	{
		/* 120Hz: hfp=276 (138/link), bit_clk=1.1980 GHz @ 10bpc/30bpp */
		.clock = 955709,
		.hdisplay = 3200,
		.hsync_start = 3200 + 276,
		.hsync_end = 3200 + 276 + 16,
		.htotal = 3200 + 276 + 16 + 32,
		.vdisplay = 2000,
		.vsync_start = 2000 + 26,
		.vsync_end = 2000 + 26 + 2,
		.vtotal = 2000 + 26 + 2 + 232,
	},
	{
		/* 90Hz: hfp=668 (334/link), bit_clk=1.1975 GHz @ 10bpc/30bpp */
		.clock = 796514,
		.hdisplay = 3200,
		.hsync_start = 3200 + 668,
		.hsync_end = 3200 + 668 + 16,
		.htotal = 3200 + 668 + 16 + 32,
		.vdisplay = 2000,
		.vsync_start = 2000 + 26,
		.vsync_end = 2000 + 26 + 2,
		.vtotal = 2000 + 26 + 2 + 232,
	},
	{
		/* 60Hz: hfp=276, vfp=2286, bit_clk=1.1980 GHz @ 10bpc/30bpp */
		.clock = 955709,
		.hdisplay = 3200,
		.hsync_start = 3200 + 276,
		.hsync_end = 3200 + 276 + 16,
		.htotal = 3200 + 276 + 16 + 32,
		.vdisplay = 2000,
		.vsync_start = 2000 + 2286,
		.vsync_end = 2000 + 2286 + 2,
		.vtotal = 2000 + 2286 + 2 + 232,
	},
};

static struct panel_desc nt36532_wqhd_desc = {
	.modes = nt36532_wqhd_modes,
	.num_modes = ARRAY_SIZE(nt36532_wqhd_modes),
	.dsi_info = {
		.type = "NT63532-lenovo",
		.channel = 0,
		.node = NULL,
	},
	.width_mm = 185,
	.height_mm = 150,
	.bpc = 10,
	.lanes = 4,
	.format = MIPI_DSI_FMT_RGB101010,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_CLOCK_NON_CONTINUOUS |
		      MIPI_DSI_MODE_LPM,
	.init_sequence = nt36532_wqhd_init_sequence,
	.is_dual_dsi = true,
	.dsc = {
		.dsc_version_major = 0x1,
		.dsc_version_minor = 0x2,
		.slice_height = 20,
		.slice_width = 800,
		.slice_count = 2,
		.bits_per_component = 10,
		.bits_per_pixel = 8 << 4,
		.block_pred_enable = true,
	},
};

static BLOCKING_NOTIFIER_HEAD(nt36532_panel_chain);

/**
 * nt36532_panel_register_notifier - follow this panel's power transitions
 * @nb: notifier block receiving enum nt36532_panel_event values
 *
 * The touch controller shares the panel's power sequence but is a separate
 * device; it must enter deep sleep before the DSI reset and wake afterwards.
 */
int nt36532_panel_register_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&nt36532_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(nt36532_panel_register_notifier);

void nt36532_panel_unregister_notifier(struct notifier_block *nb)
{
	blocking_notifier_chain_unregister(&nt36532_panel_chain, nb);
}
EXPORT_SYMBOL_GPL(nt36532_panel_unregister_notifier);

static void nt36532_reset(struct panel_info *pinfo)
{
	gpiod_set_value_cansleep(pinfo->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(pinfo->reset_gpio, 0);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(pinfo->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(pinfo->reset_gpio, 0);
	usleep_range(10000, 11000);
}

static int nt36532_prepare(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	int cur_mode = nt36532_get_current_mode(pinfo);
	int cur_vrefresh = drm_mode_vrefresh(&pinfo->desc->modes[cur_mode]);
	bool force_cycle = false;
	int ret;

	if (panel_kept_alive) {
		panel_kept_alive = false;
		/*
		 * A kept-alive restart can be a genuine double-tap wake (rails
		 * have been off for seconds, the touch die only retained RAM)
		 * or an immediate re-enable fired by the DRM core itself: on
		 * logout, msm_master_drop() shuts the pipeline down and the
		 * fbdev client re-commits a modeset ~80ms later.  The latter
		 * re-initialises the panel while every rail is still hot and
		 * has not discharged, which the NT36532 occasionally latches
		 * wrong (garbage frame before GDM appears).  Power-cycle the
		 * rails for those, keep the cheap path for real wakes.
		 */
		if (pinfo->last_vrefresh && pinfo->last_vrefresh != cur_vrefresh) {
			dev_info(panel->dev,
				 "prepare (fps change %d->%dHz, forcing full power-cycle)\n",
				 pinfo->last_vrefresh, cur_vrefresh);
			force_cycle = true;
		} else if (pinfo->last_unprepare &&
			   ktime_ms_delta(ktime_get(), pinfo->last_unprepare) < 500) {
			dev_info(panel->dev,
				 "prepare (re-enabled %lldms after unprepare, forcing full power-cycle)\n",
				 ktime_ms_delta(ktime_get(), pinfo->last_unprepare));
			force_cycle = true;
		} else {
			dev_info(panel->dev, "prepare (gesture keep-alive wake)\n");
			/* Rails stayed enabled across unprepare() for touch DT2W;
			 * skip regulator_bulk_enable() to preserve refcounts. */
		}

		if (force_cycle) {
			gpiod_set_value_cansleep(pinfo->reset_gpio, 1);
			regulator_bulk_disable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
			msleep(30);
			ret = regulator_bulk_enable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
			if (ret < 0) {
				dev_err(panel->dev, "failed to re-enable regulators: %d\n", ret);
				return ret;
			}
		}
	} else {
		dev_info(panel->dev, "prepare\n");

		ret = regulator_bulk_enable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
		if (ret < 0) {
			dev_err(panel->dev, "failed to enable regulators: %d\n", ret);
			return ret;
		}
	}

	nt36532_reset(pinfo);

	ret = pinfo->desc->init_sequence(pinfo);
	if (ret < 0) {
		regulator_bulk_disable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
		dev_err(panel->dev, "failed to initialize panel: %d\n", ret);
		return ret;
	}

	pinfo->last_vrefresh = cur_vrefresh;

	blocking_notifier_call_chain(&nt36532_panel_chain,
				     NT36532_PANEL_POWER_ON, NULL);

	return 0;
}

static int nt36532_disable(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = pinfo->dsi[0] };

	dev_info(panel->dev, "disable\n");

	/*
	 * The touch controller must be in deep sleep before the DSI reset and
	 * the regulator drop below; otherwise its firmware is lost and needs
	 * a multi-second re-flash on the next wake.
	 */
	blocking_notifier_call_chain(&nt36532_panel_chain,
				     NT36532_PANEL_POWER_OFF, NULL);

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	msleep(50);

	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	msleep(120);
	
	return dsi_ctx.accum_err;
}

static int nt36532_unprepare(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);

	dev_info(panel->dev, "unprepare\n");

	/* TB710FU gesture wake: with gesture_keepalive the panel is already
	 * in DSI sleep mode (disable()); hold the reset line high and keep
	 * every rail enabled so the touch die survives.  prepare() notices
	 * panel_kept_alive, skips regulator_bulk_enable(), and runs a normal
	 * reset + init_sequence() to handle any refresh-rate switch cleanly. */
	if (gesture_keepalive) {
		panel_kept_alive = true;
		pinfo->last_unprepare = ktime_get();
		return 0;
	}

	gpiod_set_value_cansleep(pinfo->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);

	return 0;
}

static void nt36532_remove(struct mipi_dsi_device *dsi)
{
	/* devm_drm_panel_alloc 托管生命周期，无需 drm_panel_remove */
}

static int nt36532_get_modes(struct drm_panel *panel,
			       struct drm_connector *connector)
{
	struct panel_info *pinfo = to_panel_info(panel);
	int i;

	for (i = 0; i < pinfo->desc->num_modes; i++) {
		const struct drm_display_mode *m = &pinfo->desc->modes[i];
		struct drm_display_mode *mode;

		mode = drm_mode_duplicate(connector->dev, m);
		if (!mode) {
			dev_err(panel->dev, "failed to add mode %ux%u@%u\n",
				m->hdisplay, m->vdisplay, drm_mode_vrefresh(m));
			return -ENOMEM;
		}

		mode->type = DRM_MODE_TYPE_DRIVER;
		if (drm_mode_vrefresh(m) == preferred_fps)
			mode->type |= DRM_MODE_TYPE_PREFERRED;

		drm_mode_set_name(mode);
		drm_mode_probed_add(connector, mode);
	}

	connector->display_info.width_mm = pinfo->desc->width_mm;
	connector->display_info.height_mm = pinfo->desc->height_mm;
	connector->display_info.bpc = pinfo->desc->bpc;
	pinfo->connector = connector;

	return pinfo->desc->num_modes;
}

static enum drm_panel_orientation nt36532_get_orientation(struct drm_panel *panel)
{
	struct panel_info *pinfo = to_panel_info(panel);

	return pinfo->orientation;
}

static const struct drm_panel_funcs nt36532_panel_funcs = {
	.disable = nt36532_disable,
	.prepare = nt36532_prepare,
	.unprepare = nt36532_unprepare,
	.get_modes = nt36532_get_modes,
	.get_orientation = nt36532_get_orientation,
};

static int nt36532_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct device_node *dsi1;
	struct mipi_dsi_host *dsi1_host;
	struct panel_info *pinfo;
	const struct mipi_dsi_device_info *info;
	int i, ret;

	/* 7.2 起用 devm_drm_panel_alloc 取代 drm_panel_init+drm_panel_add */
	pinfo = devm_drm_panel_alloc(dev, struct panel_info, panel,
				     &nt36532_panel_funcs,
				     DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(pinfo))
		return PTR_ERR(pinfo);

	pinfo->supplies[0].supply = "vddio";
	pinfo->supplies[1].supply = "vci";
	pinfo->supplies[2].supply = "vdd";
	pinfo->supplies[3].supply = "avdd";
	pinfo->supplies[4].supply = "avee";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	pinfo->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(pinfo->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(pinfo->reset_gpio), "failed to get reset gpio\n");

	pinfo->desc = (struct panel_desc *)of_device_get_match_data(dev);
	if (!pinfo->desc)
		return -ENODEV;

	if (dsc_minor == 1 || dsc_minor == 2)
		pinfo->desc->dsc.dsc_version_minor = dsc_minor;

	/* If the panel is dual dsi, register DSI1 */
	if (pinfo->desc->is_dual_dsi) {
		info = &pinfo->desc->dsi_info;

		dsi1 = of_graph_get_remote_node(dsi->dev.of_node, 1, -1);
		if (!dsi1) {
			dev_err(dev, "cannot get secondary DSI node.\n");
			return -ENODEV;
		}

		dsi1_host = of_find_mipi_dsi_host_by_node(dsi1);
		of_node_put(dsi1);
		if (!dsi1_host)
			return dev_err_probe(dev, -EPROBE_DEFER, "cannot get secondary DSI host\n");

		pinfo->dsi[1] = devm_mipi_dsi_device_register_full(dev, dsi1_host, info);
		if (IS_ERR(pinfo->dsi[1])) {
			dev_err(dev, "cannot get secondary DSI device\n");
			return PTR_ERR(pinfo->dsi[1]);
		}
	}

	pinfo->dsi[0] = dsi;
	mipi_dsi_set_drvdata(dsi, pinfo);

        ret = of_drm_get_panel_orientation(dev->of_node, &pinfo->orientation);
	if (ret < 0) {
		dev_err(dev, "%pOF: failed to get orientation %d\n", dev->of_node, ret);
		return ret;
	}

	pinfo->panel.prepare_prev_first = true;

	ret = drm_panel_of_backlight(&pinfo->panel);
        if (ret)
                return dev_err_probe(dev, ret, "Failed to get backlight\n");

	/*
	 * devm_drm_panel_alloc() 只做 kzalloc + drm_panel_init，不注册；
	 * 必须显式 add。缺少它时 of_drm_find_panel() 找不到面板，
	 * dsi_bind() 的 devm_drm_of_get_bridge() 拿不到 next_bridge，
	 * msm 组件聚合失败 → 没有 card0。这就是之前"面板 probe 成功但无
	 * card0"的根因。
	 */
	ret = devm_drm_panel_add(dev, &pinfo->panel);
	if (ret)
		return dev_err_probe(dev, ret, "failed to add panel\n");

        for (i = 0; i < DSI_NUM_MIN + pinfo->desc->is_dual_dsi; i++) {
		pinfo->dsi[i]->lanes = pinfo->desc->lanes;
		pinfo->dsi[i]->format = pinfo->desc->format;
		pinfo->dsi[i]->mode_flags = pinfo->desc->mode_flags;
		pinfo->dsi[i]->dsc = &pinfo->desc->dsc;
		/* 7.2 无 dsc_slice_per_pkt 字段，用 mode flag 表达每包全 slice */
		pinfo->dsi[i]->mode_flags |= MIPI_DSI_MODE_DSC_ALL_SLICES_IN_PKT;

		ret = mipi_dsi_attach(pinfo->dsi[i]);
		if (ret < 0)
			return dev_err_probe(dev, ret, "cannot attach to DSI%d host.\n", i);
	}

	return 0;
}

static const struct of_device_id nt36532_of_match[] = {
	{
		.compatible = "lenovo,nt36532-wqhd",
		.data = &nt36532_wqhd_desc,
	},
	{},
};
MODULE_DEVICE_TABLE(of, nt36532_of_match);

static struct mipi_dsi_driver nt36532_driver = {
	.probe = nt36532_probe,
	.remove = nt36532_remove,
	.driver = {
		.name = "panel-novatek-nt36532-wqhd",
		.of_match_table = nt36532_of_match,
	},
};
module_mipi_dsi_driver(nt36532_driver);

MODULE_AUTHOR("Driver Author");
MODULE_DESCRIPTION("DRM driver for Novatek NT36532 WQHD based MIPI DSI panels");
MODULE_LICENSE("GPL");
