// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2023, Linaro Limited
 * PM8550B device-mode sequence from Linux phy-qcom-eusb2-repeater.c.
 * ABL supplies the shared vdd18/vdd3 rails; never drop its power votes.
 */
#include <dm.h>
#include <dm/read.h>
#include <generic-phy.h>
#include <power/pmic.h>
#include <linux/delay.h>
#include <linux/bitops.h>

#define EUSB2_RPTR_STATUS 0x08
#define RPTR_OK BIT(7)
#define EUSB2_EN_CTL1 0x46
#define EUSB2_RPTR_EN BIT(7)
#define EUSB2_TUNE_IUSB2 0x51
#define EUSB2_TUNE_SQUELCH_U 0x54
#define EUSB2_TUNE_USB2_PREEM 0x57
#define EUSB2_FORCE_EN_5 0xe8
#define EUSB2_FORCE_VAL_5 0xed

struct pm8550b_eusb2_priv {
	u32 base;
};

static int pm8550b_eusb2_init(struct phy *phy)
{
	struct udevice *pmic = phy->dev->parent;
	struct pm8550b_eusb2_priv *priv = dev_get_priv(phy->dev);
	static const struct { u8 reg, val; } sequence[] = {
		{ EUSB2_EN_CTL1, EUSB2_RPTR_EN },
		{ EUSB2_TUNE_IUSB2, 0x8 },
		{ EUSB2_TUNE_SQUELCH_U, 0x3 },
		{ EUSB2_TUNE_USB2_PREEM, 0x5 },
		/* Clear the host-mode workaround left by the previous stage. */
		{ EUSB2_FORCE_EN_5, 0 },
		{ EUSB2_FORCE_VAL_5, 0 },
	};
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(sequence); i++) {
		ret = pmic_reg_write(pmic, priv->base + sequence[i].reg,
				     sequence[i].val);
		if (ret)
			goto disable;
	}
	/* Bound the wait to 5 ms, and distinguish SPMI failure from timeout. */
	for (i = 0; i < 100; i++) {
		ret = pmic_reg_read(pmic, priv->base + EUSB2_RPTR_STATUS);
		if (ret < 0)
			goto disable;
		if (ret & RPTR_OK)
			return 0;
		udelay(50);
	}
	ret = -ETIMEDOUT;
disable:
	/* generic_phy_init() does not retain a failed init for later exit. */
	pmic_reg_write(pmic, priv->base + EUSB2_EN_CTL1, 0);
	return ret;
}

static int pm8550b_eusb2_exit(struct phy *phy)
{
	struct pm8550b_eusb2_priv *priv = dev_get_priv(phy->dev);

	return pmic_reg_write(phy->dev->parent, priv->base + EUSB2_EN_CTL1, 0);
}

static int pm8550b_eusb2_probe(struct udevice *dev)
{
	struct pm8550b_eusb2_priv *priv = dev_get_priv(dev);
	int ret;

	ret = dev_read_u32(dev, "reg", &priv->base);
	if (ret)
		return ret;
	if (priv->base > 0xff00)
		return -EINVAL;
	return 0;
}

static struct phy_ops pm8550b_eusb2_ops = {
	.init = pm8550b_eusb2_init,
	.exit = pm8550b_eusb2_exit,
};

static const struct udevice_id pm8550b_eusb2_ids[] = {
	{ .compatible = "qcom,pm8550b-eusb2-repeater" },
	{ }
};

U_BOOT_DRIVER(pm8550b_eusb2) = {
	.name = "pm8550b-eusb2",
	.id = UCLASS_PHY,
	.of_match = pm8550b_eusb2_ids,
	.ops = &pm8550b_eusb2_ops,
	.probe = pm8550b_eusb2_probe,
	.priv_auto = sizeof(struct pm8550b_eusb2_priv),
};
