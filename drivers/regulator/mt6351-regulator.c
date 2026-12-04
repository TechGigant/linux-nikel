// SPDX-License-Identifier: GPL-2.0-only
//
// MediaTek MT6351 PMIC regulators (LDOs)
//
// LDOs, plus the bucks that follow the common 600 mV + 6.25 mV * n scheme.
// VS1, VS2 and VPA are not handled; they stay as the bootloader left them.
//
// The six LDOs with a 2-bit voltage select (VA18, VTCXO24, VTCXO28, VCN28,
// VXO22, VBIF28) use the mapping read back from hardware (0 = 2.8 V ...
// 3 = 1.8 V), which is the reverse of the vendor table.
//

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/mfd/mt6351/registers.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

enum {
	MT6351_ID_VA18,
	MT6351_ID_VTCXO24,
	MT6351_ID_VTCXO28,
	MT6351_ID_VCN28,
	MT6351_ID_VCAMA,
	MT6351_ID_VUSB33,
	MT6351_ID_VSIM1,
	MT6351_ID_VSIM2,
	MT6351_ID_VEMC,
	MT6351_ID_VMCH,
	MT6351_ID_VIO28,
	MT6351_ID_VIBR,
	MT6351_ID_VCAMD,
	MT6351_ID_VRF18,
	MT6351_ID_VIO18,
	MT6351_ID_VCN18,
	MT6351_ID_VCAMIO,
	MT6351_ID_VXO22,
	MT6351_ID_VRF12,
	MT6351_ID_VA10,
	MT6351_ID_VDRAM,
	MT6351_ID_VMIPI,
	MT6351_ID_VGP3,
	MT6351_ID_VBIF28,
	MT6351_ID_VEFUSE,
	MT6351_ID_VCN33_BT,
	MT6351_ID_VCN33_WIFI,
	MT6351_ID_VMC,
	MT6351_ID_VLDO28_0,
	MT6351_ID_VLDO28_1,
	MT6351_ID_MAX,
	MT6351_ID_VCORE = MT6351_ID_MAX,
	MT6351_ID_VGPU,
	MT6351_ID_VMODEM,
	MT6351_ID_VMD1,
	MT6351_ID_VSRAM_MD,
	MT6351_ID_VSRAM_PROC,
};

/* Bit 15 of every LDO control register reports the actual output state */
#define MT6351_LDO_QI_EN	BIT(15)

static int mt6351_get_status(struct regulator_dev *rdev)
{
	unsigned int val;
	int ret;

	ret = regmap_read(rdev->regmap, rdev->desc->enable_reg, &val);
	if (ret)
		return ret;

	return (val & MT6351_LDO_QI_EN) ? REGULATOR_STATUS_ON :
					   REGULATOR_STATUS_OFF;
}

static const struct regulator_ops mt6351_volt_table_ops = {
	.list_voltage = regulator_list_voltage_table,
	.map_voltage = regulator_map_voltage_iterate,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_time_sel = regulator_set_voltage_time_sel,
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.get_status = mt6351_get_status,
};

static const struct regulator_ops mt6351_fixed_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.get_status = mt6351_get_status,
};

#define MT6351_LDO(match, vreg, table, enreg, enbit, vosel, vosel_mask)	\
[MT6351_ID_##vreg] = {							\
	.name = #vreg,							\
	.of_match = of_match_ptr(match),				\
	.regulators_node = of_match_ptr("regulators"),			\
	.ops = &mt6351_volt_table_ops,					\
	.type = REGULATOR_VOLTAGE,					\
	.id = MT6351_ID_##vreg,						\
	.owner = THIS_MODULE,						\
	.n_voltages = ARRAY_SIZE(table),				\
	.volt_table = table,						\
	.vsel_reg = vosel,						\
	.vsel_mask = vosel_mask,					\
	.enable_reg = enreg,						\
	.enable_mask = BIT(enbit),					\
	.enable_time = 300,						\
}

#define MT6351_FIXED(match, vreg, volt, enreg, enbit)			\
[MT6351_ID_##vreg] = {							\
	.name = #vreg,							\
	.of_match = of_match_ptr(match),				\
	.regulators_node = of_match_ptr("regulators"),			\
	.ops = &mt6351_fixed_ops,					\
	.type = REGULATOR_VOLTAGE,					\
	.id = MT6351_ID_##vreg,						\
	.owner = THIS_MODULE,						\
	.n_voltages = 1,						\
	.min_uV = volt,							\
	.enable_reg = enreg,						\
	.enable_mask = BIT(enbit),					\
	.enable_time = 300,						\
}

static const unsigned int mt6351_volt_table1[] = {
	2800000, 2375000, 2200000, 1800000,
};

static const unsigned int mt6351_volt_table2[] = {
	1500000, 1800000, 2500000, 2800000,
};

