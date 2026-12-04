// SPDX-License-Identifier: GPL-2.0
/*
 * Current sinks of the MediaTek MT6351 PMIC (ISINK0, 1, 4 and 5) as LEDs.
 *
 * Each sink has a current step of 4 mA and a PWM dimmer with 32 duty steps,
 * whose period is programmable in milliseconds: a long period is a blink.
 */

#include <linux/bitfield.h>
#include <linux/leds.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>

#define MT6351_TOP_CKPDN_CON0_CLR	0x023e
#define MT6351_TOP_CKPDN_CON5_CLR	0x025c
#define MT6351_TOP_CKSEL_CON0		0x025e
#define MT6351_TOP_CKSEL_CON1		0x0264
#define MT6351_DRV_32K_CK_PDN		BIT(3)

/* Per sink: CON0 = dimmer period, CON1 = duty and current step */
#define ISINK_CON0			0x0
#define ISINK_CON1			0x2
#define ISINK_DIM_DUTY			GENMASK(11, 7)
#define ISINK_CH_STEP			GENMASK(14, 12)

#define MT6351_ISINK_EN_CTRL		0x0836
#define MT6351_ISINK_MODE_CTRL		0x0838

#define ISINK_STEP_UA			4000
#define ISINK_MAX_STEP			5
#define ISINK_DUTY_STEPS		32
#define ISINK_PERIOD_ON_MS		1	/* 1 kHz for steady light */
#define ISINK_PERIOD_MAX_MS		65536

struct mt6351_isink {
	u8 channel;
	u16 base;
	u8 en_bit;
	u8 mode_shift;
	u16 pdn_clr, pdn_bit;
	u16 cksel, cksel_bit;
};

static const struct mt6351_isink mt6351_isinks[] = {
	{ 0, 0x0810, 0, 14, MT6351_TOP_CKPDN_CON0_CLR, BIT(4),
	  MT6351_TOP_CKSEL_CON0, BIT(2) },
	{ 1, 0x0818, 1, 12, MT6351_TOP_CKPDN_CON0_CLR, BIT(5),
	  MT6351_TOP_CKSEL_CON0, BIT(3) },
	{ 4, 0x0820, 2, 10, MT6351_TOP_CKPDN_CON5_CLR, BIT(9),
	  MT6351_TOP_CKSEL_CON1, BIT(5) },
	{ 5, 0x0828, 3, 8, MT6351_TOP_CKPDN_CON5_CLR, BIT(10),
	  MT6351_TOP_CKSEL_CON1, BIT(6) },
};

struct mt6351_leds;

struct mt6351_led {
	struct led_classdev cdev;
	struct mt6351_leds *leds;
	const struct mt6351_isink *sink;
	u8 step;
	bool on;
	/* Blink in progress: brightness changes must keep the period */
	u32 period_ms, on_ms;
};

struct mt6351_leds {
	struct regmap *regmap;
	struct mutex lock;	/* register sequences */
	struct mt6351_led led[ARRAY_SIZE(mt6351_isinks)];
};

static int mt6351_led_program(struct mt6351_led *led, unsigned int brightness)
{
	const struct mt6351_isink *sink = led->sink;
	struct mt6351_leds *leds = led->leds;
	struct regmap *map = leds->regmap;
	unsigned int period = ISINK_PERIOD_ON_MS, duty = brightness;
	int ret;

	if (!brightness) {
		if (!led->on)
			return 0;
		ret = regmap_clear_bits(map, MT6351_ISINK_EN_CTRL, BIT(sink->en_bit));
		if (ret)
			return ret;
		/*
		 * The clocks stay on, as the PMIC has them after reset: a sink
		 * whose clock stops right after the disable keeps sinking.
		 */
		led->on = false;
		return 0;
	}

	if (led->period_ms) {
		period = led->period_ms;
		duty = DIV_ROUND_CLOSEST(led->on_ms * ISINK_DUTY_STEPS, period);
		duty = clamp(duty, 1U, ISINK_DUTY_STEPS - 1);
	}

	if (!led->on) {
		regmap_write(map, MT6351_TOP_CKPDN_CON0_CLR, MT6351_DRV_32K_CK_PDN);
		regmap_write(map, sink->pdn_clr, sink->pdn_bit);
		regmap_clear_bits(map, sink->cksel, sink->cksel_bit);
		/* PWM mode, not the breathing or register modes */
		regmap_clear_bits(map, MT6351_ISINK_MODE_CTRL, 3 << sink->mode_shift);
	}

	ret = regmap_write(map, sink->base + ISINK_CON0, period - 1);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, sink->base + ISINK_CON1, ISINK_DIM_DUTY | ISINK_CH_STEP,
				 FIELD_PREP(ISINK_DIM_DUTY, duty - 1) |
				 FIELD_PREP(ISINK_CH_STEP, led->step));
	if (ret)
		return ret;

	if (!led->on) {
		ret = regmap_set_bits(map, MT6351_ISINK_EN_CTRL, BIT(sink->en_bit));
		if (ret)
			return ret;
		led->on = true;
	}
	return 0;
}

