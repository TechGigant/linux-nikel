// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: power sequencing for the Cortex-A72 cluster of MT6797.
 *
 * The vendor firmware powers the cluster and its cores on PSCI CPU_ON: PLL at
 * 750 MHz, clock mux, bus protection, per-core switches. It leaves three
 * things to the kernel, which have to be done before the first core of the
 * cluster is started: the external buck, the isolation of the cluster from
 * that buck (with the cluster's reset released), and the cluster SRAM LDO.
 * When the last core goes off the firmware isolates the cluster again, so the
 * whole sequence is repeated every time; the buck is switched off after the
 * firmware has confirmed that the cluster is down.
 *
 * At boot the regulator framework is not there yet when the secondary cores
 * are started, so an early initcall does the same sequence with the buck
 * switched on by three polled register writes on its I2C controller. The A72
 * cores then come up in smp_init() with the others (and are known to the
 * kernel before the CPU features are finalised).
 *
 * Nothing here touches the cluster's clock. The firmware call that sets the
 * big PLL stops the PLL first and does not move the mux away, so it must
 * never be used while a big core runs from it (docs/a72-study.md of the
 * nikel-mainline project): frequency scaling goes through cpufreq.
 */

#define pr_fmt(fmt) "mt6797-big-cluster: " fmt

#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/cpu.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_opp.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/smp.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <linux/soc/mediatek/mt6797-big-cluster.h>

#define BIG_START_HZ			750000000
#define BIG_START_UV_DEFAULT		1000000
#define BIG_SUPPLY_MAX_UV		1200000

#define MT6797_SPM_BASE			0x10006000
#define SPM_MP2_CPUSYS_PWR_CON		0x218
#define  MP2_CPUTOP_PWR_RST_B		BIT(0)
#define SPM_CPU_EXT_BUCK_ISO		0x290
#define  EXT_BUCK_ISO_L			BIT(0)
#define  EXT_BUCK_ISO_B			BIT(1)

#define MT6797_TOPRGU_BASE		0x10007000
#define WDT_SWSYSRST			0x018
#define  WDT_SWSYSRST_KEY		0x88000000
#define  WDT_SWSYSRST_PWRAP_SPI_CTL	BIT(11)

#define MT6797_MCUMIXED_BASE		0x1001a000
#define ARMPLLDIV_MUXSEL		0x270
#define ARMPLLDIV_CKDIV			0x274

#define MT6797_MCUCFG_BASE		0x10220000
#define MCUCFG_BIG_PLL_CON0		0x24a0

/*
 * Early path only: the buck (DA9214 at 0x68, buck B) on the I2C controller at
 * 0x1100e000, polled, FIFO mode. Register values as the regulator driver
 * leaves them with the buck on at 1.0 V.
 */
#define MT6797_INFRACFG_BASE		0x10001000
#define INFRA_PDN2_CLR			0x0ac
#define  INFRA_PDN2_I2C_APPM		BIT(1)

#define MT6797_I2C_APPM_BASE		0x1100e000
#define I2C_DATA_PORT			0x00
#define I2C_SLAVE_ADDR			0x04
#define I2C_INTR_MASK			0x08
#define I2C_INTR_STAT			0x0c
#define  I2C_INTR_DONE			BIT(0)
#define  I2C_INTR_ERRS			(BIT(1) | BIT(2))
#define I2C_CONTROL			0x10
#define  I2C_CONTROL_EARLY		(BIT(3) | BIT(5))	/* clock extension, ack check */
#define I2C_TRANSFER_LEN		0x14
#define I2C_TRANSAC_LEN			0x18
#define I2C_DELAY_LEN			0x1c
#define I2C_TIMING			0x20
#define  I2C_TIMING_SLOWEST		0x073f	/* 15 kHz from 156 MHz, slower from less */
#define I2C_START			0x24
#define I2C_EXT_CONF			0x28
#define I2C_FIFO_ADDR_CLR		0x38
#define I2C_IO_CONFIG			0x40
#define I2C_HS				0x48
#define I2C_SOFTRESET			0x50
#define I2C_DCM_EN			0x54

#define DA9214_ADDR			0x68
#define DA9214_PAGE_CON			0x00
#define DA9214_BUCKB_CONT		0x5e
#define  DA9214_BUCK_EN			BIT(0)
#define DA9214_VBUCKB_A			0xd9
#define DA9214_VBUCKB_B			0xda
#define  DA9214_VBUCK_1000MV		0x46

/* SiP calls of the vendor firmware */
#define MTK_SIP_BIGIDVFS_SRAMLDO_SET	0xC20003BF	/* mV * 100 */


#define MPIDR_CLUSTER(mpidr)		(((mpidr) >> 8) & 0xff)
#define MT6797_BIG_CLUSTER		2

static struct {
	struct device *dev;
	struct regulator *supply;
	void __iomem *spm;
	void __iomem *toprgu;
	void __iomem *mcumixed;
	void __iomem *mcucfg;
	struct clk *cpu_clk;	/* the cluster's mux */
	struct clk *pll_clk;
	bool supply_on;
	bool early_on;		/* the buck was switched on without the regulator */
	bool need_clk_sync;
} big;
static DEFINE_MUTEX(big_lock);

/*
 * If the early path did not bring the cores up with the others, bring them up
 * once this driver is ready, unless told not to
 * (mt6797_big_cluster.auto_online=0, which keeps the early path off too).
 */
static bool auto_online = true;
module_param(auto_online, bool, 0444);

static bool cpu_is_big(unsigned int cpu);

static void big_online_work_fn(struct work_struct *work)
{
	unsigned int cpu;

	for_each_present_cpu(cpu) {
		if (cpu_is_big(cpu) && !cpu_online(cpu) && add_cpu(cpu))
			pr_warn("mt6797-big-cluster: CPU%u did not come up\n", cpu);
	}
}
static DECLARE_DELAYED_WORK(big_online_work, big_online_work_fn);

static bool cpu_is_big(unsigned int cpu)
{
	return MPIDR_CLUSTER(cpu_logical_map(cpu)) == MT6797_BIG_CLUSTER;
}

static void big_sip(unsigned long fn, unsigned long arg)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, arg, 0, 0, 0, 0, 0, 0, &res);
	pr_info("SiP 0x%lx(%lu) -> 0x%lx\n", fn, arg, res.a0);
}

