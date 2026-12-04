// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6797 CPU SRAM LDO bank.
 *
 * Eight LDOs inside the SoC supply the SRAM of the Cortex-A53 clusters and
 * the CCI. They are controlled from three INFRACFG registers and always
 * programmed to the same voltage: 900 mV + 25 mV * (code - 3).
 *
 * LOCAL: the SRAM LDO of the Cortex-A72 pair uses the same code but sits in
 * MCUCFG inside the cluster's power domain: it is read and set through the
 * firmware (direct reads return 0) ("mediatek,mt6797-big-sram-regulator").
 */

#include <linux/arm-smccc.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define CPULDO_CTRL_0		0xf98	/* [7:0] one enable bit per LDO */
#define CPULDO_CTRL_1		0xf9c	/* four codes, one per byte */
#define CPULDO_CTRL_2		0xfa0
#define CPULDO_EN_ALL		0xff
#define CPULDO_CODE_MASK	0xf
#define CPULDO_CODE_MIN		3	/* 900 mV */

static int mt6797_cpu_sram_get_voltage_sel(struct regulator_dev *rdev)
{
	unsigned int v1, v2;
	int ret;

	ret = regmap_read(rdev->regmap, CPULDO_CTRL_1, &v1);
	if (!ret)
		ret = regmap_read(rdev->regmap, CPULDO_CTRL_2, &v2);
	if (ret)
		return ret;

	v1 &= CPULDO_CODE_MASK;
	if (v1 != (v2 & CPULDO_CODE_MASK) || v1 < CPULDO_CODE_MIN)
		return -EINVAL;

	return v1 - CPULDO_CODE_MIN;
}

static int mt6797_cpu_sram_set_voltage_sel(struct regulator_dev *rdev,
					   unsigned int sel)
{
	u32 code = sel + CPULDO_CODE_MIN;
	u32 val = code | code << 8 | code << 16 | code << 24;
	int ret;

	ret = regmap_update_bits(rdev->regmap, CPULDO_CTRL_0, CPULDO_EN_ALL,
				 CPULDO_EN_ALL);
	if (!ret)
		ret = regmap_write(rdev->regmap, CPULDO_CTRL_1, val);
	if (!ret)
		ret = regmap_write(rdev->regmap, CPULDO_CTRL_2, val);

	return ret;
}

static int mt6797_cpu_sram_set_voltage_time_sel(struct regulator_dev *rdev,
						unsigned int old_sel,
						unsigned int new_sel)
{
	/* Vendor: 12.5 mV/us up, 3.125 mV/us down, plus 5 us; be generous */
	return 25 + 10 * abs((int)new_sel - (int)old_sel);
}

static const struct regulator_ops mt6797_cpu_sram_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = mt6797_cpu_sram_get_voltage_sel,
	.set_voltage_sel = mt6797_cpu_sram_set_voltage_sel,
	.set_voltage_time_sel = mt6797_cpu_sram_set_voltage_time_sel,
};

#define MT6797_MCUCFG_BIG_SRAMLDO	0x102222b0	/* [3:0] code */
#define MTK_SIP_BIG_SRAMLDO_SET		0xC20003BF	/* mV * 100 */
#define MTK_SIP_MCUCFG_READ		0xC200035F
#define BIG_SRAM_DEFAULT_SEL		8		/* 1100 mV, set at cluster power-on */

static int mt6797_big_sram_get_voltage_sel(struct regulator_dev *rdev)
{
	struct arm_smccc_res res;
	u32 code;

	arm_smccc_smc(MTK_SIP_MCUCFG_READ, MT6797_MCUCFG_BIG_SRAMLDO,
		      0, 0, 0, 0, 0, 0, &res);
	code = res.a0 & CPULDO_CODE_MASK;

	/* Cluster off: reset value; the power-on sequence programs the default */
	if (code < CPULDO_CODE_MIN || code > CPULDO_CODE_MIN + 12)
		return BIG_SRAM_DEFAULT_SEL;

	return code - CPULDO_CODE_MIN;
}

static int mt6797_big_sram_set_voltage_sel(struct regulator_dev *rdev,
					   unsigned int sel)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_BIG_SRAMLDO_SET, (900 + 25 * sel) * 100,
		      0, 0, 0, 0, 0, 0, &res);

	return 0;
}

static const struct regulator_ops mt6797_big_sram_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.get_voltage_sel = mt6797_big_sram_get_voltage_sel,
	.set_voltage_sel = mt6797_big_sram_set_voltage_sel,
	.set_voltage_time_sel = mt6797_cpu_sram_set_voltage_time_sel,
};

static const struct regulator_desc mt6797_big_sram_desc = {
	.name = "big-sram",
	.ops = &mt6797_big_sram_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.n_voltages = 13,	/* 900 mV ... 1200 mV */
	.min_uV = 900000,
	.uV_step = 25000,
};

static const struct regulator_desc mt6797_cpu_sram_desc = {
	.name = "cpu-sram",
	.ops = &mt6797_cpu_sram_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.n_voltages = 13,	/* 900 mV ... 1200 mV */
	.min_uV = 900000,
	.uV_step = 25000,
};

static int mt6797_cpu_sram_probe(struct platform_device *pdev)
{
	const struct regulator_desc *desc = device_get_match_data(&pdev->dev);
	struct regulator_config config = {};
	struct regulator_dev *rdev;

	if (desc != &mt6797_big_sram_desc) {
		config.regmap = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
								"mediatek,infracfg");
		if (IS_ERR(config.regmap))
			return dev_err_probe(&pdev->dev, PTR_ERR(config.regmap),
					     "no infracfg regmap\n");
	}

	config.dev = &pdev->dev;
	config.of_node = pdev->dev.of_node;
	config.init_data = of_get_regulator_init_data(&pdev->dev,
						      pdev->dev.of_node, desc);

	rdev = devm_regulator_register(&pdev->dev, desc, &config);
	return PTR_ERR_OR_ZERO(rdev);
}

static const struct of_device_id mt6797_cpu_sram_of_match[] = {
	{ .compatible = "mediatek,mt6797-cpu-sram-regulator",
	  .data = &mt6797_cpu_sram_desc },
	{ .compatible = "mediatek,mt6797-big-sram-regulator",
	  .data = &mt6797_big_sram_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6797_cpu_sram_of_match);

static struct platform_driver mt6797_cpu_sram_driver = {
	.driver = {
		.name = "mt6797-cpu-sram-regulator",
		.of_match_table = mt6797_cpu_sram_of_match,
	},
	.probe = mt6797_cpu_sram_probe,
};
module_platform_driver(mt6797_cpu_sram_driver);

MODULE_DESCRIPTION("MediaTek MT6797 CPU SRAM LDO regulator");
MODULE_LICENSE("GPL");
