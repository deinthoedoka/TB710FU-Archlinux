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

/*
 * Refresh rate selection.
 *
 * The panel takes its scan rate from register page 0x10 b2/b3 and only reads
 * those during the power-on sequence, so the rate has to be chosen before the
 * DSI link starts.  It is therefore a module parameter and not a DRM mode the
 * compositor can switch to: a runtime mode switch would leave the panel at its
 * boot rate while the link carries the other one (that is the "switch the mode
 * and the panel shows snow" behaviour recorded in deploy/refresh-mode).
 *
 * Values are the vendor's, from the stock dtbo panel node
 * qcom,mdss_dsi_nt36532_wqhd_dual_dsi_dsc_vid:
 *   qcom,dsi-supported-dfps-list = <120 144 90 60 30>
 *   qcom,mdss-dsi-fps-to-144hz-command -> ff 10 fb 01 b2 80 b3 00
 *   qcom,mdss-dsi-on-command (120Hz)   -> ff 10 fb 01 b2 91 b3 40
 */
static unsigned int panel_fps = 144;
module_param_named(fps, panel_fps, uint, 0444);
MODULE_PARM_DESC(fps, "Panel scan rate to drive, 144 (default) or 120");

/*
 * Diagnostic knob: force the page 0x10 b2/b3 pair independently of @fps.
 * 0 = follow @fps, 120/144 = use that rate's register values.  Used to tell a
 * panel-register problem from a host-side (DSI/DPU) one.
 */
static unsigned int panel_regs;
module_param_named(regs, panel_regs, uint, 0444);
MODULE_PARM_DESC(regs, "Force panel rate registers: 0=follow fps, 120, 144");

/* Diagnostic knob: the extra page 0xF0 FA/76 write from the vendor 144 seq. */
static unsigned int panel_extra = 1;
module_param_named(extra, panel_extra, uint, 0444);
MODULE_PARM_DESC(extra, "Write the vendor 144Hz extra page 0xF0 block (default 1)");

/*
 * DSC bits per component.  Stock uses 10bpc (qcom,mdss-dsc-bit-per-component
 * = 0x0a, qcom,mdss-dsi-bpp = 30); the 8bpc we inherited changes the
 * compression ratio and therefore the DSI byte/bit clock (1.1325 vs vendor
 * 1.198 GHz at 120Hz, 1.359 vs 1.4376 GHz at 144Hz).
 */
static unsigned int panel_bpc = 8;
module_param_named(bpc, panel_bpc, uint, 0444);
MODULE_PARM_DESC(bpc, "DSC bits per component: 8 (default) or 10 (vendor)");

/*
 * Diagnostic knob: the vendor only ever sends the 90/144 rate pair (b2=0x80)
 * at runtime, from its fps-to-* command, i.e. with the display already on.
 * late=1 does the same: bring the panel up with the 120 pair, then switch
 * the rate registers after display-on.
 */
static unsigned int panel_late;
module_param_named(late, panel_late, uint, 0444);
MODULE_PARM_DESC(late, "Send the rate pair after display-on (vendor fps-to order)");

/*
 * The vendor 120Hz on-command has two more page 0x10 writes right after
 * "DSC enable" (0x90=03) that this driver never sent (they are commented out
 * in the reference tree this driver came from):
 *
 *   39 01 00 00 00 00 11 91 ab a8 00 14 d2 00 00 00 02 2b 00 0b 05 7a 03 68
 *   39 01 00 00 00 00 03 92 10 e0
 *
 * The sibling NT36523 driver in armadaos (Lenovo TB323FU, same Novatek
 * generation) does send 0x91/0x92, so they are real panel DSC setup and not
 * something the vendor dropped.  Default 1 = behave like the vendor.
 */
static unsigned int panel_dscregs = 1;
module_param_named(dscregs, panel_dscregs, uint, 0444);
MODULE_PARM_DESC(dscregs, "Send the vendor 0x91/0x92 DSC registers (default 1)");

/*
 * Vendor DT says qcom,mdss-dsc-version = <0x12> (DSC 1.2); this driver has
 * always sent 1.1.  Only the PPS version byte changes.
 */
static unsigned int panel_dscver = 11;
module_param_named(dscver, panel_dscver, uint, 0444);
MODULE_PARM_DESC(dscver, "DSC version to advertise in the PPS: 11 (default) or 12");

