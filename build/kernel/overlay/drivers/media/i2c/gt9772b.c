// SPDX-License-Identifier: GPL-2.0
/*
 * Giantec GT9772B voice coil motor driver
 *
 * The GT9772B is a 10-bit DAC VCM driver (0..1023, ~100 mA sink) used as the
 * autofocus actuator of the rear OV13B10 module on the Lenovo TB710FU.  It
 * shares the register layout of the Giantec GT97xx / Dongwoon DW976x family:
 *
 *   0x02  ring/AAC + power-down control	bit0 = PD, bit1 = AAC/ringing
 *   0x03  DAC D[9:8]
 *   0x04  DAC D[7:0]
 *
 * Provenance of the register map (no value is guessed from a datasheet we do
 * not have):
 *   - The stock Android camera configuration names the actuator "gt9772b"
 *     (lib64/camera/com.qti.sensormodule.qtech_ov13b10.bin, actuatorDriver
 *     section of the QTI chromatix blob).
 *   - gt98xx/gt9772b vendor drivers and the mainline dw9768 driver, which
 *     already lists giantec,gt9769, use 0x02/0x03/0x04 with D[9:8] in the
 *     MSB register and D[7:0] in the LSB register.
 *   - The whole sequence is validated empirically on the device: DAC values
 *     are swept while the OV13B10 streams and the lens response is measured
 *     from the frame sharpness (tools/af_sweep.py).  A wrong register map
 *     shows up there immediately as a flat curve.
 *
 * TODO: t_OPR (PD release to first I2C command) is inherited from dw9768
 *       (1 ms) and has not been measured on this part yet.
 * TODO: lens settling time (MOVE_US) is a conservative bring-up value; the
 *       GT9772B datasheet figure is not available here.
 * TODO: AAC (ringing control) is left disabled; the vibration parameters are
 *       unknown for this part and direct mode is sufficient for CDAF.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-subdev.h>

#define GT9772B_NAME			"gt9772b"
#define GT9772B_MAX_FOCUS_POS		(BIT(10) - 1)
#define GT9772B_FOCUS_STEPS		1

#define GT9772B_RING_PD_CONTROL_REG	0x02
#define GT9772B_PD_MODE_OFF		0x00
#define GT9772B_PD_MODE_EN		BIT(0)

#define GT9772B_MSB_ADDR		0x03
#define GT9772B_LSB_ADDR		0x04

#define GT9772B_T_OPR_US		1000
#define GT9772B_MOVE_US			2000

/* Step size (in DAC counts) used for smooth ramping and soft-landing. */
#define GT9772B_MOVE_STEPS		32

#define GT9772B_AUTOSUSPEND_MS		200

struct gt9772b {
	struct regulator *vdd;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *focus;
	struct v4l2_subdev sd;
	bool powered;
	u16 current_dac;
};

static inline struct gt9772b *sd_to_gt9772b(struct v4l2_subdev *sd)
{
	return container_of(sd, struct gt9772b, sd);
}

static int gt9772b_write_dac(struct gt9772b *vcm, u16 val)
{
	struct i2c_client *client = v4l2_get_subdevdata(&vcm->sd);

	/*
	 * D[9:8] belong to 0x03 and D[7:0] to 0x04, i.e. the MSB comes first
	 * on the wire: a single word write with swapped byte order.
	 */
	return i2c_smbus_write_word_swapped(client, GT9772B_MSB_ADDR, val);
}

static int gt9772b_ramp_dac(struct gt9772b *vcm, u16 target)
{
	u16 cur = vcm->current_dac;
	int ret;

	if (cur == target)
		return gt9772b_write_dac(vcm, target);

	while (cur != target) {
		if (cur < target)
			cur = min_t(u16, cur + GT9772B_MOVE_STEPS, target);
		else if (cur > target + GT9772B_MOVE_STEPS)
			cur -= GT9772B_MOVE_STEPS;
		else
			cur = target;

		ret = gt9772b_write_dac(vcm, cur);
		if (ret < 0)
			return ret;

		vcm->current_dac = cur;

		if (cur != target)
			usleep_range(GT9772B_MOVE_US, GT9772B_MOVE_US + 500);
	}

	return 0;
}

