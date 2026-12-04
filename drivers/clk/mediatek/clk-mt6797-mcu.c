// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6797 MCUMIXEDSYS: the PLLs and clock muxes of the two Cortex-A53
 * clusters and the CCI.
 *
 * Each of ARMCAXPLL0..2 feeds one mux (26 MHz / ARMPLL / MAINPLL / UNIVPLL).
 * Only the first two inputs are modelled: 26 MHz is a safe source at any
 * voltage while a PLL relocks. The PLLs are running when the kernel starts
 * and the CPUs execute from them, so they are never gated.
 *
 * LOCAL: the Cortex-A72 pair has its mux in the same register, but its PLL
 * sits in MCUCFG inside the cluster's power domain and is programmed through
 * the firmware. The firmware starts it at 750 MHz whenever it powers the
 * cluster, and its "set frequency" call stops the PLL first: it may only be
 * used while the mux is on 26 MHz, which is how mediatek-cpufreq changes
 * rates anyway. See docs/a72-study.md of the nikel-mainline project.
 */

#include <linux/arm-smccc.h>
#include <linux/bitfield.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/math64.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>

#include "clk-mtk.h"
#include "clk-pll.h"

#include <dt-bindings/clock/mediatek,mt6797-mcumixedsys.h>

#define MT6797_MCU_PLL_FMAX	(3000UL * MHZ)

#define ARMPLLDIV_MUXSEL	0x270

#define MCU_PLL(_id, _name, _reg) {					\
	.id = _id,							\
	.name = _name,							\
	.reg = _reg,							\
	.pwr_reg = _reg + 0xc,						\
	.en_mask = 0,							\
	.flags = PLL_AO,						\
	.fmax = MT6797_MCU_PLL_FMAX,					\
	.pcwbits = 21,							\
	.pd_reg = _reg + 0x4,						\
	.pd_shift = 24,							\
	.pcw_reg = _reg + 0x4,						\
	.pcw_shift = 0,							\
}

static const struct mtk_pll_data mcu_plls[] = {
	MCU_PLL(CLK_MCU_ARMPLL_LL, "armpll_ll", 0x200),
	MCU_PLL(CLK_MCU_ARMPLL_L, "armpll_l", 0x210),
	MCU_PLL(CLK_MCU_ARMPLL_CCI, "armpll_cci", 0x220),
};

static const struct {
	int id;
	const char *name;
	const char * const parents[2];
	u8 shift;
} mcu_muxes[] = {
	{ CLK_MCU_CPU_LL_SEL, "cpu_ll_sel", { "clk26m", "armpll_ll" }, 2 },
	{ CLK_MCU_CPU_L_SEL, "cpu_l_sel", { "clk26m", "armpll_l" }, 4 },
	{ CLK_MCU_CCI_SEL, "cci_sel", { "clk26m", "armpll_cci" }, 6 },
};

static DEFINE_SPINLOCK(mcu_mux_lock);

/*
 * The firmware rewrites the big cluster's field of the mux register when it
 * powers that cluster up or down (PSCI), a read-modify-write next to the
 * fields of the other clusters. Both sides take hardware semaphore 3 of the
 * DVFS processor block around it: the firmware as master 2, the kernel as
 * master 0. Taken by writing 1 and reading 1 back, released by writing 1.
 */
#define MT6797_DVFSP_BASE		0x11015000
#define DVFSP_POWERON_CONFIG_EN		0x000
#define  DVFSP_REGWR_EN			0x0b160001
#define DVFSP_SEMA3_M0			0x440
#define DVFSP_SEMA_TIMEOUT_US		2000

static void __iomem *mcu_sema_base;
static bool mcu_sema_broken;
static DEFINE_SPINLOCK(mcu_sema_lock);

static bool mt6797_mcu_sema_get(void)
{
	int i;

	if (!mcu_sema_base || mcu_sema_broken)
		return false;

	writel(DVFSP_REGWR_EN, mcu_sema_base + DVFSP_POWERON_CONFIG_EN);
	for (i = 0; i < DVFSP_SEMA_TIMEOUT_US / 10; i++) {
		writel(1, mcu_sema_base + DVFSP_SEMA3_M0);
		if (readl(mcu_sema_base + DVFSP_SEMA3_M0) & 1) {
			pr_info_once("clk-mt6797-mcu: mux writes under hardware semaphore 3\n");
			return true;
		}
		udelay(10);
	}
	/* Go on without it, as before, rather than stall every transition */
	mcu_sema_broken = true;
	pr_warn("clk-mt6797-mcu: hardware semaphore not granted, not using it\n");
	return false;
}

