// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: cooling device that takes secondary CPUs offline.
 *
 * For SoCs without a cpufreq driver: each cooling state takes one more CPU
 * offline, highest-numbered online CPU first. CPU 0 is never touched, and
 * only CPUs this driver took offline are brought back.
 */

#include <linux/cpu.h>
#include <linux/cpumask.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/thermal.h>

struct cpu_hp_cooling {
	struct device *dev;
	struct mutex lock;
	unsigned int offlined[NR_CPUS];	/* stack of CPUs we took offline */
	unsigned int num_offlined;
	unsigned long state;
};

static int cpu_hp_get_max_state(struct thermal_cooling_device *cdev,
				unsigned long *state)
{
	*state = nr_cpu_ids - 1;
	return 0;
}

static int cpu_hp_get_cur_state(struct thermal_cooling_device *cdev,
				unsigned long *state)
{
	struct cpu_hp_cooling *hp = cdev->devdata;

	*state = hp->state;
	return 0;
}

static int cpu_hp_set_cur_state(struct thermal_cooling_device *cdev,
				unsigned long state)
{
	struct cpu_hp_cooling *hp = cdev->devdata;
	unsigned int cpu;
	int ret = 0;

	if (state > nr_cpu_ids - 1)
		return -EINVAL;

	mutex_lock(&hp->lock);
	while (hp->num_offlined < state) {
		/* Highest-numbered online secondary CPU, if any is left */
		for (cpu = nr_cpu_ids - 1; cpu > 0; cpu--)
			if (cpu_online(cpu))
				break;
		if (!cpu)
			break;
		ret = remove_cpu(cpu);
		if (ret)
			break;
		dev_warn(hp->dev, "thermal: CPU%u offline\n", cpu);
		hp->offlined[hp->num_offlined++] = cpu;
	}
	while (hp->num_offlined > state) {
		cpu = hp->offlined[hp->num_offlined - 1];
		/* 1: somebody else brought it back already */
		ret = add_cpu(cpu);
		if (ret < 0)
			break;
		ret = 0;
		dev_info(hp->dev, "thermal: CPU%u back online\n", cpu);
		hp->num_offlined--;
	}
	if (!ret)
		hp->state = state;
	mutex_unlock(&hp->lock);

	return ret;
}

static const struct thermal_cooling_device_ops cpu_hp_cooling_ops = {
	.get_max_state = cpu_hp_get_max_state,
	.get_cur_state = cpu_hp_get_cur_state,
	.set_cur_state = cpu_hp_set_cur_state,
};

static int cpu_hp_cooling_probe(struct platform_device *pdev)
{
	struct thermal_cooling_device *cdev;
	struct cpu_hp_cooling *hp;

	hp = devm_kzalloc(&pdev->dev, sizeof(*hp), GFP_KERNEL);
	if (!hp)
		return -ENOMEM;

	hp->dev = &pdev->dev;
	mutex_init(&hp->lock);

	cdev = devm_thermal_of_cooling_device_register(&pdev->dev, 0,
						       "cpu-hotplug", hp,
						       &cpu_hp_cooling_ops);
	if (IS_ERR(cdev))
		return PTR_ERR(cdev);

	dev_info(&pdev->dev, "up to %u secondary CPUs\n", nr_cpu_ids - 1);
	return 0;
}

static const struct of_device_id cpu_hp_cooling_of_match[] = {
	{ .compatible = "local,cpu-hotplug-cooling" },
	{ }
};
MODULE_DEVICE_TABLE(of, cpu_hp_cooling_of_match);

static struct platform_driver cpu_hp_cooling_driver = {
	.driver = {
		.name = "cpu-hotplug-cooling",
		.of_match_table = cpu_hp_cooling_of_match,
	},
	.probe = cpu_hp_cooling_probe,
};
/* After SMP bring-up and the thermal core, so the online mask is final */
static int __init cpu_hp_cooling_init(void)
{
	return platform_driver_register(&cpu_hp_cooling_driver);
}
late_initcall(cpu_hp_cooling_init);

MODULE_DESCRIPTION("CPU hotplug cooling device (local)");
MODULE_LICENSE("GPL");
