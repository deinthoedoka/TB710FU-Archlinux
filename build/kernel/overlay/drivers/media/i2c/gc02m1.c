// SPDX-License-Identifier: GPL-2.0
/*
 * GalaxyCore GC02M1 2MP camera sensor driver
 *
 * Copyright (c) 2026 PadProGT / Lenovo TB710FU mainline bring-up
 *
 * Hardware parameters and register sequences extracted from stock
 * /vendor/lib64/camera/com.qti.sensormodule.{kc,txd}_gc02m1.bin
 * (both vendor variants have byte-identical register sequences):
 *   - I2C 7-bit address: 0x37 (8-bit 0x6e), 8-bit paged register map
 *   - Chip ID: reg 0xf0..0xf1 (page 0) = 0x02e0
 *   - Supplies: avdd (2.8V), dovdd (1.8V); no separate dvdd rail
 *   - MCLK: 24 MHz
 *   - MIPI CSI-2: 1 data lane, RAW10
 *     * 1600x1200 @ 30.2fps: link_freq 336 MHz, pixel_rate 67.2 MHz, HTS 2192, VTS 1268
 *     *  800x600  @ 30.2fps: link_freq 168 MHz, pixel_rate 33.6 MHz, HTS 2192, VTS 634
 */

#include <linux/array_size.h>
#include <linux/clk.h>
#include <linux/container_of.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/media.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/types.h>
#include <linux/units.h>

#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#include "gc02m1-regs.h"

#define GC02M1_NAME			"gc02m1"

#define GC02M1_REG_PAGE_SELECT		CCI_REG8(0xfe)
#define GC02M1_REG_CHIP_ID		CCI_REG16(0xf0)
#define GC02M1_CHIP_ID			0x02e0

#define GC02M1_REG_EXPOSURE		CCI_REG16(0x03)
#define GC02M1_REG_STREAM_CTRL		CCI_REG8(0x3e)
#define GC02M1_STREAM_ON		0x90
#define GC02M1_STREAM_OFF		0x00
#define GC02M1_REG_VTS			CCI_REG16(0x41)
#define GC02M1_REG_PREGAIN_H		CCI_REG8(0xb1)
#define GC02M1_REG_PREGAIN_L		CCI_REG8(0xb2)
#define GC02M1_REG_ANALOG_GAIN		CCI_REG8(0xb6)

#define GC02M1_NATIVE_WIDTH		1600
#define GC02M1_NATIVE_HEIGHT		1200

#define GC02M1_DEFAULT_CLK_FREQ		(24 * HZ_PER_MHZ)
#define GC02M1_MBUS_CODE		MEDIA_BUS_FMT_SRGGB10_1X10

#define GC02M1_EXPOSURE_MIN		4
#define GC02M1_EXPOSURE_STEP		1
#define GC02M1_EXPOSURE_MARGIN		16
#define GC02M1_VTS_MAX			0x3fff
#define GC02M1_GAIN_MIN			0x0400	/* 1.0x in 1/1024 units */
#define GC02M1_GAIN_MAX			0x3000	/* 12.0x in 1/1024 units */
#define GC02M1_GAIN_STEP		1
#define GC02M1_GAIN_DEFAULT		0x0400

/*
 * Coarse analogue gain lookup table (reg 0xb6 = index 0..15) in 1/1024 units,
 * extracted from vendor com.qti.sensor.kc_gc02m1.so. Residual fine gain is
 * programmed into pregain registers 0xb1..0xb2 as (gain << 10) / step_gain.
 */
static const u32 gc02m1_analog_gain_table[] = {
	1024, 1536, 2035, 2519, 3165, 3626, 4147, 4593,
	5095, 5697, 6270, 6714, 7210, 7686, 8214, 10337,
};

#define GC02M1_LINK_FREQ_336MHZ		336000000LL
#define GC02M1_LINK_FREQ_168MHZ		168000000LL

static const s64 gc02m1_link_freq_menu[] = {
	GC02M1_LINK_FREQ_336MHZ,
	GC02M1_LINK_FREQ_168MHZ,
};

static const char *const gc02m1_supply_names[] = {
	"dovdd",	/* cam_vio  L4B 1.8V */
	"avdd",		/* cam_vana L14B 2.8V */
};

