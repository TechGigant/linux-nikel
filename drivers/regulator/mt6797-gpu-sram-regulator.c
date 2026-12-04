// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6797 GPU SRAM LDO bank.
 *
 * LDOs inside the SoC for the SRAM of the Mali GPU, controlled from INFRACFG
 * like the CPU SRAM bank. The vendor kernel runs them at one fixed setting
 * (code 0xf, 1.2 V by the CPU bank's formula) and only switches them on and
 * off around GPU power, so that is all this driver does.
 */

#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define GPULDO_EN		0xfbc
#define GPULDO_EN_ALL		0x1ff
#define GPULDO_CTRL_0		0xfc0	/* four codes, one per byte */
#define GPULDO_CTRL_1		0xfc4
#define GPULDO_CTRL_2		0xfc8	/* one code */
#define GPULDO_TRIM_0		0xfd8
#define GPULDO_TRIM_1		0xfe4

#define GPULDO_CODE_1V2		0x0f

static int mt6797_gpu_sram_enable(struct regulator_dev *rdev)
{
	u32 code = GPULDO_CODE_1V2;
	int ret;

	ret = regmap_write(rdev->regmap, GPULDO_CTRL_0,
			   code | code << 8 | code << 16 | code << 24);
	if (!ret)
		ret = regmap_write(rdev->regmap, GPULDO_CTRL_1,
				   code | code << 8 | code << 16 | code << 24);
	if (!ret)
		ret = regmap_write(rdev->regmap, GPULDO_CTRL_2, code);
	if (!ret)
		ret = regmap_write(rdev->regmap, GPULDO_EN, GPULDO_EN_ALL);

	return ret;
}

static int mt6797_gpu_sram_disable(struct regulator_dev *rdev)
{
	return regmap_write(rdev->regmap, GPULDO_EN, 0);
}

static int mt6797_gpu_sram_is_enabled(struct regulator_dev *rdev)
{
	unsigned int val;
	int ret;

	ret = regmap_read(rdev->regmap, GPULDO_EN, &val);
	if (ret)
		return ret;

	return (val & GPULDO_EN_ALL) == GPULDO_EN_ALL;
}

static const struct regulator_ops mt6797_gpu_sram_ops = {
	.enable = mt6797_gpu_sram_enable,
	.disable = mt6797_gpu_sram_disable,
	.is_enabled = mt6797_gpu_sram_is_enabled,
};

static const struct regulator_desc mt6797_gpu_sram_desc = {
	.name = "gpu-sram",
	.ops = &mt6797_gpu_sram_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.n_voltages = 1,
	.fixed_uV = 1200000,
	.enable_time = 100,
};

static int mt6797_gpu_sram_probe(struct platform_device *pdev)
{
	struct regulator_config config = {};
	struct regulator_dev *rdev;

	config.regmap = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
							"mediatek,infracfg");
	if (IS_ERR(config.regmap))
		return dev_err_probe(&pdev->dev, PTR_ERR(config.regmap),
				     "no infracfg regmap\n");

	/* One-time settings the vendor kernel writes when the GPU probes */
	regmap_write(config.regmap, GPULDO_TRIM_0, 0x88888888);
	regmap_write(config.regmap, GPULDO_TRIM_1, 0x8);

	config.dev = &pdev->dev;
	config.of_node = pdev->dev.of_node;
	config.init_data = of_get_regulator_init_data(&pdev->dev,
						      pdev->dev.of_node,
						      &mt6797_gpu_sram_desc);

	rdev = devm_regulator_register(&pdev->dev, &mt6797_gpu_sram_desc,
				       &config);
	return PTR_ERR_OR_ZERO(rdev);
}

static const struct of_device_id mt6797_gpu_sram_of_match[] = {
	{ .compatible = "mediatek,mt6797-gpu-sram-regulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6797_gpu_sram_of_match);

static struct platform_driver mt6797_gpu_sram_driver = {
	.driver = {
		.name = "mt6797-gpu-sram-regulator",
		.of_match_table = mt6797_gpu_sram_of_match,
	},
	.probe = mt6797_gpu_sram_probe,
};
module_platform_driver(mt6797_gpu_sram_driver);

MODULE_DESCRIPTION("MediaTek MT6797 GPU SRAM LDO regulator");
MODULE_LICENSE("GPL");