static void big_dump(const char *when)
{
	pr_info("%s: SPM[0]=0x%x MP2_PWR=0x%x EXT_BUCK_ISO=0x%x PWR_STA=0x%x/0x%x SWSYSRST=0x%x WDT_MODE=0x%x MUXSEL=0x%x CKDIV=0x%x supply=%d uV en=%d\n",
		when, readl(big.spm), readl(big.spm + SPM_MP2_CPUSYS_PWR_CON),
		readl(big.spm + SPM_CPU_EXT_BUCK_ISO),
		readl(big.spm + 0x180), readl(big.spm + 0x184),
		readl(big.toprgu + WDT_SWSYSRST), readl(big.toprgu),
		readl(big.mcumixed + ARMPLLDIV_MUXSEL),
		readl(big.mcumixed + ARMPLLDIV_CKDIV),
		big.supply ? regulator_get_voltage(big.supply) : -1,
		big.supply ? regulator_is_enabled(big.supply) : -1);
}

static bool big_cluster_powered(void)
{
	return (readl(big.spm + SPM_MP2_CPUSYS_PWR_CON) & MP2_CPUTOP_PWR_RST_B) &&
	       !(readl(big.spm + SPM_CPU_EXT_BUCK_ISO) & EXT_BUCK_ISO_B);
}

