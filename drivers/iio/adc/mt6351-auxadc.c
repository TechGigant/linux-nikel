// SPDX-License-Identifier: GPL-2.0-only
/*
 * AUXADC of the MediaTek MT6351 PMIC: the channels a board needs without the
 * vendor's battery software, read on request.
 *
 *   index 0  BATSNS  battery voltage, 15 bits over 3 x 1.8 V
 *   index 1  BATON   battery thermistor pin, 12 bits over 2 x 1.8 V
 *   index 2  channel 4, the chip's temperature sensor, 12 bits over 1.8 V
 *
 * All are reported processed, in millivolts.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/iio/iio.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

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
#define MT6351_AUXADC_ADC3		0x0e06	/* channel 3 */
#define MT6351_AUXADC_ADC4		0x0e08	/* channel 4 */
#define MT6351_AUXADC_ADC23		0x0e2e	/* channel 0, requested by the AP */
#define AUXADC_ADC_RDY			BIT(15)
#define MT6351_AUXADC_RQST0_SET		0x0e98
#define MT6351_AUXADC_CON0		0x0ea2
#define AUXADC_CK_AON			BIT(15)

struct mt6351_auxadc_chan {
	u8 rqst_bit;
	u16 reg;
	u8 bits;
	u16 full_scale_mv;
};

static const struct mt6351_auxadc_chan mt6351_auxadc_chans[] = {
	{ 0, MT6351_AUXADC_ADC23, 15, 5400 },
	{ 3, MT6351_AUXADC_ADC3, 12, 3600 },
	{ 4, MT6351_AUXADC_ADC4, 12, 1800 },
};

struct mt6351_auxadc {
	struct regmap *regmap;
	struct mutex lock;	/* one conversion at a time */
};

static int mt6351_auxadc_read_raw(struct iio_dev *indio_dev,
				  struct iio_chan_spec const *chan,
				  int *val, int *val2, long mask)
{
	struct mt6351_auxadc *adc = iio_priv(indio_dev);
	const struct mt6351_auxadc_chan *c = &mt6351_auxadc_chans[chan->address];
	unsigned int raw;
	int ret;

	if (mask != IIO_CHAN_INFO_PROCESSED)
		return -EINVAL;

	mutex_lock(&adc->lock);
	ret = regmap_write(adc->regmap, MT6351_AUXADC_RQST0_SET,
			   BIT(c->rqst_bit));
	if (!ret) {
		usleep_range(100, 200);
		ret = regmap_read_poll_timeout(adc->regmap, c->reg, raw,
					       raw & AUXADC_ADC_RDY, 200, 50000);
	}
	mutex_unlock(&adc->lock);
	if (ret)
		return ret;

	*val = ((raw & GENMASK(c->bits - 1, 0)) * c->full_scale_mv) >> c->bits;

	return IIO_VAL_INT;
}

static const struct iio_info mt6351_auxadc_info = {
	.read_raw = mt6351_auxadc_read_raw,
};

#define MT6351_AUXADC_CHAN(_idx, _num, _name)			\
{								\
	.type = IIO_VOLTAGE,					\
	.indexed = 1,						\
	.channel = (_num),					\
	.address = (_idx),					\
	.datasheet_name = (_name),				\
	.info_mask_separate = BIT(IIO_CHAN_INFO_PROCESSED),	\
}

static const struct iio_chan_spec mt6351_auxadc_iio_chans[] = {
	MT6351_AUXADC_CHAN(0, 0, "BATSNS"),
	MT6351_AUXADC_CHAN(1, 3, "BATON"),
	MT6351_AUXADC_CHAN(2, 4, "CHIP_TEMP"),
};

static int mt6351_auxadc_hw_init(struct regmap *map)
{
	int ret;

	/* Clocks on and the converter out of reset, as the vendor kernel does */
	ret = regmap_set_bits(map, MT6351_AUXADC_CON0, AUXADC_CK_AON);
	if (ret)
		return ret;
	ret = regmap_write(map, MT6351_TOP_CKPDN_CON0_CLR, RG_AUXADC_SMPS_CK_PDN);
	if (ret)
		return ret;
	ret = regmap_write(map, MT6351_TOP_CKPDN_CON1_CLR, RG_AUXADC_CK_PDN);
	if (ret)
		return ret;
	ret = regmap_write(map, MT6351_TOP_CKHWEN_CON0_CLR,
			   RG_AUXADC_SMPS_CK_PDN_HWEN);
	if (ret)
		return ret;

	return regmap_set_bits(map, MT6351_STRUP_CON14,
			       STRUP_AUXADC_RSTB_SW | STRUP_AUXADC_START_SEL |
			       STRUP_AUXADC_RSTB_SEL);
}

static int mt6351_auxadc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6351_auxadc *adc;
	struct iio_dev *indio_dev;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*adc));
	if (!indio_dev)
		return -ENOMEM;

	adc = iio_priv(indio_dev);
	/* A cell of the PMIC MFD; the regmap is the PMIC wrapper's */
	adc->regmap = dev_get_regmap(dev->parent, NULL);
	if (!adc->regmap && dev->parent->parent)
		adc->regmap = dev_get_regmap(dev->parent->parent, NULL);
	if (!adc->regmap)
		return -ENODEV;

	ret = devm_mutex_init(dev, &adc->lock);
	if (ret)
		return ret;

	ret = mt6351_auxadc_hw_init(adc->regmap);
	if (ret)
		return ret;

	indio_dev->name = "mt6351-auxadc";
	indio_dev->info = &mt6351_auxadc_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = mt6351_auxadc_iio_chans;
	indio_dev->num_channels = ARRAY_SIZE(mt6351_auxadc_iio_chans);

	return devm_iio_device_register(dev, indio_dev);
}

static const struct of_device_id mt6351_auxadc_of_match[] = {
	{ .compatible = "mediatek,mt6351-auxadc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6351_auxadc_of_match);

static struct platform_driver mt6351_auxadc_driver = {
	.driver = {
		.name = "mt6351-auxadc",
		.of_match_table = mt6351_auxadc_of_match,
	},
	.probe = mt6351_auxadc_probe,
};
module_platform_driver(mt6351_auxadc_driver);

MODULE_DESCRIPTION("MediaTek MT6351 PMIC AUXADC");
MODULE_LICENSE("GPL");
