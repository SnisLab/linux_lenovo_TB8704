// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2017-18 Linaro Limited

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/reboot-mode.h>
#include <linux/regmap.h>

#define PON_SOFT_RB_SPARE		0x8f

#define GEN1_REASON_SHIFT		2
#define GEN2_REASON_SHIFT		1

#define NO_REASON_SHIFT			0

struct pm8916_pon {
	struct device *dev;
	struct regmap *regmap;
	u32 baseaddr;
	struct reboot_mode_driver reboot_mode;
	long reason_shift;
};

static int pm8916_reboot_mode_write(struct reboot_mode_driver *reboot,
				    unsigned int magic)
{
	struct pm8916_pon *pon = container_of
			(reboot, struct pm8916_pon, reboot_mode);
	int ret;

	ret = regmap_update_bits(pon->regmap,
				 pon->baseaddr + PON_SOFT_RB_SPARE,
				 GENMASK(7, pon->reason_shift),
				 magic << pon->reason_shift);
	if (ret < 0)
		dev_err(pon->dev, "update reboot mode bits failed\n");

	return ret;
}

/*
 * Test aid: pre-set a reboot-mode magic at probe, so that any later reset
 * (panic, watchdog bite, plain reboot) lands in that boot mode, e.g.
 * qcom_pon.default_mode=2 (bootloader on pm8916-style PONs).
 */
static int default_mode = -1;
module_param(default_mode, int, 0444);
MODULE_PARM_DESC(default_mode, "reboot-mode magic written at probe (-1 = off)");

static bool warm_reset;
module_param(warm_reset, bool, 0444);
MODULE_PARM_DESC(warm_reset, "configure PS_HOLD reset type to warm reset at probe (keeps IMEM)");

#define PON_PS_HOLD_RST_CTL	0x5a
#define PON_PS_HOLD_RST_CTL2	0x5b
#define PON_RESET_EN		BIT(7)
#define PON_POWER_OFF_MASK	0xf
#define PON_WARM_RESET		0x1
#define PON_SHUTDOWN		0x4
#define PON_HARD_RESET		0x7

/* PS_HOLD reset type: what the PMIC does when PS_HOLD drops */
static void pm8916_pon_set_ps_hold_type(struct pm8916_pon *pon, unsigned int type)
{
	regmap_update_bits(pon->regmap, pon->baseaddr + PON_PS_HOLD_RST_CTL2,
			   PON_RESET_EN, 0);
	udelay(500);
	regmap_update_bits(pon->regmap, pon->baseaddr + PON_PS_HOLD_RST_CTL,
			   PON_POWER_OFF_MASK, type);
	regmap_update_bits(pon->regmap, pon->baseaddr + PON_PS_HOLD_RST_CTL2,
			   PON_RESET_EN, PON_RESET_EN);
}

/*
 * The bootloader (or an earlier boot) may have left PS_HOLD configured for a
 * (warm) reset, in which case "poweroff" just restarts the device. Program the
 * intended action before the PS_HOLD based power-off/restart handlers run.
 */
static int pm8916_pon_sys_off_prepare(struct sys_off_data *data)
{
	struct pm8916_pon *pon = data->cb_data;

	if (data->mode == SYS_OFF_MODE_POWER_OFF_PREPARE)
		pm8916_pon_set_ps_hold_type(pon, PON_SHUTDOWN);
	else
		pm8916_pon_set_ps_hold_type(pon, warm_reset ? PON_WARM_RESET : PON_HARD_RESET);

	return NOTIFY_DONE;
}

static int pm8916_pon_probe(struct platform_device *pdev)
{
	struct pm8916_pon *pon;
	long reason_shift;
	int error;

	pon = devm_kzalloc(&pdev->dev, sizeof(*pon), GFP_KERNEL);
	if (!pon)
		return -ENOMEM;

	pon->dev = &pdev->dev;

	pon->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!pon->regmap) {
		dev_err(&pdev->dev, "failed to locate regmap\n");
		return -ENODEV;
	}

	error = of_property_read_u32(pdev->dev.of_node, "reg",
				     &pon->baseaddr);
	if (error)
		return error;

	reason_shift = (long)of_device_get_match_data(&pdev->dev);

	error = devm_register_sys_off_handler(&pdev->dev, SYS_OFF_MODE_POWER_OFF_PREPARE,
					      SYS_OFF_PRIO_DEFAULT,
					      pm8916_pon_sys_off_prepare, pon);
	if (error)
		return error;
	error = devm_register_sys_off_handler(&pdev->dev, SYS_OFF_MODE_RESTART_PREPARE,
					      SYS_OFF_PRIO_DEFAULT,
					      pm8916_pon_sys_off_prepare, pon);
	if (error)
		return error;

	if (warm_reset) {
		unsigned int c1 = 0, c2 = 0;

		pm8916_pon_set_ps_hold_type(pon, PON_WARM_RESET);
		regmap_read(pon->regmap, pon->baseaddr + PON_PS_HOLD_RST_CTL, &c1);
		regmap_read(pon->regmap, pon->baseaddr + PON_PS_HOLD_RST_CTL2, &c2);
		dev_info(&pdev->dev, "PS_HOLD reset type set to warm: CTL=0x%02x CTL2=0x%02x\n", c1, c2);
	}

	if (reason_shift != NO_REASON_SHIFT) {
		pon->reboot_mode.dev = &pdev->dev;
		pon->reason_shift = reason_shift;
		pon->reboot_mode.write = pm8916_reboot_mode_write;
		error = devm_reboot_mode_register(&pdev->dev, &pon->reboot_mode);
		if (error) {
			dev_err(&pdev->dev, "can't register reboot mode\n");
			return error;
		}
		if (default_mode >= 0) {
			unsigned int val = 0;

			pm8916_reboot_mode_write(&pon->reboot_mode, default_mode);
			regmap_read(pon->regmap, pon->baseaddr + PON_SOFT_RB_SPARE, &val);
			dev_info(&pdev->dev, "default reboot mode %d preset, SOFT_RB_SPARE=0x%02x\n",
				 default_mode, val);
		}
	}

	platform_set_drvdata(pdev, pon);

	return devm_of_platform_populate(&pdev->dev);
}

static const struct of_device_id pm8916_pon_id_table[] = {
	{ .compatible = "qcom,pm8916-pon", .data = (void *)GEN1_REASON_SHIFT },
	{ .compatible = "qcom,pm8941-pon", .data = (void *)NO_REASON_SHIFT },
	{ .compatible = "qcom,pms405-pon", .data = (void *)GEN1_REASON_SHIFT },
	{ .compatible = "qcom,pm8998-pon", .data = (void *)GEN2_REASON_SHIFT },
	{ .compatible = "qcom,pmk8350-pon", .data = (void *)GEN2_REASON_SHIFT },
	{ }
};
MODULE_DEVICE_TABLE(of, pm8916_pon_id_table);

static struct platform_driver pm8916_pon_driver = {
	.probe = pm8916_pon_probe,
	.driver = {
		.name = "pm8916-pon",
		.of_match_table = pm8916_pon_id_table,
	},
};
module_platform_driver(pm8916_pon_driver);

MODULE_DESCRIPTION("pm8916 Power On driver");
MODULE_LICENSE("GPL v2");
