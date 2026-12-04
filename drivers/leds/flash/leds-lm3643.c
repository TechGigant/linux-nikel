// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: TI LM3643 dual-output flash LED driver (1.5 A per output), driven
 * over I2C only: the TORCH and STROBE pins are not used.
 *
 * Each output is a flash LED class device with a torch brightness and a
 * strobe. The two outputs share one mode (standby, torch or flash) in the
 * enable register: a strobe on either output puts the chip into flash mode for
 * whatever is enabled, and the chip falls back to standby by itself when the
 * flash time-out ends.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/led-class-flash.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/property.h>
#include <linux/regmap.h>

#define LM3643_REG_ENABLE		0x01
#define  LM3643_ENABLE_LED(n)		BIT(n)
#define  LM3643_ENABLE_MODE		GENMASK(3, 2)
#define  LM3643_MODE_STANDBY		0
#define  LM3643_MODE_TORCH		2
#define  LM3643_MODE_FLASH		3
#define LM3643_REG_FLASH(n)		(0x03 + (n))	/* 10.9 mA + 11.725 mA per step */
#define LM3643_REG_TORCH(n)		(0x05 + (n))	/* 0.977 mA + 1.4 mA per step */
#define  LM3643_CURRENT_CODE		GENMASK(6, 0)	/* bit 7 of LED1's: LED2 follows LED1 */
#define LM3643_REG_TIMING		0x08
#define  LM3643_TIMING_TIMEOUT		GENMASK(3, 0)
#define LM3643_REG_FLAGS1		0x0a
#define LM3643_REG_FLAGS2		0x0b
#define LM3643_REG_DEVICE_ID		0x0c

#define LM3643_FLASH_MIN_UA		10900
#define LM3643_FLASH_STEP_UA		11725
#define LM3643_TORCH_MIN_UA		977
#define LM3643_TORCH_STEP_UA		1400
#define LM3643_NUM_LEDS			2

struct lm3643;

struct lm3643_led {
	struct led_classdev_flash fled;
	struct lm3643 *chip;
	unsigned int index;
	unsigned int torch_code_max;
	bool present;
};

struct lm3643 {
	struct device *dev;
	struct regmap *regmap;
	struct gpio_desc *enable;
	struct mutex lock;		/* the shared enable register */
	struct lm3643_led leds[LM3643_NUM_LEDS];
	bool torch[LM3643_NUM_LEDS];
};

#define to_lm3643_led(_fled) container_of(_fled, struct lm3643_led, fled)

/* Time-out codes: 10 ms steps up to 100 ms, then 50 ms steps up to 400 ms */
static unsigned int lm3643_timeout_code(u32 us)
{
	u32 ms = us / 1000;

	if (ms <= 100)
		return max(ms, 10U) / 10 - 1;
	return min(9 + (ms - 100) / 50, 15U);
}

static int lm3643_torch_update(struct lm3643 *chip)
{
	unsigned int val = 0, i;

	for (i = 0; i < LM3643_NUM_LEDS; i++)
		if (chip->torch[i])
			val |= LM3643_ENABLE_LED(i);
	val |= FIELD_PREP(LM3643_ENABLE_MODE,
			  val ? LM3643_MODE_TORCH : LM3643_MODE_STANDBY);

	return regmap_write(chip->regmap, LM3643_REG_ENABLE, val);
}

static int lm3643_brightness_set(struct led_classdev *cdev,
				 enum led_brightness brightness)
{
	struct lm3643_led *led = to_lm3643_led(lcdev_to_flcdev(cdev));
	struct lm3643 *chip = led->chip;
	int ret = 0;

	mutex_lock(&chip->lock);
	if (brightness)
		ret = regmap_write(chip->regmap, LM3643_REG_TORCH(led->index),
				   brightness - 1);
	if (!ret) {
		chip->torch[led->index] = brightness;
		ret = lm3643_torch_update(chip);
	}
	mutex_unlock(&chip->lock);

	return ret;
}

