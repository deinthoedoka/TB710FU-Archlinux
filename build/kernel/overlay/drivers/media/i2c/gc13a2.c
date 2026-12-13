// SPDX-License-Identifier: GPL-2.0
/*
 * GalaxyCore GC13A2 13MP camera sensor driver
 *
 * Copyright (c) 2026 PadProGT / Lenovo TB710FU mainline bring-up
 *
 * Hardware parameters and register sequences extracted from stock
 * /vendor/lib64/camera/com.qti.sensormodule.{lce,txd}_gc13a2.bin
 * (both vendor variants have byte-identical register sequences):
 *   - I2C 7-bit address: 0x39 (8-bit 0x72), 16-bit register map
 *   - Chip ID: reg 0x03f0..0x03f1 = 0x13a2
 *   - Supplies: dovdd (L4B 1.8V), dvdd (L2G 1.1V), avdd (L14B 2.8V)
 *   - MCLK: 19.2 MHz (from stock powerUp sequence; NOT 24 MHz!)
 *   - MIPI CSI-2: 4 data lanes, RAW10
 *     * 4208x3120 @ 30.09fps: link_freq 595.2 MHz, pixel_rate 476.16 MHz, HTS 4224, VTS 3248
 *     * 2104x1560 @ 30.16fps: link_freq 297.6 MHz, pixel_rate 238.08 MHz, HTS 4224, VTS 3240
 *   - Stream on: reg 0x0100 = 0x01; stream off: reg 0x0100 = 0x80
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

#include "gc13a2-regs.h"

#define GC13A2_NAME			"gc13a2"

#define GC13A2_REG_MODE_SELECT		CCI_REG8(0x0100)
#define GC13A2_MODE_STREAMING		0x01
#define GC13A2_MODE_STANDBY		0x80

#define GC13A2_REG_CHIP_ID		CCI_REG16(0x03f0)
#define GC13A2_CHIP_ID			0x13a2

#define GC13A2_REG_FRAME_LENGTH		CCI_REG16(0x0340)
#define GC13A2_REG_EXPOSURE		CCI_REG16(0x0202)
#define GC13A2_REG_ANALOGUE_GAIN	CCI_REG24(0x0204)

#define GC13A2_NATIVE_WIDTH		4208
#define GC13A2_NATIVE_HEIGHT		3120

#define GC13A2_DEFAULT_CLK_FREQ		19200000UL
#define GC13A2_MBUS_CODE		MEDIA_BUS_FMT_SGRBG10_1X10
#define GC13A2_BITS_PER_SAMPLE		10

#define GC13A2_EXPOSURE_MIN		4
#define GC13A2_EXPOSURE_STEP		1
#define GC13A2_EXPOSURE_MARGIN		16
#define GC13A2_VTS_MAX			0xffff

#define GC13A2_GAIN_MIN			0x0400
#define GC13A2_GAIN_MAX			0x4000
#define GC13A2_GAIN_DEFAULT		0x0400

#define GC13A2_LINK_FREQ_595MHZ		595200000LL
#define GC13A2_LINK_FREQ_297MHZ		297600000LL

static const s64 gc13a2_link_freq_menu[] = {
	GC13A2_LINK_FREQ_595MHZ,
	GC13A2_LINK_FREQ_297MHZ,
};

#define GC13A2_POWER_ON_SLEEP_US	(5 * USEC_PER_MSEC)
#define GC13A2_RESET_SLEEP_US		(5 * USEC_PER_MSEC)

static const char *const gc13a2_supply_names[] = {
	"dovdd",	/* cam_vio   L4B 1.8 V */
	"dvdd",		/* cam_vdig  L2G 1.1 V */
	"avdd",		/* cam_vana  L14B 2.8 V */
};

struct gc13a2_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts_def;
	u32 link_freq_idx;
	u64 pixel_rate;
	const struct cci_reg_sequence *regs;
	size_t num_regs;
};

static const struct gc13a2_mode gc13a2_modes[] = {
	{
		.width = 4208,
		.height = 3120,
		.hts = 4224,
		.vts_def = 3248,
		.link_freq_idx = 0,
		.pixel_rate = 476160000ULL,
		.regs = gc13a2_mode_4208x3120_regs,
		.num_regs = ARRAY_SIZE(gc13a2_mode_4208x3120_regs),
	},
	{
		.width = 2104,
		.height = 1560,
		.hts = 4224,
		.vts_def = 3240,
		.link_freq_idx = 1,
		.pixel_rate = 238080000ULL,
		.regs = gc13a2_mode_2104x1560_regs,
		.num_regs = ARRAY_SIZE(gc13a2_mode_2104x1560_regs),
	},
};

