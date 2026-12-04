/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __PHY_MTK_TPHY_H
#define __PHY_MTK_TPHY_H

/*
 * Submodes for phy_set_mode_ext(phy, PHY_MODE_USB_DEVICE, ...) on a USB2
 * port: hand D+/D- to the PMIC's charger detector and take them back.
 */
#define MTK_TPHY_SUBMODE_CHG_DET_START	1
#define MTK_TPHY_SUBMODE_CHG_DET_END	2

#endif