static int mt6351_led_set(struct led_classdev *cdev, enum led_brightness brightness)
{
	struct mt6351_led *led = container_of(cdev, struct mt6351_led, cdev);
	int ret;

	mutex_lock(&led->leds->lock);
	/* The LED core stops a hardware blink by setting a brightness */
	led->period_ms = 0;
	ret = mt6351_led_program(led, brightness);
	mutex_unlock(&led->leds->lock);
	return ret;
}

static int mt6351_led_blink(struct led_classdev *cdev, unsigned long *delay_on,
			    unsigned long *delay_off)
{
	struct mt6351_led *led = container_of(cdev, struct mt6351_led, cdev);
	unsigned long period;
	int ret;

	if (!*delay_on && !*delay_off) {
		*delay_on = 500;
		*delay_off = 500;
	}
	period = *delay_on + *delay_off;
	/* Only 31 duty steps: leave very uneven patterns to the software timer */
	if (period > ISINK_PERIOD_MAX_MS || *delay_on * ISINK_DUTY_STEPS < period ||
	    *delay_off * ISINK_DUTY_STEPS < period)
		return -EINVAL;

	mutex_lock(&led->leds->lock);
	led->period_ms = period;
	led->on_ms = *delay_on;
	ret = mt6351_led_program(led, cdev->max_brightness);
	mutex_unlock(&led->leds->lock);
	return ret;
}

static int mt6351_leds_probe(struct platform_device *pdev)
{
	struct mt6397_chip *chip = dev_get_drvdata(pdev->dev.parent);
	struct device *dev = &pdev->dev;
	struct mt6351_leds *leds;
	int ret;

	leds = devm_kzalloc(dev, sizeof(*leds), GFP_KERNEL);
	if (!leds)
		return -ENOMEM;
	leds->regmap = chip->regmap;
	ret = devm_mutex_init(dev, &leds->lock);
	if (ret)
		return ret;

	device_for_each_child_node_scoped(dev, child) {
		struct led_init_data init = { .fwnode = child };
		struct mt6351_led *led = NULL;
		u32 reg, ua = 2 * ISINK_STEP_UA;
		int i;

		ret = fwnode_property_read_u32(child, "reg", &reg);
		if (ret)
			return ret;
		for (i = 0; i < ARRAY_SIZE(mt6351_isinks); i++)
			if (mt6351_isinks[i].channel == reg)
				led = &leds->led[i];
		if (!led || led->leds)
			return dev_err_probe(dev, -EINVAL, "bad or repeated sink %u\n", reg);

		fwnode_property_read_u32(child, "led-max-microamp", &ua);
		if (ua < ISINK_STEP_UA)
			return dev_err_probe(dev, -EINVAL, "sink %u: current too low\n", reg);

		led->leds = leds;
		led->sink = &mt6351_isinks[led - leds->led];
		led->step = min(ua / ISINK_STEP_UA - 1, ISINK_MAX_STEP);
		led->cdev.max_brightness = ISINK_DUTY_STEPS;
		led->cdev.brightness_set_blocking = mt6351_led_set;
		led->cdev.blink_set = mt6351_led_blink;

		/* The boot loader may have left a charging indication on */
		regmap_write(leds->regmap, led->sink->pdn_clr, led->sink->pdn_bit);
		regmap_clear_bits(leds->regmap, MT6351_ISINK_EN_CTRL, BIT(led->sink->en_bit));

		ret = devm_led_classdev_register_ext(dev, &led->cdev, &init);
		if (ret)
			return dev_err_probe(dev, ret, "sink %u: cannot register\n", reg);
	}
	return 0;
}

static const struct of_device_id mt6351_leds_of_match[] = {
	{ .compatible = "mediatek,mt6351-leds" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6351_leds_of_match);

static struct platform_driver mt6351_leds_driver = {
	.probe = mt6351_leds_probe,
	.driver = {
		.name = "mt6351-leds",
		.of_match_table = mt6351_leds_of_match,
	},
};
module_platform_driver(mt6351_leds_driver);

MODULE_DESCRIPTION("MediaTek MT6351 PMIC current sink LEDs");
MODULE_LICENSE("GPL");