struct gc02m1_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts_def;
	u32 link_freq_idx;
	u64 pixel_rate;
	const struct cci_reg_sequence *regs;
	size_t num_regs;
};

static const struct gc02m1_mode gc02m1_modes[] = {
	{
		.width = 1600,
		.height = 1200,
		.hts = 2192,
		.vts_def = 1268,
		.link_freq_idx = 0,
		.pixel_rate = 67200000ULL,
		.regs = gc02m1_mode_1600x1200_regs,
		.num_regs = ARRAY_SIZE(gc02m1_mode_1600x1200_regs),
	},
	{
		.width = 800,
		.height = 600,
		.hts = 2192,
		.vts_def = 634,
		.link_freq_idx = 1,
		.pixel_rate = 33600000ULL,
		.regs = gc02m1_mode_800x600_regs,
		.num_regs = ARRAY_SIZE(gc02m1_mode_800x600_regs),
	},
};

struct gc02m1 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *xclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[ARRAY_SIZE(gc02m1_supply_names)];

	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *analogue_gain;

	const struct gc02m1_mode *cur_mode;
	bool streaming;
};

static struct gc02m1 *to_gc02m1(struct v4l2_subdev *sd)
{
	return container_of(sd, struct gc02m1, sd);
}

static int gc02m1_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *sensor = to_gc02m1(sd);
	int ret;

	/* Hold reset active while powering up rails */
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);

	ret = regulator_bulk_enable(ARRAY_SIZE(gc02m1_supply_names),
				    sensor->supplies);
	if (ret) {
		dev_err(dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	fsleep(2000);

	ret = clk_prepare_enable(sensor->xclk);
	if (ret) {
		dev_err(dev, "failed to enable mclk: %d\n", ret);
		regulator_bulk_disable(ARRAY_SIZE(gc02m1_supply_names),
				       sensor->supplies);
		return ret;
	}

	fsleep(1000);
	gpiod_set_value_cansleep(sensor->reset_gpio, 0);
	fsleep(5000);

	return 0;
}

static int gc02m1_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *sensor = to_gc02m1(sd);

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	fsleep(1000);
	clk_disable_unprepare(sensor->xclk);
	regulator_bulk_disable(ARRAY_SIZE(gc02m1_supply_names),
			       sensor->supplies);
	return 0;
}

static int gc02m1_identify_module(struct gc02m1 *sensor)
{
	u64 val = 0;
	int ret;

	ret = cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, NULL);
	if (ret) {
		dev_err(sensor->dev, "failed to select page 0: %d\n", ret);
		return ret;
	}

	ret = cci_read(sensor->regmap, GC02M1_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(sensor->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != GC02M1_CHIP_ID) {
		dev_err(sensor->dev, "chip id mismatch: expected 0x%x, got 0x%llx\n",
			GC02M1_CHIP_ID, val);
		return -ENXIO;
	}

	dev_info(sensor->dev, "GC02M1 identified (chip id 0x%llx)\n", val);
	return 0;
}

static int gc02m1_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gc02m1 *sensor = container_of(ctrl->handler, struct gc02m1, ctrls);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 max_exp = sensor->cur_mode->height + ctrl->val -
			      GC02M1_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sensor->exposure,
					 sensor->exposure->minimum,
					 max_t(s64, max_exp, GC02M1_EXPOSURE_MIN),
					 sensor->exposure->step,
					 min_t(s64, sensor->exposure->val, max_exp));
	}

	if (!pm_runtime_get_if_in_use(sensor->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, &ret);
		cci_write(sensor->regmap, GC02M1_REG_EXPOSURE, ctrl->val, &ret);
		break;
	case V4L2_CID_VBLANK:
		cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, &ret);
		cci_write(sensor->regmap, GC02M1_REG_VTS,
			  sensor->cur_mode->height + ctrl->val, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN: {
		unsigned int idx;
		u32 gain = ctrl->val;
		u32 fine;

		for (idx = ARRAY_SIZE(gc02m1_analog_gain_table) - 1; idx > 0; idx--) {
			if (gain >= gc02m1_analog_gain_table[idx])
				break;
		}
		fine = (gain << 10) / gc02m1_analog_gain_table[idx];

		cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, &ret);
		cci_write(sensor->regmap, GC02M1_REG_ANALOG_GAIN, idx, &ret);
		cci_write(sensor->regmap, GC02M1_REG_PREGAIN_H,
			  (fine >> 8) & 0x3f, &ret);
		cci_write(sensor->regmap, GC02M1_REG_PREGAIN_L,
			  fine & 0xff, &ret);
		break;
	}
	default:
		break;
	}

	pm_runtime_put(sensor->dev);
	return ret;
}

