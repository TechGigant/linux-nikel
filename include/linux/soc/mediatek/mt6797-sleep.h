/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_MEDIATEK_MT6797_SLEEP_H
#define __SOC_MEDIATEK_MT6797_SLEEP_H

/* LOCAL: last step of the MT6797 "deep" suspend, see drivers/soc/mediatek/mt6797-sleep.c */
extern int (*mt6797_sleep_enter_hook)(void);
int mt6797_sleep_cpu_suspend(u32 psci_state);

#endif