/*
 * How to reach a rate other than 120:
 *   0 = keep vtotal at the 120Hz value (2260) and scale the DSI clock;
 *   1 = keep the DSI clock at the 120Hz value and stretch vfp/vtotal, which is
 *       what the vendor does for 30/60/90 (dfps_immediate_porch_mode_vfp).
 *       dsi_display_dfps_calc_front_porch() only allows lower rates, so 144
 *       cannot be reached this way -- but 60 and 90 can, and those tell us
 *       whether the panel really follows vtotal.
 */
static unsigned int panel_style;
module_param_named(style, panel_style, uint, 0444);
MODULE_PARM_DESC(style, "0=scale clock at fixed vtotal, 1=stretch vtotal at fixed clock");

/* Dump the panel's page 0x10/0x27 registers once, after display on. */
static unsigned int panel_readback;
MODULE_PARM_DESC(readback, "Read back panel registers after display on (dt/debug)");

struct panel_info {
	struct drm_panel panel;
	struct drm_connector *connector;
	struct mipi_dsi_device *dsi[2];
	struct panel_desc *desc;
	enum drm_panel_orientation orientation;

	/* Chosen at probe time from @panel_fps: the one mode we expose. */
	const struct drm_display_mode *mode;
	/* Backing store when @style=1 rewrites the timings. */
	struct drm_display_mode mode_buf;
	u8 rate_b2;
	u8 rate_b3;
	bool high_rate;

	struct gpio_desc *reset_gpio;
	/* vddio, vci, vdd, avdd, avee — 社区参考的 bias 是单路 aw37504，
	 * 本树主线 aw37503 拆成 VPOS/avdd 与 VNEG/avee 两路，故多一路 */
	struct regulator_bulk_data supplies[5];
};

/* Set at probe time; only used by the readback debugfs-through-param hook. */
static struct panel_info *nt36532_panel;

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

/*
 * Ask the panel what it actually latched.  The rate registers live in page
 * 0x10 (b2/b3), the internal timing block in page 0x27 (d0/d1/d2).  If a
 * b2=0x80 write reads back as 0x80 the panel accepted it and the corruption is
 * downstream; if it reads back as 0x91 (or anything else) the panel rejected
 * the rate and no host-side tuning can help.
 */
static int nt36532_rd_page(struct mipi_dsi_device *dsi, u8 page, u8 reg, u8 *out)
{
	u8 sel[2] = { 0xff, page };
	u8 fb[2] = { 0xfb, 0x01 };
	int ret;

	ret = mipi_dsi_generic_write(dsi, sel, sizeof(sel));
	if (ret < 0)
		return ret;
	ret = mipi_dsi_generic_write(dsi, fb, sizeof(fb));
	if (ret < 0)
		return ret;

	return mipi_dsi_dcs_read(dsi, reg, out, 1);
}

static void nt36532_dump_regs(struct panel_info *pinfo)
{
	static const u8 p10[] = { 0x90, 0x91, 0x9d, 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5 };
	static const u8 p27[] = { 0xd0, 0xd1, 0xd2, 0xde, 0xdf };
	static const u8 dcs[] = { 0x0a, 0x0c, 0x53, 0x55 };
	struct mipi_dsi_device *dsi = pinfo->dsi[0];
	char line[256];
	int n = 0, ret, i;
	u8 v;

	n += scnprintf(line + n, sizeof(line) - n, "TBPANEL rd p10:");
	for (i = 0; i < ARRAY_SIZE(p10); i++) {
		ret = nt36532_rd_page(dsi, 0x10, p10[i], &v);
		if (ret == 1)
			n += scnprintf(line + n, sizeof(line) - n, " %02x=%02x", p10[i], v);
		else
			n += scnprintf(line + n, sizeof(line) - n, " %02x=?%d", p10[i], ret);
	}
	n += scnprintf(line + n, sizeof(line) - n, " | p27:");
	for (i = 0; i < ARRAY_SIZE(p27); i++) {
		ret = nt36532_rd_page(dsi, 0x27, p27[i], &v);
		if (ret == 1)
			n += scnprintf(line + n, sizeof(line) - n, " %02x=%02x", p27[i], v);
		else
			n += scnprintf(line + n, sizeof(line) - n, " %02x=?%d", p27[i], ret);
	}
	n += scnprintf(line + n, sizeof(line) - n, " | dcs:");
	for (i = 0; i < ARRAY_SIZE(dcs); i++) {
		ret = mipi_dsi_dcs_read(dsi, dcs[i], &v, 1);
		if (ret == 1)
			n += scnprintf(line + n, sizeof(line) - n, " %02x=%02x", dcs[i], v);
		else
			n += scnprintf(line + n, sizeof(line) - n, " %02x=?%d", dcs[i], ret);
	}
	mipi_dsi_generic_write(dsi, (u8[]){ 0xff, 0x10 }, 2);
	mipi_dsi_generic_write(dsi, (u8[]){ 0xfb, 0x01 }, 2);
	dev_info(pinfo->panel.dev, "%s\n", line);
}

