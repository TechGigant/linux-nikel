// SPDX-License-Identifier: GPL-2.0-only
/*
 * Richtek RT5735 step-down converter.
 *
 * Two voltage registers selected by the VSEL pin, 600 mV + 6.25 mV * n with
 * the enable bit in bit 7. The chip does not answer a read that follows the
 * register address with a repeated start, so register reads are done as two
 * separate transfers.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define RT5735_REG_PID		0x03
#define RT5735_PID		0x10
#define RT5735_REG_VSEL1	0x10
#define RT5735_REG_VSEL0	0x11
#define RT5735_VSEL_MASK	GENMASK(6, 0)
#define RT5735_EN		BIT(7)

static int rt5735_reg_read(void *context, unsigned int reg, unsigned int *val)
{
	struct i2c_client *client = context;
	u8 addr = reg, data;
	int ret;

	ret = i2c_master_send(client, &addr, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;

	ret = i2c_master_recv(client, &data, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;

	*val = data;
	return 0;
}

static int rt5735_reg_write(void *context, unsigned int reg, unsigned int val)
{
	struct i2c_client *client = context;
	u8 buf[2] = { reg, val };
	int ret;

	ret = i2c_master_send(client, buf, 2);
	if (ret != 2)
		return ret < 0 ? ret : -EIO;

	return 0;
}

static const struct regmap_config rt5735_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x16,
	.reg_read = rt5735_reg_read,
	.reg_write = rt5735_reg_write,
};

static const struct regulator_ops rt5735_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_time_sel = regulator_set_voltage_time_sel,
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
};

static int rt5735_probe(struct i2c_client *client)
{
	struct regulator_config config = {};
	struct regulator_desc *desc;
	struct regulator_dev *rdev;
	struct regmap *regmap;
	unsigned int pid;
	u32 vsel = 0;
	int ret, tries;

	regmap = devm_regmap_init(&client->dev, NULL, client,
				  &rt5735_regmap_config);
	if (IS_ERR(regmap))
		return PTR_ERR(regmap);

	/*
	 * The chip has been seen not to answer its first read after a boot
	 * (nikel, once in many boots), and everything behind the power
	 * domains this regulator feeds then never probes: try a few times.
	 */
	for (tries = 0; tries < 5; tries++) {
		ret = regmap_read(regmap, RT5735_REG_PID, &pid);
		if (!ret)
			break;
		usleep_range(2000, 3000);
	}
	if (ret)
		return dev_err_probe(&client->dev, ret, "cannot read the ID\n");
	if (tries)
		dev_warn(&client->dev, "ID read needed %d retries\n", tries);
	if (pid != RT5735_PID)
		return dev_err_probe(&client->dev, -ENODEV,
				     "unexpected ID 0x%02x\n", pid);

	desc = devm_kzalloc(&client->dev, sizeof(*desc), GFP_KERNEL);
	if (!desc)
		return -ENOMEM;

	/* Which of the two registers the VSEL pin selects is board wiring */
	device_property_read_u32(&client->dev, "richtek,vsel-register", &vsel);

	desc->name = "rt5735";
	desc->ops = &rt5735_ops;
	desc->type = REGULATOR_VOLTAGE;
	desc->owner = THIS_MODULE;
	desc->n_voltages = 128;
	desc->min_uV = 600000;
	desc->uV_step = 6250;
	desc->vsel_reg = vsel ? RT5735_REG_VSEL1 : RT5735_REG_VSEL0;
	desc->vsel_mask = RT5735_VSEL_MASK;
	desc->enable_reg = desc->vsel_reg;
	desc->enable_mask = RT5735_EN;
	desc->enable_time = 350;

	config.dev = &client->dev;
	config.regmap = regmap;
	config.of_node = client->dev.of_node;
	config.init_data = of_get_regulator_init_data(&client->dev,
						      client->dev.of_node, desc);

	rdev = devm_regulator_register(&client->dev, desc, &config);
	return PTR_ERR_OR_ZERO(rdev);
}

static const struct of_device_id rt5735_of_match[] = {
	{ .compatible = "richtek,rt5735" },
	{ }
};
MODULE_DEVICE_TABLE(of, rt5735_of_match);

static struct i2c_driver rt5735_driver = {
	.driver = {
		.name = "rt5735",
		.of_match_table = rt5735_of_match,
	},
	.probe = rt5735_probe,
};
module_i2c_driver(rt5735_driver);

MODULE_DESCRIPTION("Richtek RT5735 regulator driver");
MODULE_LICENSE("GPL");
