// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6797 MFGCFG: the clock gate of the Mali GPU.
 *
 * The block sits in the MFG power domain: it is only reachable while that
 * domain is up and forgets its contents when the domain goes down. The gate
 * is therefore written when it is enabled with the domain up, and again
 * every time the domain comes up while the gate is enabled. The state is
 * never read back.
 *
 * The vendor kernel writes a timing setting and enables the GPU performance
 * counters every time it ungates the GPU; that is done here as well because
 * nothing else in mainline owns this register block.
 */

#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include <dt-bindings/clock/mediatek,mt6797-mfgcfg.h>

#define MFG_CG_SET		0x004
#define MFG_CG_CLR		0x008
#define MFG_CG_BG3D		BIT(0)
#define MFG_TIMING		0x01c
#define MFG_TIMING_VAL		0x5
#define MFG_PMU_EN_FIRST	0x3e0
#define MFG_PMU_EN_LAST		0x3f0

struct mt6797_mfg_gate {
	struct clk_hw hw;
	struct notifier_block nb;
	void __iomem *base;
	spinlock_t lock;	/* protects powered and enabled */
	bool powered;
	bool enabled;
};

static void mt6797_mfg_ungate(struct mt6797_mfg_gate *gate)
{
	u32 off;

	writel(MFG_CG_BG3D, gate->base + MFG_CG_CLR);
	writel(readl(gate->base + MFG_TIMING) | MFG_TIMING_VAL,
	       gate->base + MFG_TIMING);
	for (off = MFG_PMU_EN_FIRST; off <= MFG_PMU_EN_LAST; off += 4)
		writel(0xffffffff, gate->base + off);
}

static int mt6797_mfg_enable(struct clk_hw *hw)
{
	struct mt6797_mfg_gate *gate = container_of(hw, struct mt6797_mfg_gate, hw);
	unsigned long flags;

	spin_lock_irqsave(&gate->lock, flags);
	gate->enabled = true;
	if (gate->powered)
		mt6797_mfg_ungate(gate);
	spin_unlock_irqrestore(&gate->lock, flags);

	return 0;
}

static void mt6797_mfg_disable(struct clk_hw *hw)
{
	struct mt6797_mfg_gate *gate = container_of(hw, struct mt6797_mfg_gate, hw);
	unsigned long flags;

	spin_lock_irqsave(&gate->lock, flags);
	gate->enabled = false;
	if (gate->powered)
		writel(MFG_CG_BG3D, gate->base + MFG_CG_SET);
	spin_unlock_irqrestore(&gate->lock, flags);
}

static const struct clk_ops mt6797_mfg_gate_ops = {
	.enable = mt6797_mfg_enable,
	.disable = mt6797_mfg_disable,
};

static int mt6797_mfg_pd_notify(struct notifier_block *nb, unsigned long action,
				void *data)
{
	struct mt6797_mfg_gate *gate = container_of(nb, struct mt6797_mfg_gate, nb);
	unsigned long flags;

	spin_lock_irqsave(&gate->lock, flags);
	switch (action) {
	case GENPD_NOTIFY_ON:
		gate->powered = true;
		if (gate->enabled)
			mt6797_mfg_ungate(gate);
		break;
	case GENPD_NOTIFY_PRE_OFF:
		gate->powered = false;
		break;
	}
	spin_unlock_irqrestore(&gate->lock, flags);

	return NOTIFY_OK;
}

static int clk_mt6797_mfg_probe(struct platform_device *pdev)
{
	static const struct clk_parent_data parent = { .fw_name = "mfg" };
	struct device *dev = &pdev->dev;
	struct clk_hw_onecell_data *clk_data;
	struct clk_init_data init = {};
	struct mt6797_mfg_gate *gate;
	int ret;

	gate = devm_kzalloc(dev, sizeof(*gate), GFP_KERNEL);
	clk_data = devm_kzalloc(dev, struct_size(clk_data, hws, CLK_MFG_NR),
				GFP_KERNEL);
	if (!gate || !clk_data)
		return -ENOMEM;

	gate->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(gate->base))
		return PTR_ERR(gate->base);

	spin_lock_init(&gate->lock);

	/* The domain is up while a device in it probes */
	gate->powered = true;
	gate->nb.notifier_call = mt6797_mfg_pd_notify;
	ret = dev_pm_genpd_add_notifier(dev, &gate->nb);
	if (ret)
		return dev_err_probe(dev, ret, "no power domain notifier\n");

	init.name = "mfg_bg3d";
	init.ops = &mt6797_mfg_gate_ops;
	init.parent_data = &parent;
	init.num_parents = 1;
	init.flags = CLK_SET_RATE_PARENT | CLK_IGNORE_UNUSED;
	gate->hw.init = &init;

	/*
	 * Registered without the device so that the clock core does not hold
	 * the domain up for as long as the gate is prepared.
	 */
	ret = of_clk_hw_register(dev->of_node, &gate->hw);
	if (ret)
		goto err_notifier;

	clk_data->num = CLK_MFG_NR;
	clk_data->hws[CLK_MFG_BG3D] = &gate->hw;
	ret = of_clk_add_hw_provider(dev->of_node, of_clk_hw_onecell_get,
				     clk_data);
	if (ret)
		goto err_clk;

	/* Never resumed: this device does not keep the domain up */
	pm_runtime_get_noresume(dev);
	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_put_sync(dev);

	return 0;

err_clk:
	clk_hw_unregister(&gate->hw);
err_notifier:
	dev_pm_genpd_remove_notifier(dev);
	return ret;
}

static const struct of_device_id clk_mt6797_mfg_of_match[] = {
	{ .compatible = "mediatek,mt6797-mfgcfg" },
	{ }
};

static struct platform_driver clk_mt6797_mfg_drv = {
	.probe = clk_mt6797_mfg_probe,
	.driver = {
		.name = "clk-mt6797-mfg",
		.of_match_table = clk_mt6797_mfg_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(clk_mt6797_mfg_drv);
