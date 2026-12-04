// SPDX-License-Identifier: GPL-2.0-only
/*
 * Battery voltage and a voltage-based charge estimate from the MT6351 PMIC.
 *
 * The PMIC also has a coulomb counter, which the vendor kernel feeds into a
 * software fuel gauge. This driver does not use it: it samples the battery
 * voltage with the AUXADC and looks the capacity up in the battery's
 * open-circuit voltage table. Under load the estimate reads low and while
 * charging it reads high, by the voltage drop over the cell's internal
 * resistance.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define MT6351_STRUP_CON14		0x001c
#define STRUP_AUXADC_RSTB_SW		BIT(5)
#define STRUP_AUXADC_START_SEL		BIT(6)
#define STRUP_AUXADC_RSTB_SEL		BIT(7)
#define MT6351_TOP_CKPDN_CON0_CLR	0x023e
#define RG_AUXADC_SMPS_CK_PDN		BIT(9)
#define MT6351_TOP_CKPDN_CON1_CLR	0x0244
#define RG_AUXADC_CK_PDN		BIT(10)
#define MT6351_TOP_CKHWEN_CON0_CLR	0x0286
#define RG_AUXADC_SMPS_CK_PDN_HWEN	BIT(4)
#define MT6351_AUXADC_ADC23		0x0e2e	/* channel 0, requested by the AP */
#define AUXADC_ADC_RDY			BIT(15)
#define AUXADC_ADC_OUT_CH0		GENMASK(14, 0)
#define MT6351_AUXADC_RQST0_SET		0x0e98
#define AUXADC_RQST_CH0_BATSNS		BIT(0)
#define MT6351_AUXADC_CON0		0x0ea2
#define AUXADC_CK_AON			BIT(15)

/* Channel 0: 15 bits over 1.8 V, behind a 3:1 divider */
#define BATSNS_FULL_SCALE_UV		(3 * 1800000)
#define BATSNS_SAMPLES			4
#define MT6351_BATTERY_POLL		(30 * HZ)

struct mt6351_battery {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_battery_info *info;
	struct delayed_work work;
	struct mutex lock;	/* one conversion at a time */
};

static int mt6351_battery_read_once(struct mt6351_battery *bat, int *uv)
{
	unsigned int val;
	int ret;

	ret = regmap_write(bat->regmap, MT6351_AUXADC_RQST0_SET,
			   AUXADC_RQST_CH0_BATSNS);
	if (ret)
		return ret;

	usleep_range(100, 200);

	ret = regmap_read_poll_timeout(bat->regmap, MT6351_AUXADC_ADC23, val,
				       val & AUXADC_ADC_RDY, 200, 20000);
	if (ret)
		return ret;

	*uv = (u64)(val & AUXADC_ADC_OUT_CH0) * BATSNS_FULL_SCALE_UV >> 15;

	return 0;
}

static int mt6351_battery_voltage(struct mt6351_battery *bat, int *uv)
{
	int i, one, sum = 0, ret = 0;

	mutex_lock(&bat->lock);
	for (i = 0; i < BATSNS_SAMPLES; i++) {
		ret = mt6351_battery_read_once(bat, &one);
		if (ret)
			break;
		sum += one;
	}
	mutex_unlock(&bat->lock);

	if (ret)
		return ret;

	*uv = sum / BATSNS_SAMPLES;

	return 0;
}

static int mt6351_battery_get_property(struct power_supply *psy,
				       enum power_supply_property psp,
				       union power_supply_propval *val)
{
	struct mt6351_battery *bat = power_supply_get_drvdata(psy);
	int uv, ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		/* The charger knows; without one there is nothing to say */
		ret = power_supply_get_property_from_supplier(psy, psp, val);
		if (ret)
			val->intval = POWER_SUPPLY_STATUS_UNKNOWN;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		return mt6351_battery_voltage(bat, &val->intval);
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = mt6351_battery_voltage(bat, &uv);
		if (ret)
			return ret;
		val->intval = power_supply_batinfo_ocv2cap(bat->info, uv, 25);
		if (val->intval < 0)
			return val->intval;
		return 0;
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property mt6351_battery_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
};

