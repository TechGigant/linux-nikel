/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_MEDIATEK_MT6797_BIG_CLUSTER_H__
#define __SOC_MEDIATEK_MT6797_BIG_CLUSTER_H__

#ifdef CONFIG_MTK_MT6797_BIG_CLUSTER
int mt6797_big_cluster_pre_cpu_on(unsigned int cpu);
void mt6797_big_cluster_post_cpu_on(unsigned int cpu);
void mt6797_big_cluster_post_cpu_kill(unsigned int cpu);
#else
static inline int mt6797_big_cluster_pre_cpu_on(unsigned int cpu) { return 0; }
static inline void mt6797_big_cluster_post_cpu_on(unsigned int cpu) { }
static inline void mt6797_big_cluster_post_cpu_kill(unsigned int cpu) { }
#endif

#endif
