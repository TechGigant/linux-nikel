// SPDX-License-Identifier: GPL-2.0
/*
 * USB charger type detection with the MediaTek MT6351 PMIC.
 *
 * The PMIC has the current sources, the voltage source and the comparator
 * for the USB Battery Charging primary and secondary detection on D+/D-.
 * The USB PHY has to hand it the data lines for the time of the detection,
 * which a host sees as a short disconnect. The result is offered as a USB
 * power supply whose CURRENT_MAX a charger IC driver can follow.
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/interrupt.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/phy/phy-mtk-tphy.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>

#define MT6351_CHR_CON0			0x0f78
#define CHR_CON0_CHRDET			BIT(5)

#define MT6351_CHR_CON20		0x0fa0
#define BC11_BB_CTRL			BIT(0)
#define BC11_RST			BIT(1)
#define BC11_VSRC_EN			GENMASK(3, 2)
#define BC11_CMP_OUT			BIT(7)

#define MT6351_CHR_CON21		0x0fa2
#define BC11_VREF_VTH			GENMASK(1, 0)
#define BC11_CMP_EN			GENMASK(3, 2)
#define BC11_IPD_EN			GENMASK(5, 4)
#define BC11_IPU_EN			GENMASK(7, 6)
#define BC11_BIAS_EN			BIT(8)
#define BC11_SOURCES			(BC11_VREF_VTH | BC11_CMP_EN | BC11_IPD_EN | BC11_IPU_EN)

/* Selector values: 1 = D+, 2 = D- */
#define BC11_DP				1
#define BC11_DM				2

#define BC11_SETTLE_MS			80
#define CHRDET_DEBOUNCE_MS		100

struct mt6351_chgtype {
	struct device *dev;
	struct regmap *regmap;
	struct phy *phy;
	struct fwnode_handle *usb;
	struct power_supply *psy;
	struct delayed_work work;
	struct mutex lock;	/* state below */
	bool online;
	enum power_supply_usb_type type;
	u32 current_ua[3];	/* SDP, CDP, DCP */
	u32 other_ua;
	int current_max;
};

static int mt6351_chgtype_step(struct mt6351_chgtype *ct, unsigned int vsrc, unsigned int ipu,
			       unsigned int ipd, unsigned int vref, unsigned int cmp)
{
	unsigned int val = 0;

	regmap_update_bits(ct->regmap, MT6351_CHR_CON20, BC11_VSRC_EN,
			   FIELD_PREP(BC11_VSRC_EN, vsrc));
	regmap_update_bits(ct->regmap, MT6351_CHR_CON21, BC11_SOURCES,
			   FIELD_PREP(BC11_IPU_EN, ipu) | FIELD_PREP(BC11_IPD_EN, ipd) |
			   FIELD_PREP(BC11_VREF_VTH, vref) | FIELD_PREP(BC11_CMP_EN, cmp));
	msleep(BC11_SETTLE_MS);
	regmap_read(ct->regmap, MT6351_CHR_CON20, &val);
	regmap_update_bits(ct->regmap, MT6351_CHR_CON20, BC11_VSRC_EN, 0);
	regmap_update_bits(ct->regmap, MT6351_CHR_CON21, BC11_SOURCES, 0);

	return !!(val & BC11_CMP_OUT);
}

static void mt6351_chgtype_detect(struct mt6351_chgtype *ct)
{
	phy_set_mode_ext(ct->phy, PHY_MODE_USB_DEVICE, MTK_TPHY_SUBMODE_CHG_DET_START);
	regmap_update_bits(ct->regmap, MT6351_CHR_CON21, BC11_BIAS_EN | BC11_SOURCES, BC11_BIAS_EN);
	regmap_update_bits(ct->regmap, MT6351_CHR_CON20, BC11_VSRC_EN | BC11_RST | BC11_BB_CTRL,
			   BC11_RST | BC11_BB_CTRL);
	msleep(50);

	/* Data contact: D+ stays high against the pull-down when nothing is behind it */
	if (mt6351_chgtype_step(ct, 0, BC11_DM, BC11_DP, 1, BC11_DM)) {
		/* Not a BC port: dividers on the data lines, or the lines left open */
		ct->type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		ct->current_max = ct->other_ua;
	} else if (!mt6351_chgtype_step(ct, BC11_DM, 0, BC11_DP, 0, BC11_DP)) {
		/* Primary detection: nobody answers the voltage on the other line */
		ct->type = POWER_SUPPLY_USB_TYPE_SDP;
		ct->current_max = ct->current_ua[0];
	} else if (!mt6351_chgtype_step(ct, 0, BC11_DM, 0, 1, BC11_DP)) {
		/* Secondary detection: the data lines are not shorted */
		ct->type = POWER_SUPPLY_USB_TYPE_CDP;
		ct->current_max = ct->current_ua[1];
	} else {
		ct->type = POWER_SUPPLY_USB_TYPE_DCP;
		ct->current_max = ct->current_ua[2];
	}

	regmap_update_bits(ct->regmap, MT6351_CHR_CON21, BC11_BIAS_EN | BC11_SOURCES, 0);
	phy_set_mode_ext(ct->phy, PHY_MODE_USB_DEVICE, MTK_TPHY_SUBMODE_CHG_DET_END);
}