struct gc13a2 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *xclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[ARRAY_SIZE(gc13a2_supply_names)];

	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *analogue_gain;

	const struct gc13a2_mode *cur_mode;
	bool streaming;
};

static struct gc13a2 *to_gc13a2(struct v4l2_subdev *sd)
{
	return container_of(sd, struct gc13a2, sd);
}

static int gc13a2_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc13a2 *sensor = to_gc13a2(sd);
	int ret;

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);

	ret = regulator_bulk_enable(ARRAY_SIZE(gc13a2_supply_names),
				    sensor->supplies);
	if (ret) {
		dev_err(dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	fsleep(GC13A2_POWER_ON_SLEEP_US);

	ret = clk_prepare_enable(sensor->xclk);
	if (ret) {
		dev_err(dev, "failed to enable mclk: %d\n", ret);
		regulator_bulk_disable(ARRAY_SIZE(gc13a2_supply_names),
				       sensor->supplies);
		return ret;
	}

	fsleep(1000);
	gpiod_set_value_cansleep(sensor->reset_gpio, 0);
	fsleep(GC13A2_RESET_SLEEP_US);

	return 0;
}

static int gc13a2_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc13a2 *sensor = to_gc13a2(sd);

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	fsleep(1000);
	clk_disable_unprepare(sensor->xclk);
	regulator_bulk_disable(ARRAY_SIZE(gc13a2_supply_names),
			       sensor->supplies);
	return 0;
}

static int gc13a2_identify_module(struct gc13a2 *sensor)
{
	u64 val = 0;
	int ret;

	ret = cci_read(sensor->regmap, GC13A2_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(sensor->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != GC13A2_CHIP_ID) {
		dev_err(sensor->dev, "chip id mismatch: 0x%x != 0x%llx\n",
			GC13A2_CHIP_ID, val);
		return -ENXIO;
	}

	dev_info(sensor->dev, "GC13A2 identified (chip id 0x%llx)\n", val);
	return 0;
}

static int gc13a2_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gc13a2 *sensor = container_of(ctrl->handler, struct gc13a2, ctrls);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 max_exp = sensor->cur_mode->height + ctrl->val -
			      GC13A2_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sensor->exposure,
					 sensor->exposure->minimum,
					 max_t(s64, max_exp, GC13A2_EXPOSURE_MIN),
					 sensor->exposure->step,
					 min_t(s64, sensor->exposure->val, max_exp));
	}

	if (!pm_runtime_get_if_in_use(sensor->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		cci_write(sensor->regmap, GC13A2_REG_EXPOSURE, ctrl->val, &ret);
		break;
	case V4L2_CID_VBLANK:
		cci_write(sensor->regmap, GC13A2_REG_FRAME_LENGTH,
			  sensor->cur_mode->height + ctrl->val, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		/*
		 * GC13A2 gain is 24-bit across 0x0204..0x0206 holding (gain << 3):
		 *   0x0204 = (gain >> 13) & 0xff
		 *   0x0205 = (gain >> 5)  & 0xff
		 *   0x0206 = (gain << 3)  & 0xf8
		 * where gain = 0x0400 (1024) is 1.0x (matches init regs 00 20 00).
		 */
		cci_write(sensor->regmap, GC13A2_REG_ANALOGUE_GAIN,
			  (u64)ctrl->val << 3, &ret);
		break;
	default:
		break;
	}

	pm_runtime_put(sensor->dev);
	return ret;
}

static const struct v4l2_ctrl_ops gc13a2_ctrl_ops = {
	.s_ctrl = gc13a2_set_ctrl,
};

static int gc13a2_start_streaming(struct gc13a2 *sensor)
{
	const struct gc13a2_mode *mode = sensor->cur_mode;
	int ret;

	ret = cci_multi_reg_write(sensor->regmap, gc13a2_init_regs,
				  ARRAY_SIZE(gc13a2_init_regs), NULL);
	if (ret) {
		dev_err(sensor->dev, "failed to write init regs: %d\n", ret);
		return ret;
	}

	ret = cci_multi_reg_write(sensor->regmap, mode->regs, mode->num_regs,
				  NULL);
	if (ret) {
		dev_err(sensor->dev, "failed to write mode regs: %d\n", ret);
		return ret;
	}

	ret = __v4l2_ctrl_handler_setup(&sensor->ctrls);
	if (ret)
		return ret;

	return cci_write(sensor->regmap, GC13A2_REG_MODE_SELECT,
			 GC13A2_MODE_STREAMING, NULL);
}

static int gc13a2_stop_streaming(struct gc13a2 *sensor)
{
	return cci_write(sensor->regmap, GC13A2_REG_MODE_SELECT,
			 GC13A2_MODE_STANDBY, NULL);
}

static int gc13a2_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct gc13a2 *sensor = to_gc13a2(sd);
	struct v4l2_subdev_state *state;
	int ret = 0;

	state = v4l2_subdev_lock_and_get_active_state(sd);

	if (enable) {
		ret = pm_runtime_resume_and_get(sensor->dev);
		if (ret < 0)
			goto unlock;

		ret = gc13a2_start_streaming(sensor);
		if (ret < 0) {
			pm_runtime_put_sync(sensor->dev);
			goto unlock;
		}
	} else {
		gc13a2_stop_streaming(sensor);
		pm_runtime_put_sync(sensor->dev);
	}

	sensor->streaming = enable;

unlock:
	v4l2_subdev_unlock_state(state);
	return ret;
}