static const unsigned int mt6351_volt_table3[] = {
	1200000, 1300000, 1700000, 1800000, 1860000, 2760000, 3000000, 3100000,
};

static const unsigned int mt6351_volt_table4[] = {
	3000000, 3300000,
};

static const unsigned int mt6351_volt_table5[] = {
	1200000, 1300000, 1500000, 1800000, 2000000, 2800000, 3000000, 3300000,
};

static const unsigned int mt6351_volt_table6[] = {
	900000, 950000, 1000000, 1050000, 1100000, 1200000, 1210000,
};

static const unsigned int mt6351_volt_table7[] = {
	1000000, 1050000, 1100000, 1220000, 1300000, 1500000, 1800000, 1810000,
};

static const unsigned int mt6351_volt_table8[] = {
	900000, 950000, 1000000, 1050000, 1200000, 1500000, 1800000,
};

static const unsigned int mt6351_volt_table9[] = {
	3300000, 3400000, 3500000, 3600000,
};

static const unsigned int mt6351_volt_table10[] = {
	1200000, 1300000, 1500000, 1800000, 2000000, 2900000, 3000000, 3300000,
};

static const struct regulator_desc mt6351_regulators[] = {
	MT6351_LDO("va18", VA18, mt6351_volt_table1, MT6351_LDO_VA18_CON0, 1,
		   MT6351_VA18_ANA_CON0, 0x0300),
	MT6351_LDO("vtcxo24", VTCXO24, mt6351_volt_table1, MT6351_LDO_VTCXO24_CON0, 1,
		   MT6351_VTCXO24_ANA_CON0, 0x0300),
	MT6351_LDO("vtcxo28", VTCXO28, mt6351_volt_table1, MT6351_LDO_VTCXO28_CON0, 1,
		   MT6351_VTCXO28_ANA_CON0, 0x0300),
	MT6351_LDO("vcn28", VCN28, mt6351_volt_table1, MT6351_LDO_VCN28_CON0, 1,
		   MT6351_VCN28_ANA_CON0, 0x0300),
	MT6351_LDO("vcama", VCAMA, mt6351_volt_table2, MT6351_LDO_VCAMA_CON0, 1,
		   MT6351_VCAMA_ANA_CON0, 0x0700),
	MT6351_FIXED("vusb33", VUSB33, 3300000, MT6351_LDO_VUSB33_CON0, 1),
	MT6351_LDO("vsim1", VSIM1, mt6351_volt_table3, MT6351_LDO_VSIM1_CON0, 1,
		   MT6351_VSIM1_ANA_CON0, 0x0700),
	MT6351_LDO("vsim2", VSIM2, mt6351_volt_table3, MT6351_LDO_VSIM2_CON0, 1,
		   MT6351_VSIM2_ANA_CON0, 0x0700),
	MT6351_LDO("vemc", VEMC, mt6351_volt_table4, MT6351_LDO_VEMC_CON0, 1,
		   MT6351_VEMC_ANA_CON0, 0x0100),
	MT6351_LDO("vmch", VMCH, mt6351_volt_table4, MT6351_LDO_VMCH_CON0, 1,
		   MT6351_VMCH_ANA_CON0, 0x0100),
	MT6351_FIXED("vio28", VIO28, 2800000, MT6351_LDO_VIO28_CON0, 1),
	MT6351_LDO("vibr", VIBR, mt6351_volt_table5, MT6351_LDO_VIBR_CON0, 1,
		   MT6351_VIBR_ANA_CON0, 0x0700),
	MT6351_LDO("vcamd", VCAMD, mt6351_volt_table6, MT6351_LDO_VCAMD_CON0, 1,
		   MT6351_VCAMD_ANA_CON0, 0x0700),
	MT6351_LDO("vrf18", VRF18, mt6351_volt_table7, MT6351_LDO_VRF18_CON0, 1,
		   MT6351_VRF18_ANA_CON0, 0x0700),
	MT6351_FIXED("vio18", VIO18, 1800000, MT6351_LDO_VIO18_CON0, 1),
	MT6351_LDO("vcn18", VCN18, mt6351_volt_table8, MT6351_LDO_VCN18_CON0, 1,
		   MT6351_VCN18_ANA_CON0, 0x0700),
	MT6351_LDO("vcamio", VCAMIO, mt6351_volt_table8, MT6351_LDO_VCAMIO_CON0, 1,
		   MT6351_VCAMIO_ANA_CON0, 0x0700),
	MT6351_LDO("vxo22", VXO22, mt6351_volt_table1, MT6351_LDO_VXO22_CON0, 1,
		   MT6351_VXO22_ANA_CON0, 0x0300),
	MT6351_LDO("vrf12", VRF12, mt6351_volt_table8, MT6351_LDO_VRF12_CON0, 1,
		   MT6351_VRF12_ANA_CON0, 0x0700),
	MT6351_LDO("va10", VA10, mt6351_volt_table8, MT6351_LDO_VA10_CON0, 1,
		   MT6351_VA10_ANA_CON0, 0x0700),
	MT6351_LDO("vdram", VDRAM, mt6351_volt_table6, MT6351_LDO_VDRAM_CON0, 1,
		   MT6351_VDRAM_ANA_CON0, 0x0700),
	MT6351_LDO("vmipi", VMIPI, mt6351_volt_table8, MT6351_LDO_VMIPI_CON0, 1,
		   MT6351_VMIPI_ANA_CON0, 0x0700),
	MT6351_LDO("vgp3", VGP3, mt6351_volt_table7, MT6351_LDO_VGP3_CON0, 1,
		   MT6351_VGP3_ANA_CON0, 0x0700),
	MT6351_LDO("vbif28", VBIF28, mt6351_volt_table1, MT6351_LDO_VBIF28_CON0, 1,
		   MT6351_VBIF28_ANA_CON0, 0x0300),
	MT6351_LDO("vefuse", VEFUSE, mt6351_volt_table3, MT6351_LDO_VEFUSE_CON0, 1,
		   MT6351_VEFUSE_ANA_CON0, 0x0700),
	MT6351_LDO("vcn33-bt", VCN33_BT, mt6351_volt_table9, MT6351_LDO_VCN33_CON3, 1,
		   MT6351_VCN33_ANA_CON0, 0x0600),
	MT6351_LDO("vcn33-wifi", VCN33_WIFI, mt6351_volt_table9, MT6351_LDO_VCN33_CON4, 1,
		   MT6351_VCN33_ANA_CON0, 0x0600),
	MT6351_LDO("vmc", VMC, mt6351_volt_table10, MT6351_LDO_VMC_CON0, 1,
		   MT6351_VMC_ANA_CON0, 0x0700),
	MT6351_FIXED("vldo28-0", VLDO28_0, 2800000, MT6351_LDO_VLDO28_CON3, 1),
	MT6351_FIXED("vldo28-1", VLDO28_1, 2800000, MT6351_LDO_VLDO28_CON4, 1),
};