static void mt6797_mcu_sema_put(void)
{
	if (readl(mcu_sema_base + DVFSP_SEMA3_M0) & 1)
		writel(1, mcu_sema_base + DVFSP_SEMA3_M0);
}

static int mt6797_mcu_mux_set_parent(struct clk_hw *hw, u8 index)
{
	unsigned long flags;
	bool held;
	int ret;

	spin_lock_irqsave(&mcu_sema_lock, flags);
	held = mt6797_mcu_sema_get();
	ret = clk_mux_ops.set_parent(hw, index);
	if (held)
		mt6797_mcu_sema_put();
	spin_unlock_irqrestore(&mcu_sema_lock, flags);

	return ret;
}

static u8 mt6797_mcu_mux_get_parent(struct clk_hw *hw)
{
	return clk_mux_ops.get_parent(hw);
}

static int mt6797_mcu_mux_determine_rate(struct clk_hw *hw,
					 struct clk_rate_request *req)
{
	return clk_mux_ops.determine_rate(hw, req);
}

static const struct clk_ops mt6797_mcu_mux_ops = {
	.get_parent = mt6797_mcu_mux_get_parent,
	.set_parent = mt6797_mcu_mux_set_parent,
	.determine_rate = mt6797_mcu_mux_determine_rate,
};

static struct clk_hw *mt6797_register_mcu_mux(struct device *dev,
					      const char *name,
					      const char * const *parents,
					      unsigned long flags,
					      void __iomem *reg, u8 shift)
{
	struct clk_init_data init = {
		.name = name,
		.ops = &mt6797_mcu_mux_ops,
		.parent_names = parents,
		.num_parents = 2,
		.flags = flags,
	};
	struct clk_mux *mux;
	int ret;

	mux = devm_kzalloc(dev, sizeof(*mux), GFP_KERNEL);
	if (!mux)
		return ERR_PTR(-ENOMEM);

	mux->reg = reg;
	mux->shift = shift;
	mux->mask = 0x3;
	mux->lock = &mcu_mux_lock;
	mux->hw.init = &init;

	ret = devm_clk_hw_register(dev, &mux->hw);

	return ret ? ERR_PTR(ret) : &mux->hw;
}

/* ARMPLL of the big cluster: MCUCFG; reads as 0 from here, so both ways go through the firmware */
#define MT6797_MCUCFG_BIG_PLL		0x102224a0
#define BIG_PLL_CON0			0x0
#define  BIG_PLL_EN			BIT(0)
#define  BIG_PLL_POSDIV			GENMASK(14, 12)
#define BIG_PLL_CON1			0x4
#define  BIG_PLL_PCW			GENMASK(30, 0)	/* 7.24 fixed point, x 26 MHz */
#define MTK_SIP_BIG_PLL_SET_FREQ	0xC20003B8	/* MHz */
#define MTK_SIP_MCUCFG_READ		0xC200035F	/* any register of 0x1022xxxx */
#define BIG_PLL_BOOT_RATE		(750UL * MHZ)
#define BIG_PLL_SETTLE_US		40

struct mt6797_big_pll {
	struct clk_hw hw;
};

static u32 mt6797_mcucfg_read(unsigned long addr)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_MCUCFG_READ, addr, 0, 0, 0, 0, 0, 0, &res);

	return res.a0;
}

static unsigned long mt6797_big_pll_recalc_rate(struct clk_hw *hw,
						unsigned long parent_rate)
{
	u32 con0 = mt6797_mcucfg_read(MT6797_MCUCFG_BIG_PLL + BIG_PLL_CON0);
	u32 pcw = FIELD_GET(BIG_PLL_PCW,
			    mt6797_mcucfg_read(MT6797_MCUCFG_BIG_PLL + BIG_PLL_CON1));
	u64 rate;

	/* Cluster off: the registers hold their reset values; this is what comes next */
	if (!(con0 & BIG_PLL_EN))
		return BIG_PLL_BOOT_RATE;

	rate = ((u64)pcw * parent_rate) >> 24;
	rate >>= FIELD_GET(BIG_PLL_POSDIV, con0);

	/* The firmware takes whole MHz */
	return DIV_ROUND_CLOSEST_ULL(rate, MHZ) * MHZ;
}