static int gc13a2_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = GC13A2_MBUS_CODE;
	return 0;
}

static int gc13a2_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(gc13a2_modes))
		return -EINVAL;

	if (fse->code != GC13A2_MBUS_CODE)
		return -EINVAL;

	fse->min_width = gc13a2_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = gc13a2_modes[fse->index].height;
	fse->max_height = fse->min_height;
	return 0;
}

static void gc13a2_update_pad_format(const struct gc13a2_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->code = GC13A2_MBUS_CODE;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
}

static int gc13a2_set_format(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state,
			     struct v4l2_subdev_format *fmt)
{
	struct gc13a2 *sensor = to_gc13a2(sd);
	const struct gc13a2_mode *mode;
	struct v4l2_mbus_framefmt *framefmt;

	mode = v4l2_find_nearest_size(gc13a2_modes, ARRAY_SIZE(gc13a2_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	gc13a2_update_pad_format(mode, &fmt->format);
	framefmt = v4l2_subdev_state_get_format(state, fmt->pad);
	if (framefmt)
		*framefmt = fmt->format;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE) {
		s64 vblank_def = mode->vts_def - mode->height;
		s64 vblank_max = GC13A2_VTS_MAX - mode->height;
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

static int gc13a2_get_selection(struct v4l2_subdev *sd,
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
		sel->r.width = GC13A2_NATIVE_WIDTH;
		sel->r.height = GC13A2_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int gc13a2_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);

	gc13a2_update_pad_format(&gc13a2_modes[0], fmt);
	return 0;
}

static int gc13a2_init_controls(struct gc13a2 *sensor)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &sensor->ctrls;
	const struct gc13a2_mode *mode = sensor->cur_mode;
	struct v4l2_fwnode_device_properties props;
	struct device *dev = sensor->dev;
	s64 hblank_val, vblank_def, vblank_max, exp_max;
	int ret;

	ret = v4l2_ctrl_handler_init(ctrl_hdlr, 8);
	if (ret)
		return ret;

	sensor->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &gc13a2_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   ARRAY_SIZE(gc13a2_link_freq_menu) - 1,
						   mode->link_freq_idx,
						   gc13a2_link_freq_menu);
	if (sensor->link_freq)
		sensor->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sensor->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &gc13a2_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       0, mode->pixel_rate, 1,
					       mode->pixel_rate);

	hblank_val = mode->hts - mode->width;
	sensor->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc13a2_ctrl_ops,
					   V4L2_CID_HBLANK, hblank_val,
					   hblank_val, 1, hblank_val);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank_def = mode->vts_def - mode->height;
	vblank_max = GC13A2_VTS_MAX - mode->height;
	sensor->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc13a2_ctrl_ops,
					   V4L2_CID_VBLANK, vblank_def,
					   vblank_max, 1, vblank_def);

	exp_max = mode->vts_def - GC13A2_EXPOSURE_MARGIN;
	sensor->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &gc13a2_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     GC13A2_EXPOSURE_MIN, exp_max,
					     GC13A2_EXPOSURE_STEP,
					     exp_max / 2);

	sensor->analogue_gain = v4l2_ctrl_new_std(ctrl_hdlr, &gc13a2_ctrl_ops,
						  V4L2_CID_ANALOGUE_GAIN,
						  GC13A2_GAIN_MIN,
						  GC13A2_GAIN_MAX, 1,
						  GC13A2_GAIN_DEFAULT);

	ret = v4l2_fwnode_device_parse(dev, &props);
	if (ret)
		goto error;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &gc13a2_ctrl_ops,
					      &props);
	if (ret)
		goto error;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		dev_err(dev, "control handler error: %d\n", ret);
		goto error;
	}

	sensor->sd.ctrl_handler = ctrl_hdlr;
	return 0;

