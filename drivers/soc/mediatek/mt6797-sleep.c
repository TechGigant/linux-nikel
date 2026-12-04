// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: "deep" suspend for MT6797 without the vendor's SPM firmware.
 *
 * The firmware on these devices implements PSCI 0.2 without SYSTEM_SUSPEND,
 * and its CPU_SUSPEND never powers a core down by itself (the vendor kernel
 * relies on SPM microcode for that). What does work is CPU_OFF: the firmware
 * power-gates the core, and the cluster with its last core.
 *
 * So offer a platform suspend whose only job is to make the PM core take the
 * secondary CPUs offline; the boot CPU then waits in WFI for a wake-up
 * interrupt. Compared with s2idle, seven cores and one cluster are really off.
 */

#include <linux/init.h>
#include <linux/export.h>
#include <linux/of.h>
#include <linux/psci.h>
#include <linux/soc/mediatek/mt6797-sleep.h>
#include <linux/suspend.h>

#include <asm/cpuidle.h>
#include <asm/proc-fns.h>

/*
 * Experiments with the SPM firmware live in a test module for now: it can take
 * over the last step. Called with interrupts off and only the boot CPU online.
 */
int (*mt6797_sleep_enter_hook)(void);
EXPORT_SYMBOL_GPL(mt6797_sleep_enter_hook);

/*
 * For the same experiments: the stock kernel's last step is PSCI CPU_SUSPEND
 * with a power-down state, which only works while the SPM firmware runs.
 */
int mt6797_sleep_cpu_suspend(u32 psci_state)
{
	return psci_cpu_suspend_enter(psci_state);
}
EXPORT_SYMBOL_GPL(mt6797_sleep_cpu_suspend);

static int mt6797_suspend_enter(suspend_state_t state)
{
	int (*hook)(void) = READ_ONCE(mt6797_sleep_enter_hook);

	if (hook)
		return hook();

	cpu_do_idle();

	return 0;
}

static const struct platform_suspend_ops mt6797_suspend_ops = {
	.valid = suspend_valid_only_mem,
	.enter = mt6797_suspend_enter,
};

static int __init mt6797_sleep_init(void)
{
	if (of_machine_is_compatible("mediatek,mt6797"))
		suspend_set_ops(&mt6797_suspend_ops);

	return 0;
}
late_initcall(mt6797_sleep_init);