static int big_early_i2c_write(void __iomem *i2c, u8 reg, u8 val)
{
	unsigned int stat = 0, tries;

	writew(I2C_CONTROL_EARLY, i2c + I2C_CONTROL);
	writew(0x8001, i2c + I2C_EXT_CONF);
	writew(I2C_TIMING_SLOWEST, i2c + I2C_TIMING);
	writew(0, i2c + I2C_HS);
	writew(2, i2c + I2C_DELAY_LEN);
	writew(3, i2c + I2C_IO_CONFIG);
	writew(DA9214_ADDR << 1, i2c + I2C_SLAVE_ADDR);
	writew(I2C_INTR_DONE | I2C_INTR_ERRS, i2c + I2C_INTR_STAT);
	writew(1, i2c + I2C_FIFO_ADDR_CLR);
	writew(0, i2c + I2C_INTR_MASK);
	writew(2, i2c + I2C_TRANSFER_LEN);
	writew(1, i2c + I2C_TRANSAC_LEN);
	writew(reg, i2c + I2C_DATA_PORT);
	writew(val, i2c + I2C_DATA_PORT);
	writew(1, i2c + I2C_START);

	for (tries = 0; tries < 500; tries++) {
		udelay(100);
		stat = readw(i2c + I2C_INTR_STAT);
		if (stat & (I2C_INTR_DONE | I2C_INTR_ERRS))
			break;
	}
	writew(I2C_INTR_DONE | I2C_INTR_ERRS, i2c + I2C_INTR_STAT);
	if (!(stat & I2C_INTR_DONE) || (stat & I2C_INTR_ERRS)) {
		pr_warn("early write of buck register 0x%02x failed (status 0x%x)\n",
			reg, stat);
		return (stat & I2C_INTR_ERRS) ? -ENXIO : -ETIMEDOUT;
	}
	return 0;
}

/* Buck B on at 1.0 V, before there is an I2C or a regulator driver */
static int big_early_buck_on(void)
{
	void __iomem *infra = ioremap(MT6797_INFRACFG_BASE, 0x1000);
	void __iomem *i2c = ioremap(MT6797_I2C_APPM_BASE, 0x1000);
	int ret = -ENOMEM;

	if (!infra || !i2c)
		goto out;

	writel(INFRA_PDN2_I2C_APPM, infra + INFRA_PDN2_CLR);
	writew(1, i2c + I2C_SOFTRESET);
	writew(0, i2c + I2C_DCM_EN);

	ret = big_early_i2c_write(i2c, DA9214_PAGE_CON, 0);
	if (!ret)
		ret = big_early_i2c_write(i2c, DA9214_VBUCKB_A, DA9214_VBUCK_1000MV);
	if (!ret)
		ret = big_early_i2c_write(i2c, DA9214_VBUCKB_B, DA9214_VBUCK_1000MV);
	if (!ret)
		ret = big_early_i2c_write(i2c, DA9214_BUCKB_CONT, DA9214_BUCK_EN);

	/* The I2C driver starts from a reset controller */
	writew(1, i2c + I2C_SOFTRESET);
out:
	if (i2c)
		iounmap(i2c);
	if (infra)
		iounmap(infra);
	return ret;
}

/*
 * The firmware starts the cluster at 750 MHz, whatever cpufreq asked for
 * last: keep the supply at that operating point's voltage or above.
 */
static void big_supply_floor(void)
{
	unsigned long freq = BIG_START_HZ;
	int uV = BIG_START_UV_DEFAULT;
	struct dev_pm_opp *opp;
	struct device *dev;
	unsigned int cpu;

	for_each_possible_cpu(cpu) {
		if (!cpu_is_big(cpu))
			continue;
		dev = get_cpu_device(cpu);
		opp = dev ? dev_pm_opp_find_freq_ceil(dev, &freq) : ERR_PTR(-ENODEV);
		if (!IS_ERR(opp)) {
			uV = dev_pm_opp_get_voltage(opp);
			dev_pm_opp_put(opp);
		}
		break;
	}
	if (regulator_set_voltage(big.supply, uV, BIG_SUPPLY_MAX_UV))
		pr_warn("cannot hold the cluster supply at %d uV\n", uV);
}