error:
	v4l2_ctrl_handler_free(ctrl_hdlr);
	return ret;
}

static int gc13a2_check_hwcfg(struct device *dev)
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

	if (bus_cfg.bus.mipi_csi2.num_data_lanes &&
	    bus_cfg.bus.mipi_csi2.num_data_lanes != 4) {
		dev_err(dev, "expected 4 data lanes, got %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes);
		ret = -EINVAL;
	}

	v4l2_fwnode_endpoint_free(&bus_cfg);
	return ret;
}

static const struct v4l2_subdev_internal_ops gc13a2_internal_ops = {
	.init_state = gc13a2_init_state,
};

static const struct v4l2_subdev_video_ops gc13a2_video_ops = {
	.s_stream = gc13a2_s_stream,
};

static const struct v4l2_subdev_pad_ops gc13a2_pad_ops = {
	.enum_mbus_code = gc13a2_enum_mbus_code,
	.enum_frame_size = gc13a2_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = gc13a2_set_format,
	.get_selection = gc13a2_get_selection,
};

static const struct v4l2_subdev_ops gc13a2_subdev_ops = {
	.video = &gc13a2_video_ops,
	.pad = &gc13a2_pad_ops,
};

static int gc13a2_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gc13a2 *sensor;
	unsigned int i;
	int ret;

	ret = gc13a2_check_hwcfg(dev);
	if (ret)
		return ret;

	sensor = devm_kzalloc(dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = dev;
	sensor->cur_mode = &gc13a2_modes[0];

	sensor->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(sensor->regmap))
		return dev_err_probe(dev, PTR_ERR(sensor->regmap),
				     "failed to init CCI\n");

	sensor->xclk = devm_v4l2_sensor_clk_get_legacy(dev, NULL, true,
						       GC13A2_DEFAULT_CLK_FREQ);
	if (IS_ERR(sensor->xclk))
		return dev_err_probe(dev, PTR_ERR(sensor->xclk),
				     "failed to get xclk\n");

	for (i = 0; i < ARRAY_SIZE(gc13a2_supply_names); i++)
		sensor->supplies[i].supply = gc13a2_supply_names[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(gc13a2_supply_names),
				      sensor->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	sensor->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(sensor->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&sensor->sd, client, &gc13a2_subdev_ops);
	sensor->sd.internal_ops = &gc13a2_internal_ops;

	ret = gc13a2_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on sensor\n");

	ret = gc13a2_identify_module(sensor);
	if (ret)
		goto err_power_off;

	ret = gc13a2_init_controls(sensor);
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
	gc13a2_power_off(dev);
	return ret;
}

static void gc13a2_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gc13a2 *sensor = to_gc13a2(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&sensor->ctrls);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		gc13a2_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
}

static DEFINE_RUNTIME_DEV_PM_OPS(gc13a2_pm_ops, gc13a2_power_off,
				 gc13a2_power_on, NULL);

static const struct of_device_id gc13a2_of_match[] = {
	{ .compatible = "galaxycore,gc13a2" },
	{ }
};
MODULE_DEVICE_TABLE(of, gc13a2_of_match);

static struct i2c_driver gc13a2_i2c_driver = {
	.driver = {
		.name = GC13A2_NAME,
		.of_match_table = gc13a2_of_match,
		.pm = pm_ptr(&gc13a2_pm_ops),
	},
	.probe = gc13a2_probe,
	.remove = gc13a2_remove,
};

module_i2c_driver(gc13a2_i2c_driver);

MODULE_DESCRIPTION("GalaxyCore GC13A2 camera sensor driver");
MODULE_AUTHOR("PadProGT TB710FU bring-up");
MODULE_LICENSE("GPL");