static const struct v4l2_ctrl_ops gc02m1_ctrl_ops = {
	.s_ctrl = gc02m1_set_ctrl,
};

static int gc02m1_start_streaming(struct gc02m1 *sensor)
{
	const struct gc02m1_mode *mode = sensor->cur_mode;
	int ret = 0;

	ret = cci_multi_reg_write(sensor->regmap, gc02m1_init_regs,
				  ARRAY_SIZE(gc02m1_init_regs), NULL);
	if (ret)
		return ret;

	ret = cci_multi_reg_write(sensor->regmap, mode->regs, mode->num_regs,
				  NULL);
	if (ret)
		return ret;

	ret = __v4l2_ctrl_handler_setup(&sensor->ctrls);
	if (ret)
		return ret;

	cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, &ret);
	cci_write(sensor->regmap, GC02M1_REG_STREAM_CTRL, GC02M1_STREAM_ON, &ret);
	return ret;
}

static int gc02m1_stop_streaming(struct gc02m1 *sensor)
{
	int ret = 0;

	cci_write(sensor->regmap, GC02M1_REG_PAGE_SELECT, 0x00, &ret);
	cci_write(sensor->regmap, GC02M1_REG_STREAM_CTRL, GC02M1_STREAM_OFF, &ret);
	return ret;
}

static int gc02m1_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct gc02m1 *sensor = to_gc02m1(sd);
	struct v4l2_subdev_state *state;
	int ret = 0;

	state = v4l2_subdev_lock_and_get_active_state(sd);

	if (enable) {
		ret = pm_runtime_resume_and_get(sensor->dev);
		if (ret < 0)
			goto unlock;

		ret = gc02m1_start_streaming(sensor);
		if (ret < 0) {
			pm_runtime_put_sync(sensor->dev);
			goto unlock;
		}
	} else {
		gc02m1_stop_streaming(sensor);
		pm_runtime_put_sync(sensor->dev);
	}

	sensor->streaming = enable;

unlock:
	v4l2_subdev_unlock_state(state);
	return ret;
}

static int gc02m1_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = GC02M1_MBUS_CODE;
	return 0;
}

static int gc02m1_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(gc02m1_modes))
		return -EINVAL;

	if (fse->code != GC02M1_MBUS_CODE)
		return -EINVAL;

	fse->min_width = gc02m1_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = gc02m1_modes[fse->index].height;
	fse->max_height = fse->min_height;
	return 0;
}

static void gc02m1_update_pad_format(const struct gc02m1_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->code = GC02M1_MBUS_CODE;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
}

static int gc02m1_set_format(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state,
			     struct v4l2_subdev_format *fmt)
{
	struct gc02m1 *sensor = to_gc02m1(sd);
	const struct gc02m1_mode *mode;
	struct v4l2_mbus_framefmt *framefmt;

	mode = v4l2_find_nearest_size(gc02m1_modes, ARRAY_SIZE(gc02m1_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	gc02m1_update_pad_format(mode, &fmt->format);
	framefmt = v4l2_subdev_state_get_format(state, fmt->pad);
	if (framefmt)
		*framefmt = fmt->format;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE) {
		s64 vblank_def = mode->vts_def - mode->height;
		s64 vblank_max = GC02M1_VTS_MAX - mode->height;
		s64 hblank_val = mode->hts - mode->width;

		sensor->cur_mode = mode;
		__v4l2_ctrl_s_ctrl(sensor->link_freq, mode->link_freq_idx);
		__v4l2_ctrl_s_ctrl_int64(sensor->pixel_rate, mode->pixel_rate);
		__v4l2_ctrl_modify_range(sensor->hblank, hblank_val, hblank_val,
					 1, hblank_val);
		__v4l2_ctrl_modify_range(sensor->vblank, vblank_def, vblank_max,
					 1, vblank_def);
		__v4l2_ctrl_s_ctrl(sensor->vblank, vblank_def);
	}

	return 0;
}

static int gc02m1_get_selection(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.top = 0;
		sel->r.left = 0;
		sel->r.width = GC02M1_NATIVE_WIDTH;
		sel->r.height = GC02M1_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int gc02m1_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);