static int mt6797_big_pll_determine_rate(struct clk_hw *hw,
					 struct clk_rate_request *req)
{
	req->rate = clamp(req->rate / MHZ * MHZ, 300UL * MHZ, 2200UL * MHZ);

	return 0;
}

static int mt6797_big_pll_set_rate(struct clk_hw *hw, unsigned long rate,
				   unsigned long parent_rate)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_BIG_PLL_SET_FREQ, rate / MHZ, 0, 0, 0, 0, 0, 0, &res);
	udelay(BIG_PLL_SETTLE_US);

	return 0;
}

static const struct clk_ops mt6797_big_pll_ops = {
	.recalc_rate = mt6797_big_pll_recalc_rate,
	.determine_rate = mt6797_big_pll_determine_rate,
	.set_rate = mt6797_big_pll_set_rate,
};

static struct clk_hw *mt6797_register_big_pll(struct device *dev)
{
	static const struct clk_parent_data parent = { .fw_name = "clk26m", .name = "clk26m" };
	struct clk_init_data init = {
		.name = "armpll_b",
		.ops = &mt6797_big_pll_ops,
		.parent_data = &parent,
		.num_parents = 1,
		.flags = CLK_GET_RATE_NOCACHE,
	};
	struct mt6797_big_pll *pll;
	int ret;

	pll = devm_kzalloc(dev, sizeof(*pll), GFP_KERNEL);
	if (!pll)
		return ERR_PTR(-ENOMEM);

	pll->hw.init = &init;
	ret = devm_clk_hw_register(dev, &pll->hw);

	return ret ? ERR_PTR(ret) : &pll->hw;
}

static const char * const cpu_b_parents[] = { "clk26m", "armpll_b" };

static int clk_mt6797_mcu_probe(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct clk_hw_onecell_data *clk_data;
	void __iomem *base;
	struct clk_hw *hw;
	int i, ret;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	clk_data = mtk_alloc_clk_data(CLK_MCU_NR);
	if (!clk_data)
		return -ENOMEM;

	/* Without it the muxes work as before, unprotected */
	mcu_sema_base = ioremap(MT6797_DVFSP_BASE, 0x1000);

	ret = mtk_clk_register_plls(&pdev->dev, mcu_plls, ARRAY_SIZE(mcu_plls),
				    clk_data);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(mcu_muxes); i++) {
		hw = mt6797_register_mcu_mux(&pdev->dev, mcu_muxes[i].name,
					     mcu_muxes[i].parents,
					     CLK_SET_RATE_PARENT |
					     CLK_IS_CRITICAL,
					     base + ARMPLLDIV_MUXSEL,
					     mcu_muxes[i].shift);
		if (IS_ERR(hw))
			return PTR_ERR(hw);
		clk_data->hws[mcu_muxes[i].id] = hw;
	}

	hw = mt6797_register_big_pll(&pdev->dev);
	if (IS_ERR(hw))
		return PTR_ERR(hw);
	clk_data->hws[CLK_MCU_ARMPLL_B] = hw;

	/* Not critical: off with the cluster, where it reads as 26 MHz */
	hw = mt6797_register_mcu_mux(&pdev->dev, "cpu_b_sel", cpu_b_parents,
				     CLK_SET_RATE_PARENT | CLK_GET_RATE_NOCACHE,
				     base + ARMPLLDIV_MUXSEL, 0);
	if (IS_ERR(hw))
		return PTR_ERR(hw);
	clk_data->hws[CLK_MCU_CPU_B_SEL] = hw;

	return of_clk_add_hw_provider(node, of_clk_hw_onecell_get, clk_data);
}

static const struct of_device_id clk_mt6797_mcu_of_match[] = {
	{ .compatible = "mediatek,mt6797-mcumixedsys" },
	{ }
};

static struct platform_driver clk_mt6797_mcu_drv = {
	.probe = clk_mt6797_mcu_probe,
	.driver = {
		.name = "clk-mt6797-mcu",
		.of_match_table = clk_mt6797_mcu_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(clk_mt6797_mcu_drv);