static int big_supply_enable(void)
{
	if (big.supply_on || big.early_on)
		return 0;
	big_supply_floor();
	return regulator_enable(big.supply);
}

/* @early: from the early initcall, with the buck over polled I2C */
static int big_power_cluster(bool early)
{
	u32 val;
	int ret, sram_mv = 1100;

	big_dump("before");

	val = readl(big.spm + SPM_MP2_CPUSYS_PWR_CON);
	writel(val | MP2_CPUTOP_PWR_RST_B, big.spm + SPM_MP2_CPUSYS_PWR_CON);
	/* The vendor kernel reads the PLL control once at this point */
	readl(big.mcucfg + MCUCFG_BIG_PLL_CON0);

	/* Latch the reset of the logic that talks to the buck */
	val = readl(big.toprgu + WDT_SWSYSRST);
	writel(val | WDT_SWSYSRST_PWRAP_SPI_CTL | WDT_SWSYSRST_KEY,
	       big.toprgu + WDT_SWSYSRST);

	ret = early ? big_early_buck_on() : big_supply_enable();
	if (ret) {
		pr_err("cannot enable the cluster supply: %d\n", ret);
		val = readl(big.toprgu + WDT_SWSYSRST);
		writel((val & ~WDT_SWSYSRST_PWRAP_SPI_CTL) | WDT_SWSYSRST_KEY,
		       big.toprgu + WDT_SWSYSRST);
		if (early) {
			val = readl(big.spm + SPM_MP2_CPUSYS_PWR_CON);
			writel(val & ~MP2_CPUTOP_PWR_RST_B,
			       big.spm + SPM_MP2_CPUSYS_PWR_CON);
		}
		return ret;
	}
	if (early)
		big.early_on = true;
	else
		big.supply_on = true;
	big.need_clk_sync = true;
	udelay(early ? 3000 : 1000);

	val = readl(big.spm + SPM_CPU_EXT_BUCK_ISO);
	writel(val & ~(EXT_BUCK_ISO_L | EXT_BUCK_ISO_B),
	       big.spm + SPM_CPU_EXT_BUCK_ISO);

	val = readl(big.toprgu + WDT_SWSYSRST);
	writel((val & ~WDT_SWSYSRST_PWRAP_SPI_CTL) | WDT_SWSYSRST_KEY,
	       big.toprgu + WDT_SWSYSRST);

	/*
	 * SRAM at least 100 mV above the supply, 1.0 to 1.2 V. The supply is
	 * at the start frequency's voltage unless cpufreq left a higher
	 * request from the last time the cluster ran.
	 */
	if (!early)
		sram_mv = clamp(regulator_get_voltage(big.supply) / 1000 + 100,
				1100, 1200);
	udelay(240);
	big_sip(MTK_SIP_BIGIDVFS_SRAMLDO_SET, sram_mv * 100);
	udelay(240);
	big_dump("after");

	return 0;
}

int mt6797_big_cluster_pre_cpu_on(unsigned int cpu)
{
	int ret = 0;

	if (!cpu_is_big(cpu))
		return 0;

	mutex_lock(&big_lock);
	if (!big.spm) {
		ret = -ENODEV;
		goto out;
	}
	/* Still up for the other core? The firmware undoes both on cluster-off */
	if (big_cluster_powered())
		goto out;
	if (!big.dev) {
		pr_err("not probed, refusing to boot CPU%u\n", cpu);
		ret = -ENODEV;
		goto out;
	}

	pr_info("powering the A72 cluster for CPU%u\n", cpu);
	ret = big_power_cluster(false);
out:
	mutex_unlock(&big_lock);
	return ret;
}

/*
 * The firmware has just powered the cluster: PLL at 750 MHz, mux on the PLL.
 * The clock framework still has the mux where the kernel last saw it (26 MHz,
 * which is where the firmware parks it when the cluster goes off).
 */