/*
 * Writeable so the dump can be triggered long after boot (the ring buffer is
 * rotated by audit noise within a minute, boot-time lines are usually gone):
 *   echo 1 > /sys/module/panel_nt36532_wqhd_dual_dsi_dsc/parameters/readback
 */
static void nt36532_scan_page(struct panel_info *pinfo);

static int nt36532_readback_set(const char *val, const struct kernel_param *kp)
{
	unsigned int v;
	int ret = kstrtouint(val, 0, &v);

	if (ret)
		return ret;
	if (!v || !nt36532_panel)
		return 0;

	if (v >= 2)
		nt36532_scan_page(nt36532_panel);
	else
		nt36532_dump_regs(nt36532_panel);

	return 0;
}

static const struct kernel_param_ops nt36532_readback_ops = {
	.set = nt36532_readback_set,
	.get = param_get_uint,
};

module_param_cb(readback, &nt36532_readback_ops, &panel_readback, 0644);

/*
 * Full register-file scan, one Novatek page at a time:
 *   echo 16 > dumppage      # 0x10, the rate/DSC page
 * then echo 1 > readback.  Diffing the scan at two rates says whether the
 * panel really sits in a different state or whether only b2/b3 moved.
 */
static unsigned int panel_dumppage = 0x10;
module_param_named(dumppage, panel_dumppage, uint, 0644);
MODULE_PARM_DESC(dumppage, "Page to scan with `readback` (hex, default 0x10)");

/*
 * The scan takes ~70 ms per register, far longer than the kernel ring buffer
 * survives audit noise, so it lands in this string and is read back through
 * sysfs instead of dmesg:
 *   cat /sys/module/panel_nt36532_wqhd_dual_dsi_dsc/parameters/scanout
 */
static char nt36532_scan_buf[4096];
module_param_string(scanout, nt36532_scan_buf, sizeof(nt36532_scan_buf), 0444);
MODULE_PARM_DESC(scanout, "Result of the last `readback=2` page scan");

static void nt36532_scan_page(struct panel_info *pinfo)
{
	struct mipi_dsi_device *dsi = pinfo->dsi[0];
	char line[192];
	int n, reg, i, ret, len = 0;
	u8 page = panel_dumppage & 0xff;
	u8 v;

	for (reg = 0; reg < 0x100; reg += 32) {
		n = scnprintf(line, sizeof(line), "p%02x %02x:", page, reg);
		for (i = 0; i < 32; i++) {
			ret = nt36532_rd_page(dsi, page, reg + i, &v);
			if (ret == 1)
				n += scnprintf(line + n, sizeof(line) - n, " %02x", v);
			else
				n += scnprintf(line + n, sizeof(line) - n, " --");
		}
		len += scnprintf(nt36532_scan_buf + len,
				 sizeof(nt36532_scan_buf) - len, "%s\n", line);
	}

	mipi_dsi_generic_write(dsi, (u8[]){ 0xff, 0x10 }, 2);
	mipi_dsi_generic_write(dsi, (u8[]){ 0xfb, 0x01 }, 2);
}