static int lm3643_flash_brightness_set(struct led_classdev_flash *fled,
				       u32 brightness)
{
	struct lm3643_led *led = to_lm3643_led(fled);
	u32 code = (brightness - LM3643_FLASH_MIN_UA) / LM3643_FLASH_STEP_UA;

	return regmap_write(led->chip->regmap, LM3643_REG_FLASH(led->index),
			    code & LM3643_CURRENT_CODE);
}

static int lm3643_timeout_set(struct led_classdev_flash *fled, u32 timeout)
{
	struct lm3643_led *led = to_lm3643_led(fled);

	return regmap_update_bits(led->chip->regmap, LM3643_REG_TIMING,
				  LM3643_TIMING_TIMEOUT,
				  lm3643_timeout_code(timeout));
}

static int lm3643_strobe_set(struct led_classdev_flash *fled, bool state)
{
	struct lm3643_led *led = to_lm3643_led(fled);
	struct lm3643 *chip = led->chip;
	int ret;

	mutex_lock(&chip->lock);
	if (state) {
		/* The torch ends with the flash: the chip goes to standby after it */
		memset(chip->torch, 0, sizeof(chip->torch));
		ret = regmap_write(chip->regmap, LM3643_REG_ENABLE,
				   LM3643_ENABLE_LED(led->index) |
				   FIELD_PREP(LM3643_ENABLE_MODE,
					      LM3643_MODE_FLASH));
	} else {
		ret = lm3643_torch_update(chip);
	}
	mutex_unlock(&chip->lock);

	return ret;
}

static int lm3643_strobe_get(struct led_classdev_flash *fled, bool *state)
{
	struct lm3643_led *led = to_lm3643_led(fled);
	unsigned int val;
	int ret;

	ret = regmap_read(led->chip->regmap, LM3643_REG_ENABLE, &val);
	if (ret)
		return ret;
	*state = FIELD_GET(LM3643_ENABLE_MODE, val) == LM3643_MODE_FLASH &&
		 (val & LM3643_ENABLE_LED(led->index));

	return 0;
}

static int lm3643_fault_get(struct led_classdev_flash *fled, u32 *fault)
{
	struct lm3643_led *led = to_lm3643_led(fled);
	unsigned int f1, f2;
	int ret;

	/* Both registers clear on read */
	ret = regmap_read(led->chip->regmap, LM3643_REG_FLAGS1, &f1);
	if (!ret)
		ret = regmap_read(led->chip->regmap, LM3643_REG_FLAGS2, &f2);
	if (ret)
		return ret;

	*fault = 0;
	if (f1 & BIT(0))
		*fault |= LED_FAULT_TIMEOUT;
	if (f1 & BIT(1))
		*fault |= LED_FAULT_UNDER_VOLTAGE;
	if (f1 & BIT(2))
		*fault |= LED_FAULT_OVER_TEMPERATURE;
	if (f1 & (BIT(4) | BIT(5) | BIT(6)))
		*fault |= LED_FAULT_SHORT_CIRCUIT;
	if (f2 & BIT(1))
		*fault |= LED_FAULT_OVER_VOLTAGE;

	return 0;
}

static const struct led_flash_ops lm3643_flash_ops = {
	.flash_brightness_set = lm3643_flash_brightness_set,
	.strobe_set = lm3643_strobe_set,
	.strobe_get = lm3643_strobe_get,
	.timeout_set = lm3643_timeout_set,
	.fault_get = lm3643_fault_get,
};