/*
 * Bucks. Each has a software voltage register (VOSEL) and one used while the
 * buck is under hardware control (VOSEL_ON); bit 1 of CON0 selects which one
 * is live. The voltage in effect is read back from the VOSEL_SYNC register.
 * They cannot be switched off from here.
 */
struct mt6351_buck_info {
	struct regulator_desc desc;
	u32 base;	/* BUCK_x_CON0 */
	u32 qi_reg;
	u32 qi_mask;
};

#define MT6351_BUCK_CON0_VOSEL_CTRL	BIT(1)
#define MT6351_BUCK_CON2		0x04
#define MT6351_BUCK_CON2_QI_EN		BIT(13)
#define MT6351_BUCK_VOSEL		0x08
#define MT6351_BUCK_VOSEL_ON		0x0a
#define MT6351_BUCK_VOSEL_SYNC		0x10
#define MT6351_BUCK_VOSEL_MASK		GENMASK(6, 0)

static int mt6351_buck_get_voltage_sel(struct regulator_dev *rdev)
{
	const struct mt6351_buck_info *info = rdev_get_drvdata(rdev);
	unsigned int val;
	int ret;

	ret = regmap_read(rdev->regmap, info->base + MT6351_BUCK_VOSEL_SYNC,
			  &val);
	if (ret)
		return ret;

	return val & MT6351_BUCK_VOSEL_MASK;
}

static int mt6351_buck_set_voltage_sel(struct regulator_dev *rdev,
				       unsigned int sel)
{
	const struct mt6351_buck_info *info = rdev_get_drvdata(rdev);
	unsigned int con0;
	int ret;

	ret = regmap_read(rdev->regmap, info->base, &con0);
	if (ret)
		return ret;

	return regmap_update_bits(rdev->regmap, info->base +
				  ((con0 & MT6351_BUCK_CON0_VOSEL_CTRL) ?
				   MT6351_BUCK_VOSEL_ON : MT6351_BUCK_VOSEL),
				  MT6351_BUCK_VOSEL_MASK, sel);
}

static int mt6351_buck_is_enabled(struct regulator_dev *rdev)
{
	const struct mt6351_buck_info *info = rdev_get_drvdata(rdev);
	unsigned int val;
	int ret;

	ret = regmap_read(rdev->regmap, info->qi_reg, &val);
	if (ret)
		return ret;

	return !!(val & info->qi_mask);
}