static int nt36532_wqhd_init_sequence(struct panel_info *pinfo)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = pinfo->dsi[0] };
	struct drm_dsc_picture_parameter_set pps;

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

	/*
	 * The vendor's 144Hz power-on sequence differs from the 120Hz one in
	 * three places (stock dtbo, "pen-144hz-power-on-command" vs
	 * "on-command"): b2/b3 = 80/00, and page 0xF0 FA=05 / 76=16 written a
	 * second time here, after the page 0x24 settings and before page 0x10.
	 * Reproduce it verbatim; skipping this is what leaves the panel with
	 * blocky/smeared output at 144Hz.
	 */
	if (pinfo->high_rate && panel_extra) {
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
	if (panel_dscregs) {
		/* vendor on-command, verbatim (17-byte 0x91 + 3-byte 0x92) */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x91,
					     0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x00,
					     0x00, 0x02, 0x2b, 0x00, 0x0b, 0x05, 0x7a,
					     0x03, 0x68);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x92, 0x10, 0xe0);
	}

	drm_dsc_pps_payload_pack(&pps, &pinfo->desc->dsc);
	mipi_dsi_picture_parameter_set_multi(&dsi_ctx, &pps);

	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x9d, 0x01);
	if (panel_late) {
		/* start at 120, vendor switches the rate with the panel live */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb2, 0x91);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb3, 0x40);
	} else {
		mipi_dsi_dcs_write_var_seq_multi(&dsi_ctx, 0xb2, pinfo->rate_b2);
		mipi_dsi_dcs_write_var_seq_multi(&dsi_ctx, 0xb3, pinfo->rate_b3);
	}

	/* Start Display */
	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);

	if (panel_late && (pinfo->rate_b2 != 0x91 || pinfo->rate_b3 != 0x40)) {
		/* vendor qcom,mdss-dsi-fps-to-*hz-command order: ff 10 fb 01 */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xff, 0x10);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfb, 0x01);
		mipi_dsi_dcs_write_var_seq_multi(&dsi_ctx, 0xb2, pinfo->rate_b2);
		mipi_dsi_dcs_write_var_seq_multi(&dsi_ctx, 0xb3, pinfo->rate_b3);
		mipi_dsi_msleep(&dsi_ctx, 80);
	}

	if (panel_readback)
		nt36532_dump_regs(pinfo);

	return dsi_ctx.accum_err;
}

/*
 * Keep this table in the same order as nt36532_wqhd_modes: the index chosen in
 * nt36532_probe() selects both the DRM mode and the panel registers.
 */
static const struct {
	unsigned int fps;
	u8 b2;
	u8 b3;
} nt36532_rates[] = {
	{ 144, 0x80, 0x00 },
	{ 120, 0x91, 0x40 },
	{  90, 0x80, 0x80 },
	{  60, 0x91, 0x40 },	/* vendor fps-to_60hz writes the 120 pair */
};

