// SPDX-License-Identifier: GPL-2.0-only
/*
 * Battery current from the fuel-gauge ADC of the MediaTek MT6351 PMIC.
 *
 * The FGADC measures the voltage over a shunt in the battery path and
 * integrates it (CAR, with a time counter next to it). The bootloader starts
 * it; this driver only latches and reads, it never resets the counters.
 *
 * curr1_input is the instantaneous battery current, positive while charging.
 * The charge and time counters are exported as well, so that an average over
 * any interval can be computed from two readings.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/hwmon.h>
#include <linux/hwmon-sysfs.h>
#include <linux/math64.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>

#define MT6351_TOP_CKPDN_CON2_CLR	0x024a
#define RG_FGADC_CK_PDN			(BIT(2) | BIT(3))

#define MT6351_FGADC_CON0		0x0ca4
#define FG_ON				BIT(0)
#define FG_SW_READ_PRE			BIT(9)
#define FG_LATCHDATA_ST			BIT(10)
#define FG_SW_CLEAR			BIT(11)
#define FG_CON0_CTRL			GENMASK(15, 8)
#define MT6351_FGADC_CAR_H		0x0ca6	/* CAR[34:19] */
#define MT6351_FGADC_CAR_M		0x0ca8	/* CAR[18:3] */
#define MT6351_FGADC_CAR_L		0x0caa	/* CAR[2:0] */
#define MT6351_FGADC_NTER_H		0x0cac	/* NTER[32:17] */
#define MT6351_FGADC_NTER_M		0x0cae	/* NTER[16:1] */
#define MT6351_FGADC_NTER_L		0x0cb0	/* NTER[0] */
#define MT6351_FGADC_CURRENT		0x0cba
#define MT6351_FGADC_CON15		0x0cc2
#define FG_OSR				GENMASK(3, 0)

/* 3.16244 uV per LSB over the shunt, at the oversampling ratio of 8 */
#define FG_LSB_PV			3162440
#define FG_OSR_REQUIRED			8
/* The counters advance 16 times a second */
#define FG_TICKS_PER_SEC		16

struct mt6351_fgadc {
	struct device *dev;
	struct regmap *regmap;
	struct mutex lock;	/* one latch handshake at a time */
	u32 shunt_uohm;
	u32 gain_percent;
};

struct mt6351_fgadc_sample {
	s16 current_raw;
	s64 car;
	u64 nter;
};

static int mt6351_fgadc_latch(struct mt6351_fgadc *fg,
			      struct mt6351_fgadc_sample *s)
{
	unsigned int val, h, m, l;
	int ret, ret2;

	mutex_lock(&fg->lock);

	ret = regmap_update_bits(fg->regmap, MT6351_FGADC_CON0, FG_CON0_CTRL,
				 FG_SW_READ_PRE);
	if (ret)
		goto unlock;
	ret = regmap_read_poll_timeout(fg->regmap, MT6351_FGADC_CON0, val,
				       val & FG_LATCHDATA_ST, 100, 50000);
	if (ret)
		goto release;

	ret = regmap_read(fg->regmap, MT6351_FGADC_CURRENT, &val);
	if (ret)
		goto release;
	s->current_raw = (s16)val;

	ret = regmap_read(fg->regmap, MT6351_FGADC_CAR_H, &h);
	if (!ret)
		ret = regmap_read(fg->regmap, MT6351_FGADC_CAR_M, &m);
	if (!ret)
		ret = regmap_read(fg->regmap, MT6351_FGADC_CAR_L, &l);
	if (ret)
		goto release;
	s->car = sign_extend64(((u64)h << 19) | ((u64)m << 3) | (l & 0x7), 34);

	ret = regmap_read(fg->regmap, MT6351_FGADC_NTER_H, &h);
	if (!ret)
		ret = regmap_read(fg->regmap, MT6351_FGADC_NTER_M, &m);
	if (!ret)
		ret = regmap_read(fg->regmap, MT6351_FGADC_NTER_L, &l);
	if (ret)
		goto release;
	s->nter = ((u64)h << 17) | ((u64)m << 1) | (l & 0x1);

release:
	/* Always finish the handshake, the control bits are shared state */
	ret2 = regmap_update_bits(fg->regmap, MT6351_FGADC_CON0, FG_CON0_CTRL,
				  FG_SW_CLEAR);
	if (!ret2)
		ret2 = regmap_read_poll_timeout(fg->regmap, MT6351_FGADC_CON0,
						val, !(val & FG_LATCHDATA_ST),
						100, 50000);
	regmap_update_bits(fg->regmap, MT6351_FGADC_CON0, FG_CON0_CTRL, 0);
	if (!ret)
		ret = ret2;
unlock:
	mutex_unlock(&fg->lock);

	return ret;
}

/* Raw current LSBs to microamps */
static s64 mt6351_fgadc_raw_to_ua(struct mt6351_fgadc *fg, s64 raw)
{
	/* pV / uOhm = uA; then the board's gain correction in percent */
	return div_s64(raw * FG_LSB_PV * fg->gain_percent,
		       (s64)fg->shunt_uohm * 100);
}