static const struct regulator_ops mt6351_buck_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.map_voltage = regulator_map_voltage_linear,
	.set_voltage_sel = mt6351_buck_set_voltage_sel,
	.get_voltage_sel = mt6351_buck_get_voltage_sel,
	.set_voltage_time_sel = regulator_set_voltage_time_sel,
	.is_enabled = mt6351_buck_is_enabled,
};

#define MT6351_BUCK(match, vreg, _base, _qi_reg, _qi_mask)		\
{									\
	.desc = {							\
		.name = #vreg,						\
		.of_match = of_match_ptr(match),			\
		.regulators_node = of_match_ptr("regulators"),		\
		.ops = &mt6351_buck_ops,				\
		.type = REGULATOR_VOLTAGE,				\
		.id = MT6351_ID_##vreg,					\
		.owner = THIS_MODULE,					\
		.n_voltages = 128,					\
		.min_uV = 600000,					\
		.uV_step = 6250,					\
		.ramp_delay = 6250,					\
	},								\
	.base = _base,							\
	.qi_reg = _qi_reg,						\
	.qi_mask = _qi_mask,						\
}

static const struct mt6351_buck_info mt6351_bucks[] = {
	MT6351_BUCK("vcore", VCORE, MT6351_BUCK_VCORE_CON0,
		    MT6351_BUCK_VCORE_CON0 + MT6351_BUCK_CON2,
		    MT6351_BUCK_CON2_QI_EN),
	MT6351_BUCK("vgpu", VGPU, MT6351_BUCK_VGPU_CON0,
		    MT6351_BUCK_VGPU_CON0 + MT6351_BUCK_CON2,
		    MT6351_BUCK_CON2_QI_EN),
	MT6351_BUCK("vmodem", VMODEM, MT6351_BUCK_VMODEM_CON0,
		    MT6351_BUCK_VMODEM_CON0 + MT6351_BUCK_CON2,
		    MT6351_BUCK_CON2_QI_EN),
	MT6351_BUCK("vmd1", VMD1, MT6351_BUCK_VMD1_CON0,
		    MT6351_BUCK_VMD1_CON0 + MT6351_BUCK_CON2,
		    MT6351_BUCK_CON2_QI_EN),
	MT6351_BUCK("vsram-md", VSRAM_MD, MT6351_BUCK_VSRAM_MD_CON0,
		    MT6351_BUCK_VSRAM_MD_CON0 + MT6351_BUCK_CON2,
		    MT6351_BUCK_CON2_QI_EN),
	MT6351_BUCK("vsram-proc", VSRAM_PROC, MT6351_BUCK_VSRAM_PROC_CON0,
		    MT6351_LDO_VSRAM_PROC_CON0, MT6351_LDO_QI_EN),
};

static int mt6351_regulator_probe(struct platform_device *pdev)
{
	struct mt6397_chip *mt6351 = dev_get_drvdata(pdev->dev.parent);
	struct regulator_config config = {};
	struct regulator_dev *rdev;
	unsigned int hwcid, swcid;
	int i;

	if (regmap_read(mt6351->regmap, MT6351_HWCID, &hwcid) ||
	    regmap_read(mt6351->regmap, MT6351_SWCID, &swcid)) {
		dev_err(&pdev->dev, "Failed to read Chip ID\n");
		return -EIO;
	}
	dev_info(&pdev->dev, "HWCID 0x%04x, SWCID 0x%04x\n", hwcid, swcid);

	/* Share the DT node of the PMIC, the regulators live in a subnode */
	config.dev = pdev->dev.parent;
	config.regmap = mt6351->regmap;

	for (i = 0; i < MT6351_ID_MAX; i++) {
		rdev = devm_regulator_register(&pdev->dev,
					       &mt6351_regulators[i], &config);
		if (IS_ERR(rdev))
			return dev_err_probe(&pdev->dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     mt6351_regulators[i].name);
	}

	for (i = 0; i < ARRAY_SIZE(mt6351_bucks); i++) {
		config.driver_data = (void *)&mt6351_bucks[i];
		rdev = devm_regulator_register(&pdev->dev,
					       &mt6351_bucks[i].desc, &config);
		if (IS_ERR(rdev))
			return dev_err_probe(&pdev->dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     mt6351_bucks[i].desc.name);
	}

	return 0;
}

static const struct platform_device_id mt6351_platform_ids[] = {
	{ .name = "mt6351-regulator" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(platform, mt6351_platform_ids);

static struct platform_driver mt6351_regulator_driver = {
	.driver = {
		.name = "mt6351-regulator",
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = mt6351_regulator_probe,
	.id_table = mt6351_platform_ids,
};
module_platform_driver(mt6351_regulator_driver);

MODULE_DESCRIPTION("Regulator Driver for MediaTek MT6351 PMIC");
MODULE_LICENSE("GPL");