void mt6797_big_cluster_post_cpu_on(unsigned int cpu)
{
	if (!cpu_is_big(cpu))
		return;

	mutex_lock(&big_lock);
	if (big.dev && big.need_clk_sync) {
		int ret = clk_set_parent(big.cpu_clk, big.pll_clk);

		if (ret)
			dev_err(big.dev, "cannot resync the cluster clock: %d\n", ret);
		big.need_clk_sync = false;
	}
	mutex_unlock(&big_lock);
}

/* Called once the firmware reports the core as off */
void mt6797_big_cluster_post_cpu_kill(unsigned int cpu)
{
	if (!cpu_is_big(cpu))
		return;

	mutex_lock(&big_lock);
	/*
	 * While suspending (the secondary CPUs are taken down with tasks
	 * frozen) the buck's bus is already down: leave the supply on then,
	 * bringing the cluster back needs no bus either.
	 */
	if (big.dev && big.supply_on && !big.early_on &&
	    system_state == SYSTEM_RUNNING && !cpuhp_tasks_frozen &&
	    !(readl(big.spm + SPM_MP2_CPUSYS_PWR_CON) & MP2_CPUTOP_PWR_RST_B)) {
		/* The firmware has taken the whole cluster down */
		regulator_disable(big.supply);
		big.supply_on = false;
		big_dump("cluster off");
	}
	mutex_unlock(&big_lock);
}

/*
 * DEBUG: the vendor firmware keeps its log in RAM outside the kernel's memory
 * map (address and size from the preloader log). What a previous boot wrote
 * beyond the current write position survives a reset, so a snapshot taken at
 * probe shows what the firmware said just before a crash.
 */
#define MT6797_ATF_LOG_PHYS	0xb9fa0000
#define MT6797_ATF_LOG_SIZE	0x40000

static struct debugfs_blob_wrapper atf_log_live, atf_log_boot;

static void mt6797_atf_log_debugfs(void)
{
	void __iomem *log = ioremap(MT6797_ATF_LOG_PHYS, MT6797_ATF_LOG_SIZE);
	struct dentry *dir;
	void *snap;

	if (!log)
		return;

	snap = vmalloc(MT6797_ATF_LOG_SIZE);
	if (snap) {
		memcpy_fromio(snap, log, MT6797_ATF_LOG_SIZE);
		atf_log_boot.data = snap;
		atf_log_boot.size = MT6797_ATF_LOG_SIZE;
	}
	atf_log_live.data = (void __force *)log;
	atf_log_live.size = MT6797_ATF_LOG_SIZE;

	dir = debugfs_create_dir("mt6797-atf-log", NULL);
	debugfs_create_blob("live", 0400, dir, &atf_log_live);
	if (snap)
		debugfs_create_blob("at-boot", 0400, dir, &atf_log_boot);
}

static int big_map(void)
{
	if (!big.spm)
		big.spm = ioremap(MT6797_SPM_BASE, 0x1000);
	if (!big.toprgu)
		big.toprgu = ioremap(MT6797_TOPRGU_BASE, 0x100);
	if (!big.mcumixed)
		big.mcumixed = ioremap(MT6797_MCUMIXED_BASE, 0x1000);
	if (!big.mcucfg)
		big.mcucfg = ioremap(MT6797_MCUCFG_BASE, 0x3000);

	return big.spm && big.toprgu && big.mcumixed && big.mcucfg ? 0 : -ENOMEM;
}

/*
 * Before smp_init(): power the cluster if the A72 cores are going to be
 * started there (not held back with maxcpus=8, the firmware present).
 */
static int __init mt6797_big_cluster_early(void)
{
	unsigned int cpu, first_big = nr_cpu_ids;

	if (!of_machine_is_compatible("mediatek,mt6797") || !auto_online)
		return 0;

	for_each_possible_cpu(cpu) {
		if (cpu_is_big(cpu)) {
			first_big = cpu;
			break;
		}
	}
	if (first_big >= setup_max_cpus)
		return 0;

	mutex_lock(&big_lock);
	if (!big_map() && !big_cluster_powered()) {
		pr_info("powering the A72 cluster before the secondary CPUs start\n");
		big_power_cluster(true);
	}
	mutex_unlock(&big_lock);

	return 0;
}
early_initcall(mt6797_big_cluster_early);