static int gt9772b_power_on(struct gt9772b *vcm)
{
	struct i2c_client *client = v4l2_get_subdevdata(&vcm->sd);
	int ret;

	ret = regulator_enable(vcm->vdd);
	if (ret)
		return ret;

	usleep_range(GT9772B_T_OPR_US, GT9772B_T_OPR_US + 100);

	/* Release power-down, direct (non-AAC) mode. */
	ret = i2c_smbus_write_byte_data(client, GT9772B_RING_PD_CONTROL_REG,
					GT9772B_PD_MODE_OFF);
	if (ret < 0)
		goto err_disable;

	usleep_range(GT9772B_T_OPR_US, GT9772B_T_OPR_US + 100);
	vcm->current_dac = 0;

	/*
	 * Restore cached focus only when resuming an already-active session
	 * (e.g., system resume while a camera client holds focus).  On normal
	 * demand-powered wake from s_ctrl(), vcm->powered is still false and
	 * s_ctrl() ramps smoothly from 0 to the requested target.
	 */
	if (vcm->powered && vcm->focus->val > 0) {
		ret = gt9772b_ramp_dac(vcm, vcm->focus->val);
		if (ret < 0)
			goto err_disable;
	}

	return 0;

err_disable:
	i2c_smbus_write_byte_data(client, GT9772B_RING_PD_CONTROL_REG,
				  GT9772B_PD_MODE_EN);
	regulator_disable(vcm->vdd);
	vcm->current_dac = 0;

	return ret;
}

static int gt9772b_power_off(struct gt9772b *vcm)
{
	struct i2c_client *client = v4l2_get_subdevdata(&vcm->sd);
	int ret;

	/*
	 * Soft-land the lens to its mechanical rest position before cutting
	 * coil power so sudden loss of holding current does not click.
	 */
	if (vcm->current_dac > 0) {
		ret = gt9772b_ramp_dac(vcm, 0);
		if (ret < 0)
			dev_err(&client->dev, "soft-landing failed: %d\n", ret);
		else
			usleep_range(GT9772B_MOVE_US, GT9772B_MOVE_US + 500);
	}

	/*
	 * Power down the coil before disabling vdd.  An I2C failure here must
	 * not keep the rail enabled.
	 */
	i2c_smbus_write_byte_data(client, GT9772B_RING_PD_CONTROL_REG,
				  GT9772B_PD_MODE_EN);
	usleep_range(GT9772B_T_OPR_US, GT9772B_T_OPR_US + 100);
	regulator_disable(vcm->vdd);
	vcm->current_dac = 0;

	return 0;
}

static int gt9772b_runtime_suspend(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gt9772b *vcm = sd_to_gt9772b(sd);

	return gt9772b_power_off(vcm);
}

static int gt9772b_runtime_resume(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gt9772b *vcm = sd_to_gt9772b(sd);
	int ret;

	ret = gt9772b_power_on(vcm);
	if (ret < 0) {
		dev_err(dev, "failed to power on: %d\n", ret);
		return ret;
	}

	return 0;
}

static int gt9772b_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gt9772b *vcm = container_of(ctrl->handler, struct gt9772b,
					   ctrls);
	struct device *dev = vcm->sd.dev;
	int ret;

	if (ctrl->id != V4L2_CID_FOCUS_ABSOLUTE)
		return 0;

	if (ctrl->val > 0) {
		bool was_powered = vcm->powered;

		if (!was_powered) {
			ret = pm_runtime_resume_and_get(dev);
			if (ret < 0)
				return ret;
			vcm->powered = true;
		}

		ret = gt9772b_ramp_dac(vcm, ctrl->val);
		if (ret < 0) {
			dev_err(dev, "failed to set focus %d: %d\n",
				ctrl->val, ret);
			if (!was_powered) {
				vcm->powered = false;
				pm_runtime_mark_last_busy(dev);
				pm_runtime_put_autosuspend(dev);
			}
			return ret;
		}

		return 0;
	}

	/*
	 * Focus == 0: park and release runtime PM.  If already suspended,
	 * return immediately without waking the VCM.
	 */
	if (!vcm->powered)
		return 0;

	ret = gt9772b_ramp_dac(vcm, 0);
	if (ret < 0)
		dev_err(dev, "failed to soft-land focus: %d\n", ret);
	else
		usleep_range(GT9772B_MOVE_US, GT9772B_MOVE_US + 500);

	vcm->powered = false;
	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);

	return 0;
}

static const struct v4l2_ctrl_ops gt9772b_ctrl_ops = {
	.s_ctrl = gt9772b_set_ctrl,
};