static umode_t mt6351_fgadc_is_visible(const void *data,
				       enum hwmon_sensor_types type,
				       u32 attr, int channel)
{
	return 0444;
}

static int mt6351_fgadc_read(struct device *dev, enum hwmon_sensor_types type,
			     u32 attr, int channel, long *val)
{
	struct mt6351_fgadc *fg = dev_get_drvdata(dev);
	struct mt6351_fgadc_sample s;
	int ret;

	if (type != hwmon_curr || attr != hwmon_curr_input)
		return -EOPNOTSUPP;

	ret = mt6351_fgadc_latch(fg, &s);
	if (ret)
		return ret;

	*val = div_s64(mt6351_fgadc_raw_to_ua(fg, s.current_raw), 1000);

	return 0;
}

static const struct hwmon_channel_info * const mt6351_fgadc_info[] = {
	HWMON_CHANNEL_INFO(curr, HWMON_C_INPUT),
	NULL
};

static const struct hwmon_ops mt6351_fgadc_hwmon_ops = {
	.is_visible = mt6351_fgadc_is_visible,
	.read = mt6351_fgadc_read,
};

static const struct hwmon_chip_info mt6351_fgadc_chip_info = {
	.ops = &mt6351_fgadc_hwmon_ops,
	.info = mt6351_fgadc_info,
};

/*
 * "microamps microamp-hours milliseconds" from one latch: the current now,
 * and the charge and time counted since the gauge was last reset (by the
 * bootloader). (charge2 - charge1) / (time2 - time1) is the average current.
 */
static ssize_t snapshot_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct mt6351_fgadc *fg = dev_get_drvdata(dev);
	struct mt6351_fgadc_sample s;
	s64 ua, uah;
	int ret;

	ret = mt6351_fgadc_latch(fg, &s);
	if (ret)
		return ret;

	ua = mt6351_fgadc_raw_to_ua(fg, s.current_raw);
	/* One CAR LSB is one current LSB for a sixteenth of a second */
	uah = div_s64(mt6351_fgadc_raw_to_ua(fg, s.car),
		      FG_TICKS_PER_SEC * 3600);

	return sysfs_emit(buf, "%lld %lld %llu\n", ua, uah,
			  div_u64(s.nter * 1000, FG_TICKS_PER_SEC));
}
static DEVICE_ATTR_RO(snapshot);

static struct attribute *mt6351_fgadc_attrs[] = {
	&dev_attr_snapshot.attr,
	NULL
};
ATTRIBUTE_GROUPS(mt6351_fgadc);

static int mt6351_fgadc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6351_fgadc *fg;
	struct device *hwmon;
	unsigned int val;
	int ret;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;

	fg->dev = dev;
	/* A cell of the PMIC MFD; the regmap is the PMIC wrapper's */
	fg->regmap = dev_get_regmap(dev->parent, NULL);
	if (!fg->regmap && dev->parent->parent)
		fg->regmap = dev_get_regmap(dev->parent->parent, NULL);
	if (!fg->regmap)
		return -ENODEV;

	ret = devm_mutex_init(dev, &fg->lock);
	if (ret)
		return ret;

	fg->shunt_uohm = 10000;
	device_property_read_u32(dev, "shunt-resistor-micro-ohms",
				 &fg->shunt_uohm);
	fg->gain_percent = 100;
	device_property_read_u32(dev, "mediatek,gain-percent",
				 &fg->gain_percent);
	if (!fg->shunt_uohm)
		return dev_err_probe(dev, -EINVAL, "shunt of 0 ohms\n");

	ret = regmap_read(fg->regmap, MT6351_FGADC_CON0, &val);
	if (ret)
		return ret;
	if (!(val & FG_ON))
		return dev_err_probe(dev, -ENODEV,
				     "the gauge is not running (CON0 %#x)\n", val);
	ret = regmap_read(fg->regmap, MT6351_FGADC_CON15, &val);
	if (ret)
		return ret;
	if (FIELD_GET(FG_OSR, val) != FG_OSR_REQUIRED)
		return dev_err_probe(dev, -EINVAL,
				     "unexpected oversampling ratio %lu\n",
				     FIELD_GET(FG_OSR, val));

	/* Harmless if the clocks already run */
	ret = regmap_write(fg->regmap, MT6351_TOP_CKPDN_CON2_CLR,
			   RG_FGADC_CK_PDN);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, fg);
	hwmon = devm_hwmon_device_register_with_info(dev, "mt6351_fgadc", fg,
						     &mt6351_fgadc_chip_info,
						     mt6351_fgadc_groups);

	return PTR_ERR_OR_ZERO(hwmon);
}

static const struct of_device_id mt6351_fgadc_of_match[] = {
	{ .compatible = "mediatek,mt6351-fgadc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6351_fgadc_of_match);

static struct platform_driver mt6351_fgadc_driver = {
	.driver = {
		.name = "mt6351-fgadc",
		.of_match_table = mt6351_fgadc_of_match,
	},
	.probe = mt6351_fgadc_probe,
};
module_platform_driver(mt6351_fgadc_driver);

MODULE_DESCRIPTION("MediaTek MT6351 fuel-gauge ADC current monitor");
MODULE_LICENSE("GPL");