static const struct power_supply_desc mt6351_battery_desc = {
	.name = "mt6351-battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = mt6351_battery_props,
	.num_properties = ARRAY_SIZE(mt6351_battery_props),
	.get_property = mt6351_battery_get_property,
};

static void mt6351_battery_work(struct work_struct *work)
{
	struct mt6351_battery *bat =
		container_of(work, struct mt6351_battery, work.work);

	power_supply_changed(bat->psy);
	schedule_delayed_work(&bat->work, MT6351_BATTERY_POLL);
}

static int mt6351_battery_hw_init(struct mt6351_battery *bat)
{
	int ret;

	/* Clocks on and the converter out of reset, as the vendor kernel does */
	ret = regmap_set_bits(bat->regmap, MT6351_AUXADC_CON0, AUXADC_CK_AON);
	if (ret)
		return ret;
	ret = regmap_write(bat->regmap, MT6351_TOP_CKPDN_CON0_CLR,
			   RG_AUXADC_SMPS_CK_PDN);
	if (ret)
		return ret;
	ret = regmap_write(bat->regmap, MT6351_TOP_CKPDN_CON1_CLR,
			   RG_AUXADC_CK_PDN);
	if (ret)
		return ret;
	ret = regmap_write(bat->regmap, MT6351_TOP_CKHWEN_CON0_CLR,
			   RG_AUXADC_SMPS_CK_PDN_HWEN);
	if (ret)
		return ret;

	return regmap_set_bits(bat->regmap, MT6351_STRUP_CON14,
			       STRUP_AUXADC_RSTB_SW | STRUP_AUXADC_START_SEL |
			       STRUP_AUXADC_RSTB_SEL);
}

static int mt6351_battery_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct power_supply_config cfg = {};
	struct device *dev = &pdev->dev;
	struct mt6351_battery *bat;
	int ret, uv;

	bat = devm_kzalloc(dev, sizeof(*bat), GFP_KERNEL);
	if (!bat)
		return -ENOMEM;

	bat->dev = dev;
	bat->regmap = chip->regmap;
	ret = devm_mutex_init(dev, &bat->lock);
	if (ret)
		return ret;

	ret = mt6351_battery_hw_init(bat);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the AUXADC\n");

	ret = mt6351_battery_voltage(bat, &uv);
	if (ret)
		return dev_err_probe(dev, ret, "no reading from the AUXADC\n");

	cfg.drv_data = bat;
	cfg.fwnode = dev_fwnode(dev);
	bat->psy = devm_power_supply_register(dev, &mt6351_battery_desc, &cfg);
	if (IS_ERR(bat->psy))
		return dev_err_probe(dev, PTR_ERR(bat->psy),
				     "cannot register the battery\n");

	ret = power_supply_get_battery_info(bat->psy, &bat->info);
	if (ret)
		return dev_err_probe(dev, ret, "no battery description\n");
	if (!bat->info->ocv_table[0])
		return dev_err_probe(dev, -EINVAL, "no OCV table\n");

	ret = devm_delayed_work_autocancel(dev, &bat->work, mt6351_battery_work);
	if (ret)
		return ret;
	schedule_delayed_work(&bat->work, MT6351_BATTERY_POLL);

	dev_info(dev, "battery at %d mV\n", uv / 1000);

	return 0;
}

static const struct of_device_id mt6351_battery_of_match[] = {
	{ .compatible = "mediatek,mt6351-battery" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6351_battery_of_match);

static struct platform_driver mt6351_battery_driver = {
	.driver = {
		.name = "mt6351-battery",
		.of_match_table = mt6351_battery_of_match,
	},
	.probe = mt6351_battery_probe,
};
module_platform_driver(mt6351_battery_driver);

MODULE_DESCRIPTION("MediaTek MT6351 battery voltage monitor");
MODULE_LICENSE("GPL");
