/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * MediaTek MT6351 PMIC register addresses (subset in use)
 */

#ifndef __MFD_MT6351_REGISTERS_H__
#define __MFD_MT6351_REGISTERS_H__

#define MT6351_HWCID			0x0200
#define MT6351_SWCID			0x0202

#define MT6351_TOPSTATUS                0x0220
#define MT6351_TOP_RST_MISC             0x02b6
#define MT6351_INT_CON0                 0x02c2
#define MT6351_INT_CON1                 0x02c8
#define MT6351_INT_CON2                 0x02ce
#define MT6351_INT_CON3                 0x02d4
#define MT6351_INT_MISC_CON             0x02da
#define MT6351_INT_STATUS0              0x02e0
#define MT6351_INT_STATUS1              0x02e2
#define MT6351_INT_STATUS2              0x02e4
#define MT6351_INT_STATUS3              0x02e6
#define MT6351_BUCK_VCORE_CON0          0x0600
#define MT6351_BUCK_VGPU_CON0           0x0614
#define MT6351_BUCK_VMODEM_CON0         0x0628
#define MT6351_BUCK_VMD1_CON0           0x063c
#define MT6351_BUCK_VSRAM_MD_CON0       0x0650
#define MT6351_BUCK_VSRAM_PROC_CON0     0x06a0
#define MT6351_LDO_VA18_CON0            0x0a00
#define MT6351_LDO_VTCXO24_CON0         0x0a04
#define MT6351_LDO_VTCXO28_CON0         0x0a08
#define MT6351_LDO_VCN28_CON0           0x0a0c
#define MT6351_LDO_VCAMA_CON0           0x0a12
#define MT6351_LDO_VUSB33_CON0          0x0a16
#define MT6351_LDO_VSIM1_CON0           0x0a1c
#define MT6351_LDO_VSIM2_CON0           0x0a22
#define MT6351_LDO_VEMC_CON0            0x0a28
#define MT6351_LDO_VMCH_CON0            0x0a2e
#define MT6351_LDO_VIO28_CON0           0x0a34
#define MT6351_LDO_VIBR_CON0            0x0a3a
#define MT6351_LDO_VCAMD_CON0           0x0a40
#define MT6351_LDO_VRF18_CON0           0x0a46
#define MT6351_LDO_VIO18_CON0           0x0a4c
#define MT6351_LDO_VCN18_CON0           0x0a52
#define MT6351_LDO_VCAMIO_CON0          0x0a58
#define MT6351_LDO_VSRAM_PROC_CON0      0x0a5e
#define MT6351_LDO_VXO22_CON0           0x0a64
#define MT6351_LDO_VRF12_CON0           0x0a68
#define MT6351_LDO_VA10_CON0            0x0a6e
#define MT6351_LDO_VDRAM_CON0           0x0a74
#define MT6351_LDO_VMIPI_CON0           0x0a7a
#define MT6351_LDO_VGP3_CON0            0x0a80
#define MT6351_LDO_VBIF28_CON0          0x0a86
#define MT6351_LDO_VEFUSE_CON0          0x0a8c
#define MT6351_LDO_VCN33_CON3           0x0a98
#define MT6351_LDO_VCN33_CON4           0x0a9a
#define MT6351_LDO_VLDO28_CON3          0x0aa2
#define MT6351_LDO_VLDO28_CON4          0x0aa4
#define MT6351_LDO_VMC_CON0             0x0aaa
#define MT6351_VXO22_ANA_CON0           0x0ac4
#define MT6351_VTCXO28_ANA_CON0         0x0ac6
#define MT6351_VTCXO24_ANA_CON0         0x0ac8
#define MT6351_VBIF28_ANA_CON0          0x0aca
#define MT6351_VCN28_ANA_CON0           0x0acc
#define MT6351_VMCH_ANA_CON0            0x0ace
#define MT6351_VEMC_ANA_CON0            0x0ad2
#define MT6351_VCAMA_ANA_CON0           0x0ad6
#define MT6351_VCN33_ANA_CON0           0x0ada
#define MT6351_VMC_ANA_CON0             0x0ae2
#define MT6351_VIBR_ANA_CON0            0x0ae6
#define MT6351_VSIM1_ANA_CON0           0x0aee
#define MT6351_VSIM2_ANA_CON0           0x0af2
#define MT6351_VEFUSE_ANA_CON0          0x0af6
#define MT6351_VA18_ANA_CON0            0x0afa
#define MT6351_VGP3_ANA_CON0            0x0afc
#define MT6351_VCAMD_ANA_CON0           0x0b00
#define MT6351_VRF18_ANA_CON0           0x0b08
#define MT6351_VRF12_ANA_CON0           0x0b0c
#define MT6351_VA10_ANA_CON0            0x0b10
#define MT6351_VCAMIO_ANA_CON0          0x0b14
#define MT6351_VCN18_ANA_CON0           0x0b18
#define MT6351_VMIPI_ANA_CON0           0x0b1c
#define MT6351_VDRAM_ANA_CON0           0x0b22

#endif /* __MFD_MT6351_REGISTERS_H__ */
