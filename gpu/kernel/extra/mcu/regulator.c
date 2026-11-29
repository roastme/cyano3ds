// SPDX-License-Identifier: GPL-2.0
/*
 * ctr/regulator.c
 *
 * Copyright (C) 2021 Santiago Herrera
 */

#define DRIVER_NAME "3dsmcu-regulator"
#define pr_fmt(fmt) DRIVER_NAME ": " fmt

#include <linux/of.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/property.h>
#include <linux/mod_devicetable.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/reboot.h>

#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>

#define REGULATOR_DEFAULT_DELAY	150000 // 150ms

/*
 * Short-press power button: the MCU cuts power when the "Power off"
 * bit is written.  A system-power-controller regulator installs a
 * reboot notifier (process context, IRQs on, before device_shutdown)
 * and a pm_power_off fallback so reboot(RB_POWER_OFF) really switches
 * the console off.
 */
static struct regmap *ctr_poweroff_map;
static u32 ctr_poweroff_reg;
static u32 ctr_poweroff_val;

static void ctr_poweroff_cmd(void)
{
	if (ctr_poweroff_map)
		regmap_write(ctr_poweroff_map, ctr_poweroff_reg,
			     ctr_poweroff_val);
}

static int ctr_poweroff_notify(struct notifier_block *nb,
			       unsigned long action, void *data)
{
	if (action == SYS_POWER_OFF)
		ctr_poweroff_cmd();
	return NOTIFY_DONE;
}

static struct notifier_block ctr_poweroff_nb = {
	.notifier_call = ctr_poweroff_notify,
};

static void ctr_pm_power_off(void)
{
	ctr_poweroff_cmd();
}

static struct regulator_ops ctr_regulator_ops = {
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
};

static int ctr_regulator_probe(struct platform_device *pdev)
{
	struct device *dev;
	struct regmap *map;
	struct regulator_dev *rdev;
	u32 base, on, off, tdelay;
	struct regulator_desc *rdesc;
	struct regulator_config rcfg = {};

	dev = &pdev->dev;
	if (!dev->parent)
		return -ENODEV;

	map = dev_get_regmap(dev->parent, NULL);
	if (!map)
		return -ENODEV;

	if (of_property_read_u32(dev->of_node, "reg", &base))
		return -EINVAL;

	if (of_property_read_u32(dev->of_node, "on", &on))
		return -EINVAL;

	if (of_property_read_u32(dev->of_node, "off", &off))
		return -EINVAL;

	rdesc = devm_kzalloc(dev, sizeof(*rdesc), GFP_KERNEL);
	if (!rdesc)
		return -ENOMEM;

	if (of_property_read_u32(dev->of_node, "delay-us", &tdelay))
		tdelay = REGULATOR_DEFAULT_DELAY;

	rdesc->name = dev_name(dev);
	rdesc->id = -1;
	rdesc->type = REGULATOR_VOLTAGE;
	rdesc->owner = THIS_MODULE;
	rdesc->enable_time = tdelay;
	rdesc->off_on_delay = tdelay;
	rdesc->enable_reg = base;
	rdesc->enable_mask = on | off;
	rdesc->enable_val = on;
	rdesc->disable_val = off;
	rdesc->ops = &ctr_regulator_ops;

	rcfg.dev = dev;
	rcfg.of_node = dev->of_node;
	rcfg.regmap = map;

	/* devm_regulator_register() returns a struct regulator_dev *, not
	 * an int: returning the truncated pointer as an error was what made
	 * every MCU regulator probe fail (and left pm_power_off unset). */
	rdev = devm_regulator_register(dev, rdesc, &rcfg);
	if (IS_ERR(rdev))
		return PTR_ERR(rdev);

	if (of_property_read_bool(dev->of_node, "system-power-controller")) {
		ctr_poweroff_map = map;
		ctr_poweroff_reg = base;
		ctr_poweroff_val = off;
		register_reboot_notifier(&ctr_poweroff_nb);
		pm_power_off = ctr_pm_power_off;
		dev_info(dev, "registered as system power-off controller\n");
	}
	return 0;
}

static int ctr_regulator_remove(struct platform_device *pdev)
{
	return 0;
}

static const struct of_device_id ctr_regulator_of_match[] = {
	{ .compatible = "nintendo," DRIVER_NAME },
	{}
};
MODULE_DEVICE_TABLE(of, ctr_regulator_of_match);

static struct platform_driver ctr_regulator_driver = {
	.probe = ctr_regulator_probe,
	.remove = ctr_regulator_remove,

	.driver = {
		.name = DRIVER_NAME,
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(ctr_regulator_of_match),
	},
};
module_platform_driver(ctr_regulator_driver);

MODULE_DESCRIPTION("Nintendo 3DS MCU power regulator driver");
MODULE_AUTHOR("Santiago Herrera");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:" DRIVER_NAME);