	gc02m1_update_pad_format(&gc02m1_modes[0], fmt);
	return 0;
}

static int gc02m1_init_controls(struct gc02m1 *sensor)
{
	struct v4l2_ctrl_handler *hdlr = &sensor->ctrls;
	const struct gc02m1_mode *mode = sensor->cur_mode;
	struct v4l2_fwnode_device_properties props;
	struct device *dev = sensor->dev;
	s64 hblank_val, vblank_def, vblank_max, exp_max;
	int ret;

	ret = v4l2_ctrl_handler_init(hdlr, 8);
	if (ret)
		return ret;

	sensor->link_freq = v4l2_ctrl_new_int_menu(hdlr, &gc02m1_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   ARRAY_SIZE(gc02m1_link_freq_menu) - 1,
						   mode->link_freq_idx,
						   gc02m1_link_freq_menu);
	if (sensor->link_freq)
		sensor->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sensor->pixel_rate = v4l2_ctrl_new_std(hdlr, &gc02m1_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       0, mode->pixel_rate, 1,
					       mode->pixel_rate);

	hblank_val = mode->hts - mode->width;
	sensor->hblank = v4l2_ctrl_new_std(hdlr, &gc02m1_ctrl_ops,
					   V4L2_CID_HBLANK, hblank_val,
					   hblank_val, 1, hblank_val);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank_def = mode->vts_def - mode->height;
	vblank_max = GC02M1_VTS_MAX - mode->height;
	sensor->vblank = v4l2_ctrl_new_std(hdlr, &gc02m1_ctrl_ops,
					   V4L2_CID_VBLANK, vblank_def,
					   vblank_max, 1, vblank_def);

	exp_max = mode->vts_def - GC02M1_EXPOSURE_MARGIN;
	sensor->exposure = v4l2_ctrl_new_std(hdlr, &gc02m1_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     GC02M1_EXPOSURE_MIN, exp_max,
					     GC02M1_EXPOSURE_STEP,
					     exp_max / 2);

	sensor->analogue_gain = v4l2_ctrl_new_std(hdlr, &gc02m1_ctrl_ops,
						  V4L2_CID_ANALOGUE_GAIN,
						  GC02M1_GAIN_MIN,
						  GC02M1_GAIN_MAX,
						  GC02M1_GAIN_STEP,
						  GC02M1_GAIN_DEFAULT);

	ret = v4l2_fwnode_device_parse(dev, &props);
	if (ret)
		goto err_free;

	ret = v4l2_ctrl_new_fwnode_properties(hdlr, &gc02m1_ctrl_ops, &props);
	if (ret)
		goto err_free;

	if (hdlr->error) {
		ret = hdlr->error;
		goto err_free;
	}

	sensor->sd.ctrl_handler = hdlr;
	return 0;

err_free:
	v4l2_ctrl_handler_free(hdlr);
	return ret;
}

static int gc02m1_check_hwcfg(struct device *dev)
{
	struct fwnode_handle *endpoint;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	int ret;

	endpoint = fwnode_graph_get_endpoint_by_id(dev_fwnode(dev), 0, 0,
						   FWNODE_GRAPH_ENDPOINT_NEXT);
	if (!endpoint)
		return dev_err_probe(dev, -EINVAL, "endpoint node not found\n");

	ret = v4l2_fwnode_endpoint_alloc_parse(endpoint, &bus_cfg);
	fwnode_handle_put(endpoint);
	if (ret)
		return dev_err_probe(dev, ret, "failed to parse endpoint\n");

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != 1) {
		dev_err(dev, "expected 1 data lane, got %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes);
		ret = -EINVAL;
	}

	v4l2_fwnode_endpoint_free(&bus_cfg);
	return ret;
}