static const struct drm_display_mode nt36532_wqhd_modes[] = {
	{
		/* 144Hz: vendor top dfps rate, porches unchanged */
		.clock = (3200 + 276 + 16 + 32) * (2000 + 26 + 2 + 232) * 144 / 1000,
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
		/* 120Hz */
		.clock = (3200 + 276 + 16 + 32) * (2000 + 26 + 2 + 232) * 120 / 1000,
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
		/* 90Hz: vendor dfps rate, b2/b3 = 80/80 */
		.clock = (3200 + 276 + 16 + 32) * (2000 + 26 + 2 + 232) * 90 / 1000,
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
		/* 60Hz: same b2/b3 as 120, vendor reaches it with vfp only */
		.clock = (3200 + 276 + 16 + 32) * (2000 + 26 + 2 + 232) * 60 / 1000,
		.hdisplay = 3200,
		.hsync_start = 3200 + 276,
		.hsync_end = 3200 + 276 + 16,
		.htotal = 3200 + 276 + 16 + 32,
		.vdisplay = 2000,
		.vsync_start = 2000 + 26,
		.vsync_end = 2000 + 26 + 2,
		.vtotal = 2000 + 26 + 2 + 232,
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
	.bpc = 8,
	.lanes = 4,
	.format = MIPI_DSI_FMT_RGB888,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_CLOCK_NON_CONTINUOUS |
		      MIPI_DSI_MODE_LPM,
	.init_sequence = nt36532_wqhd_init_sequence,
	.is_dual_dsi = true,
	.dsc = {
		.dsc_version_major = 0x1,
		.dsc_version_minor = 0x1,
		.slice_height = 20,
		.slice_width = 800,
		.slice_count = 2,
		.bits_per_component = 8,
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
	int ret;

	dev_info(panel->dev, "prepare\n");

	ret = regulator_bulk_enable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
	if (ret < 0) {
		dev_err(panel->dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	nt36532_reset(pinfo);

	ret = pinfo->desc->init_sequence(pinfo);
	if (ret < 0) {
		regulator_bulk_disable(ARRAY_SIZE(pinfo->supplies), pinfo->supplies);
		dev_err(panel->dev, "failed to initialize panel: %d\n", ret);
		return ret;
	}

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
	const struct drm_display_mode *m = pinfo->mode;
	struct drm_display_mode *mode;

	/* Exactly one mode: the rate chosen at probe time. */
	mode = drm_mode_duplicate(connector->dev, m);
	if (!mode) {
		dev_err(panel->dev, "failed to add mode %ux%u@%u\n",
			m->hdisplay, m->vdisplay, drm_mode_vrefresh(m));
		return -ENOMEM;
	}

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = pinfo->desc->width_mm;
	connector->display_info.height_mm = pinfo->desc->height_mm;
	connector->display_info.bpc = pinfo->desc->bpc;
	pinfo->connector = connector;

	return 1;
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
	nt36532_panel = pinfo;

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

	for (i = 0; i < ARRAY_SIZE(nt36532_rates); i++)
		if (nt36532_rates[i].fps == panel_fps)
			break;
	if (i == ARRAY_SIZE(nt36532_rates) || i >= pinfo->desc->num_modes) {
		dev_warn(dev, "fps=%u unsupported, driving %u Hz\n",
			 panel_fps, nt36532_rates[0].fps);
		i = 0;
	}
	pinfo->mode = &pinfo->desc->modes[i];

	/* Drill-down knob: the register pair can be forced independently. */
	if (panel_regs) {
		int j;

		for (j = 0; j < ARRAY_SIZE(nt36532_rates); j++)
			if (nt36532_rates[j].fps == panel_regs)
				break;
		if (j < ARRAY_SIZE(nt36532_rates))
			i = j;
		else
			dev_warn(dev, "regs=%u unsupported, ignoring\n", panel_regs);
	}
	/*
	 * style=1: vendor dfps geometry — keep the 120Hz DSI clock and stretch
	 * vfp so the frame rate drops.  htotal (3524) and the vertical back
	 * porch/pulse stay as they are; vfp absorbs the difference.
	 */
	if (panel_style) {
		unsigned int vtotal, vbp = 232, vpw = 2;
		unsigned int fps = nt36532_rates[i].fps;

		vtotal = DIV_ROUND_CLOSEST(2260 * 120, fps);
		if (vtotal < 2000 + vbp + vpw) {
			dev_warn(dev, "style=1 cannot reach %u Hz, keeping table timing\n", fps);
		} else {
			pinfo->mode_buf = pinfo->desc->modes[i];
			pinfo->mode_buf.clock = 3524 * 2260 * 120 / 1000;
			pinfo->mode_buf.vtotal = vtotal;
			pinfo->mode_buf.vsync_end = vtotal - vbp;
			pinfo->mode_buf.vsync_start = pinfo->mode_buf.vsync_end - vpw;
			pinfo->mode = &pinfo->mode_buf;
			dev_info(dev, "style=1: vtotal %u (vfp %u) at fixed clock %u kHz\n",
				 vtotal, pinfo->mode_buf.vsync_start - 2000,
				 pinfo->mode_buf.clock);
		}
	}

	if (panel_bpc == 10) {
		/*
		 * The vendor's DSI carries 30bpp (qcom,mdss-dsi-bpp = 0x1e) and
		 * DSC compresses that to 8bpp.  The msm byte-clk helper derives
		 * the compression ratio from bits_per_component and the link
		 * bpp, so the DSI pixel format has to be 10bpc as well, not just
		 * the PPS: otherwise the compressed htotal is computed against
		 * 24bpp and every clock comes out wrong.
		 */
		pinfo->desc->dsc.bits_per_component = 10;
		pinfo->desc->bpc = 10;
		pinfo->desc->format = MIPI_DSI_FMT_RGB101010;
	}
	if (panel_dscver == 12)
		pinfo->desc->dsc.dsc_version_minor = 0x2;
	pinfo->rate_b2 = nt36532_rates[i].b2;
	pinfo->rate_b3 = nt36532_rates[i].b3;
	pinfo->high_rate = (nt36532_rates[i].b2 == 0x80);
	dev_info(dev, "driving %ux%u@%u (b2=%02x b3=%02x)\n",
		 pinfo->mode->hdisplay, pinfo->mode->vdisplay,
		 drm_mode_vrefresh(pinfo->mode), pinfo->rate_b2, pinfo->rate_b3);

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