static const struct v4l2_subdev_ops gt9772b_ops = { };

static int gt9772b_init_controls(struct gt9772b *vcm)
{
	struct v4l2_ctrl_handler *hdl = &vcm->ctrls;

	v4l2_ctrl_handler_init(hdl, 1);

	vcm->focus = v4l2_ctrl_new_std(hdl, &gt9772b_ctrl_ops,
				       V4L2_CID_FOCUS_ABSOLUTE, 0,
				       GT9772B_MAX_FOCUS_POS,
				       GT9772B_FOCUS_STEPS, 0);
	if (hdl->error)
		return hdl->error;

	vcm->sd.ctrl_handler = hdl;

	return 0;
}

static int gt9772b_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gt9772b *vcm;
	bool full_power;
	int ret;

	vcm = devm_kzalloc(dev, sizeof(*vcm), GFP_KERNEL);
	if (!vcm)
		return -ENOMEM;

	v4l2_i2c_subdev_init(&vcm->sd, client, &gt9772b_ops);

	vcm->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(vcm->vdd))
		return dev_err_probe(dev, PTR_ERR(vcm->vdd),
				     "failed to get vdd supply\n");

	ret = gt9772b_init_controls(vcm);
	if (ret)
		goto err_free_handler;

	vcm->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;

	ret = media_entity_pads_init(&vcm->sd.entity, 0, NULL);
	if (ret < 0)
		goto err_free_handler;

	vcm->sd.entity.function = MEDIA_ENT_F_LENS;

	/*
	 * Device tree systems use demand-driven runtime PM: the rail stays off
	 * while idle (even if userspace such as wireplumber keeps the subdev
	 * fd open) and is only enabled when focus > 0 is requested.
	 */
	full_power = (is_acpi_node(dev_fwnode(dev)) &&
		      acpi_dev_state_d0(dev)) ||
		     (is_of_node(dev_fwnode(dev)) && !IS_ENABLED(CONFIG_PM));
	if (full_power) {
		ret = gt9772b_power_on(vcm);
		if (ret < 0) {
			dev_err(dev, "failed to power on: %d\n", ret);
			goto err_clean_entity;
		}
		pm_runtime_set_active(dev);
	} else {
		pm_runtime_set_suspended(dev);
	}

	pm_runtime_set_autosuspend_delay(dev, GT9772B_AUTOSUSPEND_MS);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev(&vcm->sd);
	if (ret < 0) {
		dev_err(dev, "failed to register V4L2 subdev: %d\n", ret);
		goto err_power_off;
	}

	pm_runtime_idle(dev);

	return 0;

err_power_off:
	pm_runtime_dont_use_autosuspend(dev);
	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev))
		gt9772b_power_off(vcm);
	pm_runtime_set_suspended(dev);
err_clean_entity:
	media_entity_cleanup(&vcm->sd.entity);
err_free_handler:
	v4l2_ctrl_handler_free(&vcm->ctrls);

	return ret;
}

static void gt9772b_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gt9772b *vcm = sd_to_gt9772b(sd);
	struct device *dev = &client->dev;

	v4l2_async_unregister_subdev(&vcm->sd);
	v4l2_ctrl_handler_free(&vcm->ctrls);
	media_entity_cleanup(&vcm->sd.entity);

	if (vcm->powered) {
		vcm->powered = false;
		pm_runtime_put_noidle(dev);
	}
	pm_runtime_dont_use_autosuspend(dev);
	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev))
		gt9772b_power_off(vcm);
	pm_runtime_set_suspended(dev);
}

static const struct of_device_id gt9772b_of_table[] = {
	{ .compatible = "giantec,gt9772b" },
	{ }
};
MODULE_DEVICE_TABLE(of, gt9772b_of_table);

static const struct dev_pm_ops gt9772b_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(gt9772b_runtime_suspend, gt9772b_runtime_resume, NULL)
};

static struct i2c_driver gt9772b_i2c_driver = {
	.driver = {
		.name = GT9772B_NAME,
		.pm = &gt9772b_pm_ops,
		.of_match_table = gt9772b_of_table,
	},
	.probe = gt9772b_probe,
	.remove = gt9772b_remove,
};
module_i2c_driver(gt9772b_i2c_driver);

MODULE_AUTHOR("TB710FU camera bring-up");
MODULE_DESCRIPTION("Giantec GT9772B VCM driver");
MODULE_LICENSE("GPL v2");