/* As a host the voltage on the socket is our own */
static bool mt6351_chgtype_is_host(struct mt6351_chgtype *ct)
{
	struct usb_role_switch *sw;
	bool host;

	if (!ct->usb)
		return false;
	sw = usb_role_switch_find_by_fwnode(ct->usb);
	if (IS_ERR_OR_NULL(sw))
		return false;
	host = usb_role_switch_get_role(sw) == USB_ROLE_HOST;
	usb_role_switch_put(sw);

	return host;
}

static void mt6351_chgtype_work(struct work_struct *work)
{
	struct mt6351_chgtype *ct = container_of(work, struct mt6351_chgtype, work.work);
	unsigned int val;
	bool online;

	if (regmap_read(ct->regmap, MT6351_CHR_CON0, &val))
		return;
	online = (val & CHR_CON0_CHRDET) && !mt6351_chgtype_is_host(ct);

	mutex_lock(&ct->lock);
	if (online == ct->online) {
		mutex_unlock(&ct->lock);
		return;
	}
	if (online) {
		mt6351_chgtype_detect(ct);
	} else {
		ct->type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		ct->current_max = ct->current_ua[0];
	}
	ct->online = online;
	mutex_unlock(&ct->lock);

	dev_info(ct->dev, "%s, type %d, %d mA\n", online ? "plugged" : "unplugged", ct->type,
		 ct->current_max / 1000);
	power_supply_changed(ct->psy);
}

static irqreturn_t mt6351_chgtype_irq(int irq, void *data)
{
	struct mt6351_chgtype *ct = data;

	mod_delayed_work(system_long_wq, &ct->work, msecs_to_jiffies(CHRDET_DEBOUNCE_MS));

	return IRQ_HANDLED;
}

static int mt6351_chgtype_get_property(struct power_supply *psy, enum power_supply_property psp,
				       union power_supply_propval *val)
{
	struct mt6351_chgtype *ct = power_supply_get_drvdata(psy);

	mutex_lock(&ct->lock);
	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = ct->online;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = ct->type;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = ct->current_max;
		break;
	default:
		mutex_unlock(&ct->lock);
		return -EINVAL;
	}
	mutex_unlock(&ct->lock);

	return 0;
}

static const enum power_supply_property mt6351_chgtype_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
};

static const struct power_supply_desc mt6351_chgtype_desc = {
	.name = "mt6351-usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) | BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) | BIT(POWER_SUPPLY_USB_TYPE_DCP),
	.properties = mt6351_chgtype_properties,
	.num_properties = ARRAY_SIZE(mt6351_chgtype_properties),
	.get_property = mt6351_chgtype_get_property,
};

static int mt6351_chgtype_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct power_supply_config cfg = {};
	struct device *dev = &pdev->dev;
	struct mt6351_chgtype *ct;
	int irq, ret;

	ct = devm_kzalloc(dev, sizeof(*ct), GFP_KERNEL);
	if (!ct)
		return -ENOMEM;
	ct->dev = dev;
	ct->regmap = chip->regmap;

	ret = devm_mutex_init(dev, &ct->lock);
	if (ret)
		return ret;

	ct->phy = devm_phy_get(dev, "usb2");
	if (IS_ERR(ct->phy))
		return dev_err_probe(dev, PTR_ERR(ct->phy), "no USB PHY\n");

	ct->usb = fwnode_find_reference(dev_fwnode(dev), "mediatek,usb", 0);
	if (IS_ERR(ct->usb))
		ct->usb = NULL;

	ct->current_ua[0] = 500000;
	ct->current_ua[1] = 1500000;
	ct->current_ua[2] = 1500000;
	device_property_read_u32_array(dev, "mediatek,port-current-microamp", ct->current_ua,
				       ARRAY_SIZE(ct->current_ua));
	ct->other_ua = 500000;
	device_property_read_u32(dev, "mediatek,other-current-microamp", &ct->other_ua);
	ct->current_max = ct->current_ua[0];

	cfg.drv_data = ct;
	cfg.fwnode = dev_fwnode(dev);
	ct->psy = devm_power_supply_register(dev, &mt6351_chgtype_desc, &cfg);
	if (IS_ERR(ct->psy))
		return PTR_ERR(ct->psy);

	ret = devm_delayed_work_autocancel(dev, &ct->work, mt6351_chgtype_work);
	if (ret)
		return ret;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	ret = devm_request_threaded_irq(dev, irq, NULL, mt6351_chgtype_irq, IRQF_ONESHOT,
					"mt6351-chrdet", ct);
	if (ret)
		return dev_err_probe(dev, ret, "cannot get the interrupt\n");

	/* A cable that is already in */
	schedule_delayed_work(&ct->work, 0);

	return 0;
}

static const struct of_device_id mt6351_chgtype_of_match[] = {
	{ .compatible = "mediatek,mt6351-charger-type" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6351_chgtype_of_match);

static struct platform_driver mt6351_chgtype_driver = {
	.probe = mt6351_chgtype_probe,
	.driver = {
		.name = "mt6351-charger-type",
		.of_match_table = mt6351_chgtype_of_match,
	},
};
module_platform_driver(mt6351_chgtype_driver);

MODULE_DESCRIPTION("MediaTek MT6351 USB charger type detection");
MODULE_LICENSE("GPL");