static const struct v4l2_subdev_internal_ops gc02m1_internal_ops = {
	.init_state = gc02m1_init_state,
};

static const struct v4l2_subdev_video_ops gc02m1_video_ops = {
	.s_stream = gc02m1_s_stream,
};

static const struct v4l2_subdev_pad_ops gc02m1_pad_ops = {
	.enum_mbus_code = gc02m1_enum_mbus_code,
	.enum_frame_size = gc02m1_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = gc02m1_set_format,
	.get_selection = gc02m1_get_selection,
};

static const struct v4l2_subdev_ops gc02m1_subdev_ops = {
	.video = &gc02m1_video_ops,
	.pad = &gc02m1_pad_ops,
};

static int gc02m1_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gc02m1 *sensor;
	unsigned int i;
	int ret;

	ret = gc02m1_check_hwcfg(dev);
	if (ret)
		return ret;

	sensor = devm_kzalloc(dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = dev;
	sensor->cur_mode = &gc02m1_modes[0];

	sensor->regmap = devm_cci_regmap_init_i2c(client, 8);
	if (IS_ERR(sensor->regmap))
		return dev_err_probe(dev, PTR_ERR(sensor->regmap),
				     "failed to init 8-bit CCI regmap\n");

	sensor->xclk = devm_v4l2_sensor_clk_get_legacy(dev, NULL, true,
						       GC02M1_DEFAULT_CLK_FREQ);
	if (IS_ERR(sensor->xclk))
		return dev_err_probe(dev, PTR_ERR(sensor->xclk),
				     "failed to get xclk\n");

	for (i = 0; i < ARRAY_SIZE(gc02m1_supply_names); i++)
		sensor->supplies[i].supply = gc02m1_supply_names[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(gc02m1_supply_names),
				      sensor->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	sensor->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(sensor->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&sensor->sd, client, &gc02m1_subdev_ops);
	sensor->sd.internal_ops = &gc02m1_internal_ops;

	ret = gc02m1_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on sensor\n");

	ret = gc02m1_identify_module(sensor);
	if (ret)
		goto err_power_off;

	ret = gc02m1_init_controls(sensor);
	if (ret)
		goto err_power_off;

	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->pad.flags = MEDIA_PAD_FL_SOURCE;
	sensor->sd.dev = dev;
	sensor->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	ret = media_entity_pads_init(&sensor->sd.entity, 1, &sensor->pad);
	if (ret < 0)
		goto err_ctrl_free;

	sensor->sd.state_lock = sensor->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&sensor->sd);
	if (ret < 0)
		goto err_entity_cleanup;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	ret = v4l2_async_register_subdev_sensor(&sensor->sd);
	if (ret < 0)
		goto err_pm;

	return 0;

err_pm:
	pm_runtime_disable(dev);
	v4l2_subdev_cleanup(&sensor->sd);
err_entity_cleanup:
	media_entity_cleanup(&sensor->sd.entity);
err_ctrl_free:
	v4l2_ctrl_handler_free(&sensor->ctrls);
err_power_off:
	gc02m1_power_off(dev);
	return ret;
}

static void gc02m1_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gc02m1 *sensor = to_gc02m1(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&sensor->ctrls);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		gc02m1_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
}

static DEFINE_RUNTIME_DEV_PM_OPS(gc02m1_pm_ops, gc02m1_power_off,
				 gc02m1_power_on, NULL);

static const struct of_device_id gc02m1_of_match[] = {
	{ .compatible = "galaxycore,gc02m1" },
	{ }
};
MODULE_DEVICE_TABLE(of, gc02m1_of_match);

static struct i2c_driver gc02m1_i2c_driver = {
	.driver = {
		.name = GC02M1_NAME,
		.of_match_table = gc02m1_of_match,
		.pm = pm_ptr(&gc02m1_pm_ops),
	},
	.probe = gc02m1_probe,
	.remove = gc02m1_remove,
};

module_i2c_driver(gc02m1_i2c_driver);

MODULE_DESCRIPTION("GalaxyCore GC02M1 camera sensor driver");
MODULE_AUTHOR("PadProGT TB710FU bring-up");
MODULE_LICENSE("GPL");
