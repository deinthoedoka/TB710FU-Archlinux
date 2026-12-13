// SPDX-License-Identifier: GPL-2.0-only
/*
 * TB710FU PM8550 flash LED runtime enabler.
 *
 * The OEM-derived DTB carries pmic@1/led-controller@ee00 with status="disabled"
 * and no LED child nodes, so leds-qcom-flash never binds. This module applies a
 * devicetree overlay at runtime (CONFIG_OF_CONFIGFS is not set on this kernel,
 * so configfs overlays are unavailable) and then fixes up the platform device
 * parent: OF hotplug attaches new platform devices to the *platform* bus parent,
 * but qcom_flash_led_probe() needs the SPMI PMIC parent for dev_get_regmap().
 */
#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/spmi.h>

#define FLASH_PATH "/soc@0/spmi@c400000/pmic@1/led-controller@ee00"
#define OVERLAY_NAME "tb-flash.dtbo"

static int overlay_id = -1;

static int __init tb_flash_init(void)
{
	const struct firmware *fw;
	struct device_node *node, *parent;
	struct spmi_device *spmi;
	struct platform_device *pdev;
	int ret;

	ret = request_firmware_direct(&fw, OVERLAY_NAME, NULL);
	if (ret) {
		pr_err("tb-flash-overlay: request_firmware(%s) rc=%d\n", OVERLAY_NAME, ret);
		return ret;
	}

	ret = of_overlay_fdt_apply(fw->data, fw->size, &overlay_id, NULL);
	release_firmware(fw);
	if (ret) {
		pr_err("tb-flash-overlay: overlay apply rc=%d\n", ret);
		return ret;
	}

	node = of_find_node_by_path(FLASH_PATH);
	if (!node) {
		pr_err("tb-flash-overlay: %s not found\n", FLASH_PATH);
		goto undo;
	}
	parent = of_get_parent(node);
	spmi = spmi_find_device_by_of_node(parent);
	pdev = of_find_device_by_node(node);
	ret = -ENODEV;
	if (!spmi || !pdev) {
		pr_err("tb-flash-overlay: spmi=%p pdev=%p\n", spmi, pdev);
		goto put;
	}

	/* OF hotplug only locates platform parents; the PMIC is an SPMI device. */
	if (pdev->dev.parent != &spmi->dev) {
		if (pdev->dev.driver) {
			ret = -EBUSY;
			goto put;
		}
		ret = device_move(&pdev->dev, &spmi->dev, DPM_ORDER_DEV_LAST);
		if (ret) {
			pr_err("tb-flash-overlay: device_move rc=%d\n", ret);
			goto put;
		}
	}

	ret = pdev->dev.driver ? 1 : device_attach(&pdev->dev);
	ret = ret > 0 ? 0 : (ret < 0 ? ret : -ENODEV);
	if (!ret)
		pr_info("tb-flash-overlay: flash LED bound (overlay id %d)\n", overlay_id);

put:
	put_device(&pdev->dev);
	spmi_device_put(spmi);
	of_node_put(parent);
	of_node_put(node);
	if (!ret)
		return 0;
undo:
	if (overlay_id >= 0)
		of_overlay_remove(&overlay_id);
	return ret;
}

static void __exit tb_flash_exit(void)
{
	int ret = of_overlay_remove(&overlay_id);
	pr_info("tb-flash-overlay: removal rc=%d\n", ret);
}

module_init(tb_flash_init);
module_exit(tb_flash_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TB710FU PM8550 flash overlay with correct SPMI parent");