/*
 * A big core that is online when the system suspends is taken down with the
 * bus of the buck already asleep, and the supply stays on: 14 mA. So take the
 * pair offline before, while the supply can still follow.
 */
static struct cpumask big_suspended;

static void big_resume_work_fn(struct work_struct *work)
{
	unsigned int cpu;

	for_each_cpu(cpu, &big_suspended)
		add_cpu(cpu);
	cpumask_clear(&big_suspended);
}

static DECLARE_DELAYED_WORK(big_resume_work, big_resume_work_fn);

static int big_pm_notify(struct notifier_block *nb, unsigned long event, void *unused)
{
	unsigned int cpu;

	switch (event) {
	case PM_SUSPEND_PREPARE:
		flush_delayed_work(&big_resume_work);
		for_each_possible_cpu(cpu)
			if (cpu_is_big(cpu) && cpu_online(cpu) && !remove_cpu(cpu))
				cpumask_set_cpu(cpu, &big_suspended);
		break;
	case PM_POST_SUSPEND:
		/* CPU hotplug is still disabled here: once the chain is through */
		schedule_delayed_work(&big_resume_work, HZ / 10);
		break;
	}
	return NOTIFY_OK;
}

/* Before the notifier of kernel/cpu.c, which disables CPU hotplug for the suspend */
static struct notifier_block big_pm_nb = {
	.notifier_call = big_pm_notify,
	.priority = 1,
};

static int mt6797_big_cluster_probe(struct platform_device *pdev)
{
	struct regulator *supply;
	int ret;

	supply = devm_regulator_get(&pdev->dev, "big");
	if (IS_ERR(supply))
		return dev_err_probe(&pdev->dev, PTR_ERR(supply),
				     "no cluster supply\n");

	big.cpu_clk = devm_clk_get(&pdev->dev, "cpu");
	if (IS_ERR(big.cpu_clk))
		return dev_err_probe(&pdev->dev, PTR_ERR(big.cpu_clk), "no cpu clock\n");
	big.pll_clk = devm_clk_get(&pdev->dev, "pll");
	if (IS_ERR(big.pll_clk))
		return dev_err_probe(&pdev->dev, PTR_ERR(big.pll_clk), "no pll clock\n");

	mutex_lock(&big_lock);
	ret = big_map();
	if (!ret) {
		big.supply = supply;
		/*
		 * Switched on by the early initcall: take the regulator's
		 * enable count over, so that it is ours to switch off.
		 */
		if (big.early_on) {
			ret = regulator_enable(supply);
			if (!ret) {
				big.early_on = false;
				big.supply_on = true;
			}
		}
		if (!ret && big.need_clk_sync && big_cluster_powered()) {
			clk_set_parent(big.cpu_clk, big.pll_clk);
			big.need_clk_sync = false;
		}
	}
	if (!ret)
		big.dev = &pdev->dev;
	mutex_unlock(&big_lock);

	if (ret)
		return ret;

	mt6797_atf_log_debugfs();

	register_pm_notifier(&big_pm_nb);
	if (auto_online)
		schedule_delayed_work(&big_online_work, 2 * HZ);

	dev_info(&pdev->dev, "A72 cluster supply at %d uV, MUXSEL 0x%x\n",
		 regulator_get_voltage(supply),
		 readl(big.mcumixed + ARMPLLDIV_MUXSEL));
	return 0;
}

static const struct of_device_id mt6797_big_cluster_of_match[] = {
	{ .compatible = "local,mt6797-big-cluster" },
	{ }
};

static struct platform_driver mt6797_big_cluster_driver = {
	.driver = {
		.name = "mt6797-big-cluster",
		.of_match_table = mt6797_big_cluster_of_match,
		.suppress_bind_attrs = true,
	},
	.probe = mt6797_big_cluster_probe,
};
builtin_platform_driver(mt6797_big_cluster_driver);