static int lm3643_register_led(struct lm3643 *chip, struct fwnode_handle *node)
{
	struct led_init_data init_data = { .fwnode = node };
	struct led_classdev_flash *fled;
	struct lm3643_led *led;
	u32 reg, torch_ua = 50000, flash_ua = 500000, timeout_us = 200000;
	int ret;

	ret = fwnode_property_read_u32(node, "reg", &reg);
	if (ret || reg >= LM3643_NUM_LEDS || chip->leds[reg].present)
		return dev_err_probe(chip->dev, -EINVAL, "bad LED node\n");

	fwnode_property_read_u32(node, "led-max-microamp", &torch_ua);
	fwnode_property_read_u32(node, "flash-max-microamp", &flash_ua);
	fwnode_property_read_u32(node, "flash-max-timeout-us", &timeout_us);
	torch_ua = clamp(torch_ua, LM3643_TORCH_MIN_UA,
			 LM3643_TORCH_MIN_UA + 127 * LM3643_TORCH_STEP_UA);
	flash_ua = clamp(flash_ua, LM3643_FLASH_MIN_UA,
			 LM3643_FLASH_MIN_UA + 127 * LM3643_FLASH_STEP_UA);
	timeout_us = clamp(timeout_us, 10000U, 400000U);

	led = &chip->leds[reg];
	led->chip = chip;
	led->index = reg;
	led->present = true;
	fled = &led->fled;
	fled->ops = &lm3643_flash_ops;
	fled->led_cdev.brightness_set_blocking = lm3643_brightness_set;
	fled->led_cdev.max_brightness =
		(torch_ua - LM3643_TORCH_MIN_UA) / LM3643_TORCH_STEP_UA + 1;
	fled->led_cdev.flags |= LED_DEV_CAP_FLASH;
	fled->brightness.min = LM3643_FLASH_MIN_UA;
	fled->brightness.step = LM3643_FLASH_STEP_UA;
	fled->brightness.max = flash_ua -
		(flash_ua - LM3643_FLASH_MIN_UA) % LM3643_FLASH_STEP_UA;
	fled->brightness.val = fled->brightness.min;
	fled->timeout.min = 10000;
	fled->timeout.step = 10000;
	fled->timeout.max = timeout_us;
	fled->timeout.val = min(timeout_us, 100000U);

	ret = lm3643_flash_brightness_set(fled, fled->brightness.val);
	if (!ret)
		ret = lm3643_timeout_set(fled, fled->timeout.val);
	if (ret)
		return ret;

	return devm_led_classdev_flash_register_ext(chip->dev, fled, &init_data);
}

static void lm3643_power_off(void *data)
{
	struct lm3643 *chip = data;

	regmap_write(chip->regmap, LM3643_REG_ENABLE, 0);
	gpiod_set_value_cansleep(chip->enable, 0);
}

static const struct regmap_config lm3643_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x0d,
};

static int lm3643_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct lm3643 *chip;
	unsigned int id;
	int ret;

	chip = devm_kzalloc(dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = dev;
	ret = devm_mutex_init(dev, &chip->lock);
	if (ret)
		return ret;

	chip->regmap = devm_regmap_init_i2c(client, &lm3643_regmap_config);
	if (IS_ERR(chip->regmap))
		return PTR_ERR(chip->regmap);

	/* HWEN: the chip is off, and off the bus, while it is low */
	chip->enable = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(chip->enable))
		return dev_err_probe(dev, PTR_ERR(chip->enable), "no enable GPIO\n");
	usleep_range(1000, 2000);

	ret = devm_add_action_or_reset(dev, lm3643_power_off, chip);
	if (ret)
		return ret;

	ret = regmap_read(chip->regmap, LM3643_REG_DEVICE_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the device ID\n");
	ret = regmap_write(chip->regmap, LM3643_REG_ENABLE, 0);
	if (ret)
		return ret;

	device_for_each_child_node_scoped(dev, node) {
		ret = lm3643_register_led(chip, node);
		if (ret)
			return ret;
	}

	dev_info(dev, "LM3643, device ID %#04x\n", id);

	return 0;
}

static const struct of_device_id lm3643_of_match[] = {
	{ .compatible = "ti,lm3643" },
	{ }
};
MODULE_DEVICE_TABLE(of, lm3643_of_match);

static struct i2c_driver lm3643_driver = {
	.driver = {
		.name = "leds-lm3643",
		.of_match_table = lm3643_of_match,
	},
	.probe = lm3643_probe,
};
module_i2c_driver(lm3643_driver);

MODULE_DESCRIPTION("TI LM3643 dual flash LED driver");
MODULE_LICENSE("GPL");
