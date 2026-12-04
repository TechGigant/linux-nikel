// SPDX-License-Identifier: GPL-2.0
/*
 * Based on pinctrl-mt6765.c
 *
 * Copyright (C) 2018 MediaTek Inc.
 *
 * Author: ZH Chen <zh.chen@mediatek.com>
 *
 * Copyright (C) Manivannan Sadhasivam <manivannan.sadhasivam@linaro.org>
 *
 */

#include "pinctrl-mtk-mt6797.h"
#include "pinctrl-paris.h"

/*
 * MT6797 have multiple bases to program pin configuration listed as the below:
 * gpio:0x10005000, iocfg[l]:0x10002000, iocfg[b]:0x10002400,
 * iocfg[r]:0x10002800, iocfg[t]:0x10002C00.
 * _i_base could be used to indicate what base the pin should be mapped into.
 */

static const struct mtk_pin_field_calc mt6797_pin_mode_range[] = {
	PIN_FIELD(0, 261, 0x300, 0x10, 0, 4),
};

static const struct mtk_pin_field_calc mt6797_pin_dir_range[] = {
	PIN_FIELD(0, 261, 0x0, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_di_range[] = {
	PIN_FIELD(0, 261, 0x200, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_do_range[] = {
	PIN_FIELD(0, 261, 0x100, 0x10, 0, 1),
};

/*
 * Pin configuration lives in the four IOCFG blocks. The tables below were
 * generated from the per-pin register description of the vendor kernel.
 * Pins with a PUPD/R0/R1 field (keypad, MSDC0, MSDC1, SIM) are left out of
 * the PU/PD tables on purpose, so that the PUPD scheme is used for them.
 * Drive strength is the raw register value.
 */
#define PIN_FIELD_BASE(_s_pin, _e_pin, _i_base, _s_addr, _x_addrs, _s_bit, _x_bits)	\
	PIN_FIELD_CALC(_s_pin, _e_pin, _i_base, _s_addr, _x_addrs, _s_bit,	\
		       _x_bits, 32, 0)

#define PINS_FIELD_BASE(_s_pin, _e_pin, _i_base, _s_addr, _x_addrs, _s_bit, _x_bits)	\
	PIN_FIELD_CALC(_s_pin, _e_pin, _i_base, _s_addr, _x_addrs, _s_bit,	\
		      _x_bits, 32, 1)

static const struct mtk_pin_field_calc mt6797_pin_ies_range[] = {
	PIN_FIELD_BASE(28, 36, 1, 0x000, 0x10, 0, 1),
	PIN_FIELD_BASE(37, 37, 2, 0x000, 0x10, 1, 1),
	PIN_FIELD_BASE(38, 38, 2, 0x000, 0x10, 0, 1),
	PIN_FIELD_BASE(39, 54, 1, 0x000, 0x10, 12, 1),
	PIN_FIELD_BASE(55, 56, 3, 0x010, 0x10, 0, 1),
	PIN_FIELD_BASE(57, 60, 2, 0x000, 0x10, 8, 1),
	PIN_FIELD_BASE(61, 68, 3, 0x010, 0x10, 8, 1),
	PIN_FIELD_BASE(69, 73, 2, 0x010, 0x10, 12, 1),
	PIN_FIELD_BASE(74, 75, 1, 0x010, 0x10, 7, 1),
	PIN_FIELD_BASE(76, 76, 1, 0x010, 0x10, 16, 1),
	PIN_FIELD_BASE(77, 77, 1, 0x010, 0x10, 18, 1),
	PIN_FIELD_BASE(78, 78, 1, 0x010, 0x10, 17, 1),
	PIN_FIELD_BASE(79, 79, 1, 0x010, 0x10, 19, 1),
	PIN_FIELD_BASE(80, 80, 1, 0x010, 0x10, 22, 1),
	PIN_FIELD_BASE(81, 81, 1, 0x010, 0x10, 21, 1),
	PIN_FIELD_BASE(82, 82, 1, 0x010, 0x10, 20, 1),
	PIN_FIELD_BASE(83, 84, 1, 0x010, 0x10, 23, 1),
	PIN_FIELD_BASE(85, 86, 3, 0x010, 0x10, 16, 1),
	PIN_FIELD_BASE(87, 93, 2, 0x000, 0x10, 25, 1),
	PIN_FIELD_BASE(94, 94, 3, 0x000, 0x10, 27, 1),
	PIN_FIELD_BASE(95, 95, 1, 0x010, 0x10, 6, 1),
	PIN_FIELD_BASE(96, 96, 1, 0x010, 0x10, 5, 1),
	PIN_FIELD_BASE(97, 98, 1, 0x000, 0x10, 10, 1),
	PIN_FIELD_BASE(99, 103, 3, 0x000, 0x10, 20, 1),
	PIN_FIELD_BASE(105, 105, 3, 0x000, 0x10, 26, 1),
	PIN_FIELD_BASE(106, 111, 2, 0x000, 0x10, 2, 1),
	PIN_FIELD_BASE(112, 112, 2, 0x020, 0x10, 20, 1),
	PIN_FIELD_BASE(113, 113, 2, 0x020, 0x10, 24, 1),
	PIN_FIELD_BASE(114, 125, 2, 0x020, 0x10, 0, 1),
	PIN_FIELD_BASE(126, 128, 2, 0x020, 0x10, 17, 1),
	PIN_FIELD_BASE(129, 134, 2, 0x020, 0x10, 25, 1),
	PIN_FIELD_BASE(135, 141, 1, 0x010, 0x10, 9, 1),
	PIN_FIELD_BASE(142, 150, 3, 0x000, 0x10, 11, 1),
	PIN_FIELD_BASE(151, 154, 3, 0x010, 0x10, 2, 1),
	PIN_FIELD_BASE(155, 157, 2, 0x020, 0x10, 21, 1),
	PIN_FIELD_BASE(178, 181, 4, 0x000, 0x10, 6, 1),
	PIN_FIELD_BASE(183, 187, 4, 0x000, 0x10, 18, 1),
	PIN_FIELD_BASE(188, 191, 4, 0x000, 0x10, 14, 1),
	PIN_FIELD_BASE(192, 192, 4, 0x010, 0x10, 19, 1),
	PIN_FIELD_BASE(193, 193, 4, 0x010, 0x10, 18, 1),
	PIN_FIELD_BASE(194, 194, 4, 0x010, 0x10, 17, 1),
	PIN_FIELD_BASE(195, 195, 4, 0x010, 0x10, 16, 1),
	PIN_FIELD_BASE(196, 196, 4, 0x010, 0x10, 15, 1),
	PIN_FIELD_BASE(197, 197, 4, 0x010, 0x10, 14, 1),
	PIN_FIELD_BASE(198, 198, 4, 0x010, 0x10, 13, 1),
	PIN_FIELD_BASE(199, 199, 4, 0x010, 0x10, 12, 1),
	PIN_FIELD_BASE(200, 200, 4, 0x010, 0x10, 11, 1),
	PIN_FIELD_BASE(201, 201, 4, 0x010, 0x10, 10, 1),
	PIN_FIELD_BASE(202, 202, 4, 0x010, 0x10, 9, 1),
	PIN_FIELD_BASE(203, 203, 4, 0x010, 0x10, 8, 1),
	PIN_FIELD_BASE(204, 204, 4, 0x010, 0x10, 7, 1),
	PIN_FIELD_BASE(205, 205, 4, 0x010, 0x10, 6, 1),
	PIN_FIELD_BASE(206, 206, 4, 0x010, 0x10, 5, 1),
	PIN_FIELD_BASE(207, 207, 4, 0x010, 0x10, 4, 1),
	PIN_FIELD_BASE(208, 208, 4, 0x010, 0x10, 3, 1),
	PIN_FIELD_BASE(209, 209, 4, 0x010, 0x10, 2, 1),
	PIN_FIELD_BASE(210, 210, 4, 0x010, 0x10, 1, 1),
	PIN_FIELD_BASE(211, 211, 4, 0x010, 0x10, 0, 1),
	PIN_FIELD_BASE(212, 215, 4, 0x010, 0x10, 20, 1),
	PIN_FIELD_BASE(216, 219, 4, 0x000, 0x10, 10, 1),
	PIN_FIELD_BASE(232, 233, 3, 0x010, 0x10, 6, 1),
	PIN_FIELD_BASE(234, 245, 2, 0x010, 0x10, 0, 1),
	PIN_FIELD_BASE(246, 249, 2, 0x020, 0x10, 12, 1),
	PIN_FIELD_BASE(250, 253, 2, 0x010, 0x10, 17, 1),
	PIN_FIELD_BASE(254, 254, 2, 0x020, 0x10, 16, 1),
	PIN_FIELD_BASE(255, 256, 2, 0x010, 0x10, 21, 1),
	PIN_FIELD_BASE(257, 261, 1, 0x010, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_smt_range[] = {
	PINS_FIELD_BASE(28, 29, 1, 0x040, 0x10, 0, 1),
	PINS_FIELD_BASE(30, 31, 1, 0x040, 0x10, 1, 1),
	PINS_FIELD_BASE(32, 33, 1, 0x040, 0x10, 2, 1),
	PIN_FIELD_BASE(34, 35, 1, 0x040, 0x10, 3, 1),
	PIN_FIELD_BASE(36, 36, 1, 0x040, 0x10, 4, 1),
	PINS_FIELD_BASE(37, 38, 2, 0x050, 0x10, 0, 1),
	PINS_FIELD_BASE(39, 42, 1, 0x040, 0x10, 6, 1),
	PINS_FIELD_BASE(43, 46, 1, 0x040, 0x10, 7, 1),
	PINS_FIELD_BASE(47, 50, 1, 0x040, 0x10, 8, 1),
	PIN_FIELD_BASE(51, 52, 1, 0x040, 0x10, 9, 1),
	PINS_FIELD_BASE(53, 54, 1, 0x040, 0x10, 9, 1),
	PINS_FIELD_BASE(55, 56, 3, 0x030, 0x10, 13, 1),
	PIN_FIELD_BASE(57, 59, 2, 0x050, 0x10, 3, 1),
	PIN_FIELD_BASE(60, 60, 2, 0x050, 0x10, 5, 1),
	PINS_FIELD_BASE(61, 64, 3, 0x030, 0x10, 26, 1),
	PINS_FIELD_BASE(65, 68, 3, 0x030, 0x10, 27, 1),
	PIN_FIELD_BASE(69, 72, 2, 0x060, 0x10, 7, 1),
	PIN_FIELD_BASE(73, 73, 2, 0x060, 0x10, 10, 1),
	PINS_FIELD_BASE(74, 75, 1, 0x040, 0x10, 15, 1),
	PINS_FIELD_BASE(76, 77, 1, 0x050, 0x10, 0, 1),
	PIN_FIELD_BASE(78, 79, 1, 0x050, 0x10, 1, 1),
	PINS_FIELD_BASE(80, 82, 1, 0x050, 0x10, 2, 1),
	PIN_FIELD_BASE(83, 84, 1, 0x050, 0x10, 3, 1),
	PINS_FIELD_BASE(85, 86, 3, 0x030, 0x10, 28, 1),
	PINS_FIELD_BASE(87, 88, 2, 0x050, 0x10, 8, 1),
	PINS_FIELD_BASE(89, 93, 2, 0x050, 0x10, 9, 1),
	PIN_FIELD_BASE(94, 94, 3, 0x030, 0x10, 23, 1),
	PINS_FIELD_BASE(95, 96, 1, 0x040, 0x10, 14, 1),
	PINS_FIELD_BASE(97, 98, 1, 0x040, 0x10, 5, 1),
	PIN_FIELD_BASE(99, 103, 3, 0x030, 0x10, 16, 1),
	PIN_FIELD_BASE(105, 105, 3, 0x030, 0x10, 22, 1),
	PINS_FIELD_BASE(106, 108, 2, 0x050, 0x10, 1, 1),
	PINS_FIELD_BASE(109, 111, 2, 0x050, 0x10, 2, 1),
	PIN_FIELD_BASE(112, 112, 2, 0x060, 0x10, 13, 1),
	PIN_FIELD_BASE(113, 113, 2, 0x060, 0x10, 16, 1),
	PINS_FIELD_BASE(114, 117, 2, 0x060, 0x10, 0, 1),
	PINS_FIELD_BASE(118, 121, 2, 0x060, 0x10, 1, 1),
	PIN_FIELD_BASE(122, 123, 2, 0x060, 0x10, 2, 1),
	PINS_FIELD_BASE(124, 125, 2, 0x060, 0x10, 2, 1),
	PIN_FIELD_BASE(126, 127, 2, 0x060, 0x10, 11, 1),
	PIN_FIELD_BASE(128, 128, 2, 0x060, 0x10, 12, 1),
	PIN_FIELD_BASE(129, 130, 3, 0x030, 0x10, 0, 1),
	PINS_FIELD_BASE(131, 133, 3, 0x030, 0x10, 1, 1),
	PIN_FIELD_BASE(134, 134, 3, 0x030, 0x10, 2, 1),
	PIN_FIELD_BASE(135, 138, 1, 0x040, 0x10, 16, 1),
	PINS_FIELD_BASE(139, 141, 1, 0x040, 0x10, 19, 1),
	PINS_FIELD_BASE(142, 143, 3, 0x030, 0x10, 7, 1),
	PIN_FIELD_BASE(144, 144, 3, 0x030, 0x10, 8, 1),
	PIN_FIELD_BASE(145, 145, 3, 0x030, 0x10, 7, 1),
	PIN_FIELD_BASE(146, 147, 3, 0x030, 0x10, 9, 1),
	PIN_FIELD_BASE(148, 150, 3, 0x030, 0x10, 10, 1),
	PINS_FIELD_BASE(151, 152, 3, 0x030, 0x10, 14, 1),
	PINS_FIELD_BASE(153, 154, 3, 0x030, 0x10, 15, 1),
	PIN_FIELD_BASE(155, 156, 2, 0x060, 0x10, 14, 1),
	PIN_FIELD_BASE(157, 157, 2, 0x060, 0x10, 15, 1),
	PIN_FIELD_BASE(178, 181, 4, 0x030, 0x10, 0, 1),
	PIN_FIELD_BASE(183, 185, 4, 0x030, 0x10, 19, 1),
	PINS_FIELD_BASE(186, 187, 4, 0x030, 0x10, 21, 1),
	PIN_FIELD_BASE(188, 191, 4, 0x030, 0x10, 15, 1),
	PINS_FIELD_BASE(192, 195, 4, 0x030, 0x10, 9, 1),
	PINS_FIELD_BASE(196, 199, 4, 0x030, 0x10, 8, 1),
	PINS_FIELD_BASE(200, 203, 4, 0x030, 0x10, 7, 1),
	PINS_FIELD_BASE(204, 205, 4, 0x030, 0x10, 6, 1),
	PINS_FIELD_BASE(206, 210, 4, 0x030, 0x10, 5, 1),
	PIN_FIELD_BASE(211, 211, 4, 0x030, 0x10, 4, 1),
	PINS_FIELD_BASE(212, 215, 4, 0x030, 0x10, 10, 1),
	PIN_FIELD_BASE(216, 219, 4, 0x030, 0x10, 11, 1),
	PINS_FIELD_BASE(232, 233, 3, 0x030, 0x10, 24, 1),
	PIN_FIELD_BASE(234, 236, 2, 0x050, 0x10, 10, 1),
	PIN_FIELD_BASE(237, 238, 2, 0x050, 0x10, 12, 1),
	PIN_FIELD_BASE(239, 240, 2, 0x050, 0x10, 13, 1),
	PIN_FIELD_BASE(241, 244, 2, 0x050, 0x10, 14, 1),
	PIN_FIELD_BASE(245, 245, 2, 0x050, 0x10, 17, 1),
	PIN_FIELD_BASE(246, 248, 2, 0x060, 0x10, 4, 1),
	PIN_FIELD_BASE(249, 249, 2, 0x060, 0x10, 6, 1),
	PIN_FIELD_BASE(250, 252, 2, 0x050, 0x10, 18, 1),
	PIN_FIELD_BASE(253, 253, 2, 0x050, 0x10, 19, 1),
	PIN_FIELD_BASE(254, 254, 2, 0x060, 0x10, 5, 1),
	PIN_FIELD_BASE(255, 256, 2, 0x050, 0x10, 21, 1),
	PIN_FIELD_BASE(257, 259, 1, 0x040, 0x10, 11, 1),
	PINS_FIELD_BASE(260, 261, 1, 0x040, 0x10, 11, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_pu_range[] = {
	PIN_FIELD_BASE(28, 36, 1, 0x0b0, 0x10, 0, 1),
	PIN_FIELD_BASE(39, 54, 1, 0x0b0, 0x10, 12, 1),
	PIN_FIELD_BASE(57, 60, 2, 0x160, 0x10, 0, 1),
	PIN_FIELD_BASE(61, 68, 3, 0x0e0, 0x10, 8, 1),
	PIN_FIELD_BASE(69, 73, 2, 0x170, 0x10, 0, 1),
	PIN_FIELD_BASE(76, 76, 1, 0x0c0, 0x10, 13, 1),
	PIN_FIELD_BASE(77, 77, 1, 0x0c0, 0x10, 15, 1),
	PIN_FIELD_BASE(78, 78, 1, 0x0c0, 0x10, 14, 1),
	PIN_FIELD_BASE(79, 79, 1, 0x0c0, 0x10, 16, 1),
	PIN_FIELD_BASE(80, 80, 1, 0x0c0, 0x10, 19, 1),
	PIN_FIELD_BASE(81, 81, 1, 0x0c0, 0x10, 18, 1),
	PIN_FIELD_BASE(82, 82, 1, 0x0c0, 0x10, 17, 1),
	PIN_FIELD_BASE(83, 84, 1, 0x0c0, 0x10, 20, 1),
	PIN_FIELD_BASE(85, 86, 3, 0x0e0, 0x10, 16, 1),
	PIN_FIELD_BASE(87, 93, 2, 0x160, 0x10, 14, 1),
	PIN_FIELD_BASE(94, 94, 3, 0x0d0, 0x10, 26, 1),
	PIN_FIELD_BASE(97, 98, 1, 0x0b0, 0x10, 10, 1),
	PIN_FIELD_BASE(99, 105, 3, 0x0d0, 0x10, 19, 1),
	PIN_FIELD_BASE(112, 112, 2, 0x180, 0x10, 3, 1),
	PIN_FIELD_BASE(113, 113, 2, 0x180, 0x10, 7, 1),
	PIN_FIELD_BASE(135, 141, 1, 0x0c0, 0x10, 6, 1),
	PIN_FIELD_BASE(142, 142, 3, 0x0d0, 0x10, 10, 1),
	PIN_FIELD_BASE(143, 143, 3, 0x0b0, 0x10, 11, 1),
	PIN_FIELD_BASE(144, 150, 3, 0x0d0, 0x10, 12, 1),
	PIN_FIELD_BASE(151, 152, 3, 0x0e0, 0x10, 2, 1),
	PIN_FIELD_BASE(153, 154, 3, 0x0d0, 0x10, 29, 1),
	PIN_FIELD_BASE(178, 182, 4, 0x090, 0x10, 0, 1),
	PIN_FIELD_BASE(183, 187, 4, 0x090, 0x10, 13, 1),
	PIN_FIELD_BASE(188, 191, 4, 0x090, 0x10, 9, 1),
	PIN_FIELD_BASE(192, 192, 4, 0x0a0, 0x10, 19, 1),
	PIN_FIELD_BASE(193, 193, 4, 0x0a0, 0x10, 18, 1),
	PIN_FIELD_BASE(194, 194, 4, 0x0a0, 0x10, 17, 1),
	PIN_FIELD_BASE(195, 195, 4, 0x0a0, 0x10, 16, 1),
	PIN_FIELD_BASE(196, 196, 4, 0x0a0, 0x10, 15, 1),
	PIN_FIELD_BASE(197, 197, 4, 0x0a0, 0x10, 14, 1),
	PIN_FIELD_BASE(198, 198, 4, 0x0a0, 0x10, 13, 1),
	PIN_FIELD_BASE(199, 199, 4, 0x0a0, 0x10, 12, 1),
	PIN_FIELD_BASE(200, 200, 4, 0x0a0, 0x10, 11, 1),
	PIN_FIELD_BASE(201, 201, 4, 0x0a0, 0x10, 10, 1),
	PIN_FIELD_BASE(202, 202, 4, 0x0a0, 0x10, 9, 1),
	PIN_FIELD_BASE(203, 203, 4, 0x0a0, 0x10, 8, 1),
	PIN_FIELD_BASE(204, 204, 4, 0x0a0, 0x10, 7, 1),
	PIN_FIELD_BASE(205, 205, 4, 0x0a0, 0x10, 6, 1),
	PIN_FIELD_BASE(206, 206, 4, 0x0a0, 0x10, 5, 1),
	PIN_FIELD_BASE(207, 207, 4, 0x0a0, 0x10, 4, 1),
	PIN_FIELD_BASE(208, 208, 4, 0x0a0, 0x10, 3, 1),
	PIN_FIELD_BASE(209, 209, 4, 0x0a0, 0x10, 2, 1),
	PIN_FIELD_BASE(210, 210, 4, 0x0a0, 0x10, 1, 1),
	PIN_FIELD_BASE(211, 211, 4, 0x0a0, 0x10, 0, 1),
	PIN_FIELD_BASE(212, 215, 4, 0x0a0, 0x10, 20, 1),
	PIN_FIELD_BASE(216, 219, 4, 0x090, 0x10, 5, 1),
	PIN_FIELD_BASE(232, 233, 3, 0x0e0, 0x10, 6, 1),
	PIN_FIELD_BASE(234, 237, 2, 0x160, 0x10, 21, 1),
	PIN_FIELD_BASE(242, 245, 2, 0x160, 0x10, 25, 1),
	PIN_FIELD_BASE(246, 249, 2, 0x180, 0x10, 8, 1),
	PIN_FIELD_BASE(250, 253, 2, 0x170, 0x10, 5, 1),
	PIN_FIELD_BASE(254, 254, 2, 0x180, 0x10, 12, 1),
	PIN_FIELD_BASE(255, 256, 2, 0x170, 0x10, 9, 1),
	PIN_FIELD_BASE(257, 261, 1, 0x0c0, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_pd_range[] = {
	PIN_FIELD_BASE(28, 36, 1, 0x0d0, 0x10, 0, 1),
	PIN_FIELD_BASE(37, 37, 2, 0x130, 0x10, 1, 1),
	PIN_FIELD_BASE(38, 38, 2, 0x130, 0x10, 0, 1),
	PIN_FIELD_BASE(39, 54, 1, 0x0d0, 0x10, 12, 1),
	PIN_FIELD_BASE(55, 56, 3, 0x0c0, 0x10, 0, 1),
	PIN_FIELD_BASE(57, 60, 2, 0x130, 0x10, 2, 1),
	PIN_FIELD_BASE(61, 68, 3, 0x0c0, 0x10, 8, 1),
	PIN_FIELD_BASE(69, 73, 2, 0x140, 0x10, 4, 1),
	PIN_FIELD_BASE(74, 75, 1, 0x0d0, 0x10, 30, 1),
	PIN_FIELD_BASE(76, 76, 1, 0x0e0, 0x10, 13, 1),
	PIN_FIELD_BASE(77, 77, 1, 0x0e0, 0x10, 15, 1),
	PIN_FIELD_BASE(78, 78, 1, 0x0e0, 0x10, 14, 1),
	PIN_FIELD_BASE(79, 79, 1, 0x0e0, 0x10, 16, 1),
	PIN_FIELD_BASE(80, 80, 1, 0x0e0, 0x10, 19, 1),
	PIN_FIELD_BASE(81, 81, 1, 0x0e0, 0x10, 18, 1),
	PIN_FIELD_BASE(82, 82, 1, 0x0e0, 0x10, 17, 1),
	PIN_FIELD_BASE(83, 84, 1, 0x0e0, 0x10, 20, 1),
	PIN_FIELD_BASE(85, 86, 3, 0x0c0, 0x10, 16, 1),
	PIN_FIELD_BASE(87, 93, 2, 0x130, 0x10, 16, 1),
	PIN_FIELD_BASE(94, 94, 3, 0x0b0, 0x10, 26, 1),
	PIN_FIELD_BASE(95, 95, 1, 0x0d0, 0x10, 29, 1),
	PIN_FIELD_BASE(96, 96, 1, 0x0d0, 0x10, 28, 1),
	PIN_FIELD_BASE(97, 98, 1, 0x0d0, 0x10, 10, 1),
	PIN_FIELD_BASE(99, 105, 3, 0x0b0, 0x10, 19, 1),
	PIN_FIELD_BASE(112, 113, 2, 0x150, 0x10, 0, 1),
	PIN_FIELD_BASE(135, 141, 1, 0x0e0, 0x10, 6, 1),
	PIN_FIELD_BASE(142, 142, 3, 0x0b0, 0x10, 10, 1),
	PIN_FIELD_BASE(143, 143, 3, 0x0d0, 0x10, 11, 1),
	PIN_FIELD_BASE(144, 150, 3, 0x0b0, 0x10, 12, 1),
	PIN_FIELD_BASE(151, 154, 3, 0x0c0, 0x10, 2, 1),
	PIN_FIELD_BASE(178, 182, 4, 0x070, 0x10, 0, 1),
	PIN_FIELD_BASE(183, 187, 4, 0x070, 0x10, 13, 1),
	PIN_FIELD_BASE(188, 191, 4, 0x070, 0x10, 9, 1),
	PIN_FIELD_BASE(192, 192, 4, 0x080, 0x10, 19, 1),
	PIN_FIELD_BASE(193, 193, 4, 0x080, 0x10, 18, 1),
	PIN_FIELD_BASE(194, 194, 4, 0x080, 0x10, 17, 1),
	PIN_FIELD_BASE(195, 195, 4, 0x080, 0x10, 16, 1),
	PIN_FIELD_BASE(196, 196, 4, 0x080, 0x10, 15, 1),
	PIN_FIELD_BASE(197, 197, 4, 0x080, 0x10, 14, 1),
	PIN_FIELD_BASE(198, 198, 4, 0x080, 0x10, 13, 1),
	PIN_FIELD_BASE(199, 199, 4, 0x080, 0x10, 12, 1),
	PIN_FIELD_BASE(200, 200, 4, 0x080, 0x10, 11, 1),
	PIN_FIELD_BASE(201, 201, 4, 0x080, 0x10, 10, 1),
	PIN_FIELD_BASE(202, 202, 4, 0x080, 0x10, 9, 1),
	PIN_FIELD_BASE(203, 203, 4, 0x080, 0x10, 8, 1),
	PIN_FIELD_BASE(204, 204, 4, 0x080, 0x10, 7, 1),
	PIN_FIELD_BASE(205, 205, 4, 0x080, 0x10, 6, 1),
	PIN_FIELD_BASE(206, 206, 4, 0x080, 0x10, 5, 1),
	PIN_FIELD_BASE(207, 207, 4, 0x080, 0x10, 4, 1),
	PIN_FIELD_BASE(208, 208, 4, 0x080, 0x10, 3, 1),
	PIN_FIELD_BASE(209, 209, 4, 0x080, 0x10, 2, 1),
	PIN_FIELD_BASE(210, 210, 4, 0x080, 0x10, 1, 1),
	PIN_FIELD_BASE(211, 211, 4, 0x080, 0x10, 0, 1),
	PIN_FIELD_BASE(212, 215, 4, 0x080, 0x10, 20, 1),
	PIN_FIELD_BASE(216, 219, 4, 0x070, 0x10, 5, 1),
	PIN_FIELD_BASE(232, 233, 3, 0x0c0, 0x10, 6, 1),
	PIN_FIELD_BASE(234, 241, 2, 0x130, 0x10, 23, 1),
	PIN_FIELD_BASE(242, 245, 2, 0x140, 0x10, 0, 1),
	PIN_FIELD_BASE(246, 249, 2, 0x150, 0x10, 2, 1),
	PIN_FIELD_BASE(250, 253, 2, 0x140, 0x10, 9, 1),
	PIN_FIELD_BASE(254, 254, 2, 0x150, 0x10, 6, 1),
	PIN_FIELD_BASE(255, 256, 2, 0x140, 0x10, 13, 1),
	PIN_FIELD_BASE(257, 261, 1, 0x0e0, 0x10, 0, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_pupd_range[] = {
	PIN_FIELD_BASE(106, 108, 2, 0x100, 0x10, 3, 1),
	PIN_FIELD_BASE(109, 111, 2, 0x100, 0x10, 0, 1),
	PIN_FIELD_BASE(114, 125, 2, 0x100, 0x10, 6, 1),
	PIN_FIELD_BASE(126, 128, 2, 0x100, 0x10, 24, 1),
	PIN_FIELD_BASE(129, 134, 2, 0x100, 0x10, 18, 1),
	PIN_FIELD_BASE(155, 157, 2, 0x100, 0x10, 27, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_r0_range[] = {
	PIN_FIELD_BASE(106, 108, 2, 0x110, 0x10, 3, 1),
	PIN_FIELD_BASE(109, 111, 2, 0x110, 0x10, 0, 1),
	PIN_FIELD_BASE(114, 125, 2, 0x110, 0x10, 6, 1),
	PIN_FIELD_BASE(126, 128, 2, 0x110, 0x10, 24, 1),
	PIN_FIELD_BASE(129, 134, 2, 0x110, 0x10, 18, 1),
	PIN_FIELD_BASE(155, 157, 2, 0x110, 0x10, 27, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_r1_range[] = {
	PIN_FIELD_BASE(106, 108, 2, 0x120, 0x10, 3, 1),
	PIN_FIELD_BASE(109, 111, 2, 0x120, 0x10, 0, 1),
	PIN_FIELD_BASE(114, 125, 2, 0x120, 0x10, 6, 1),
	PIN_FIELD_BASE(126, 128, 2, 0x120, 0x10, 24, 1),
	PIN_FIELD_BASE(129, 134, 2, 0x120, 0x10, 18, 1),
	PIN_FIELD_BASE(155, 157, 2, 0x120, 0x10, 27, 1),
};

static const struct mtk_pin_field_calc mt6797_pin_drv_range[] = {
	PINS_FIELD_BASE(28, 29, 1, 0x0f0, 0x10, 0, 2),
	PINS_FIELD_BASE(30, 31, 1, 0x0f0, 0x10, 2, 2),
	PINS_FIELD_BASE(32, 33, 1, 0x0f0, 0x10, 4, 2),
	PIN_FIELD_BASE(34, 35, 1, 0x0f0, 0x10, 6, 2),
	PIN_FIELD_BASE(36, 36, 1, 0x0f0, 0x10, 8, 2),
	PIN_FIELD_BASE(37, 37, 2, 0x190, 0x10, 1, 1),
	PIN_FIELD_BASE(38, 38, 2, 0x190, 0x10, 0, 1),
	PINS_FIELD_BASE(39, 42, 1, 0x0f0, 0x10, 12, 2),
	PINS_FIELD_BASE(43, 46, 1, 0x0f0, 0x10, 14, 2),
	PINS_FIELD_BASE(47, 50, 1, 0x0f0, 0x10, 16, 2),
	PIN_FIELD_BASE(51, 52, 1, 0x0f0, 0x10, 18, 2),
	PINS_FIELD_BASE(53, 54, 1, 0x0f0, 0x10, 18, 2),
	PINS_FIELD_BASE(55, 56, 3, 0x100, 0x10, 0, 1),
	PINS_FIELD_BASE(57, 60, 2, 0x190, 0x10, 6, 2),
	PINS_FIELD_BASE(61, 64, 3, 0x0f0, 0x10, 4, 2),
	PINS_FIELD_BASE(65, 68, 3, 0x0f0, 0x10, 6, 2),
	PIN_FIELD_BASE(69, 72, 2, 0x1b0, 0x10, 0, 2),
	PIN_FIELD_BASE(73, 73, 2, 0x1b0, 0x10, 6, 2),
	PIN_FIELD_BASE(74, 75, 1, 0x100, 0x10, 2, 1),
	PIN_FIELD_BASE(76, 76, 1, 0x100, 0x10, 8, 2),
	PIN_FIELD_BASE(77, 77, 1, 0x100, 0x10, 14, 2),
	PIN_FIELD_BASE(78, 78, 1, 0x100, 0x10, 11, 2),
	PIN_FIELD_BASE(79, 79, 1, 0x100, 0x10, 17, 2),
	PIN_FIELD_BASE(80, 80, 1, 0x100, 0x10, 20, 2),
	PINS_FIELD_BASE(81, 82, 1, 0x100, 0x10, 17, 2),
	PIN_FIELD_BASE(83, 83, 1, 0x100, 0x10, 22, 2),
	PIN_FIELD_BASE(84, 84, 1, 0x100, 0x10, 20, 2),
	PINS_FIELD_BASE(85, 86, 3, 0x0f0, 0x10, 8, 2),
	PINS_FIELD_BASE(87, 88, 2, 0x190, 0x10, 12, 2),
	PINS_FIELD_BASE(89, 93, 2, 0x190, 0x10, 14, 2),
	PIN_FIELD_BASE(94, 94, 3, 0x0f0, 0x10, 26, 2),
	PIN_FIELD_BASE(95, 95, 1, 0x100, 0x10, 1, 1),
	PIN_FIELD_BASE(96, 96, 1, 0x100, 0x10, 0, 1),
	PINS_FIELD_BASE(97, 98, 1, 0x0f0, 0x10, 10, 2),
	PINS_FIELD_BASE(99, 105, 3, 0x0f0, 0x10, 26, 2),
	PINS_FIELD_BASE(106, 108, 2, 0x190, 0x10, 2, 2),
	PINS_FIELD_BASE(109, 111, 2, 0x190, 0x10, 4, 2),
	PIN_FIELD_BASE(112, 112, 2, 0x1a0, 0x10, 19, 2),
	PIN_FIELD_BASE(113, 113, 2, 0x1a0, 0x10, 28, 2),
	PINS_FIELD_BASE(114, 117, 2, 0x1a0, 0x10, 0, 3),
	PINS_FIELD_BASE(118, 121, 2, 0x1a0, 0x10, 3, 3),
	PIN_FIELD_BASE(122, 123, 2, 0x1a0, 0x10, 6, 3),
	PINS_FIELD_BASE(124, 125, 2, 0x1a0, 0x10, 6, 3),
	PIN_FIELD_BASE(126, 127, 2, 0x1a0, 0x10, 17, 2),
	PIN_FIELD_BASE(128, 128, 2, 0x1a0, 0x10, 19, 2),
	PIN_FIELD_BASE(129, 130, 2, 0x1b0, 0x10, 21, 3),
	PINS_FIELD_BASE(131, 133, 2, 0x1b0, 0x10, 24, 3),
	PIN_FIELD_BASE(134, 134, 2, 0x1b0, 0x10, 27, 3),
	PINS_FIELD_BASE(135, 137, 1, 0x100, 0x10, 4, 2),
	PINS_FIELD_BASE(138, 141, 1, 0x100, 0x10, 6, 2),
	PINS_FIELD_BASE(142, 143, 3, 0x0f0, 0x10, 14, 2),
	PIN_FIELD_BASE(144, 144, 3, 0x0f0, 0x10, 16, 2),
	PIN_FIELD_BASE(145, 145, 3, 0x0f0, 0x10, 14, 2),
	PIN_FIELD_BASE(146, 147, 3, 0x0f0, 0x10, 18, 2),
	PIN_FIELD_BASE(148, 149, 3, 0x0f0, 0x10, 20, 2),
	PIN_FIELD_BASE(150, 150, 3, 0x0f0, 0x10, 22, 2),
	PINS_FIELD_BASE(151, 152, 3, 0x100, 0x10, 1, 2),
	PINS_FIELD_BASE(153, 154, 3, 0x100, 0x10, 3, 2),
	PIN_FIELD_BASE(155, 156, 2, 0x1a0, 0x10, 26, 2),
	PIN_FIELD_BASE(157, 157, 2, 0x1a0, 0x10, 28, 2),
	PINS_FIELD_BASE(178, 182, 4, 0x0b0, 0x10, 0, 2),
	PINS_FIELD_BASE(183, 187, 4, 0x0b0, 0x10, 6, 2),
	PINS_FIELD_BASE(188, 191, 4, 0x0b0, 0x10, 4, 2),
	PINS_FIELD_BASE(192, 195, 4, 0x0b0, 0x10, 20, 2),
	PINS_FIELD_BASE(196, 199, 4, 0x0b0, 0x10, 18, 2),
	PINS_FIELD_BASE(200, 203, 4, 0x0b0, 0x10, 16, 2),
	PINS_FIELD_BASE(204, 207, 4, 0x0b0, 0x10, 14, 2),
	PINS_FIELD_BASE(208, 211, 4, 0x0b0, 0x10, 12, 2),
	PINS_FIELD_BASE(212, 215, 4, 0x0b0, 0x10, 22, 2),
	PINS_FIELD_BASE(216, 219, 4, 0x0b0, 0x10, 2, 2),
	PINS_FIELD_BASE(232, 233, 3, 0x100, 0x10, 5, 2),
	PINS_FIELD_BASE(234, 237, 2, 0x190, 0x10, 16, 2),
	PIN_FIELD_BASE(238, 241, 2, 0x190, 0x10, 18, 1),
	PINS_FIELD_BASE(242, 245, 2, 0x190, 0x10, 22, 2),
	PIN_FIELD_BASE(246, 247, 2, 0x1b0, 0x10, 8, 2),
	PINS_FIELD_BASE(248, 249, 2, 0x1b0, 0x10, 14, 2),
	PINS_FIELD_BASE(250, 253, 2, 0x190, 0x10, 26, 2),
	PIN_FIELD_BASE(254, 254, 2, 0x1b0, 0x10, 12, 2),
	PINS_FIELD_BASE(255, 256, 2, 0x190, 0x10, 28, 2),
	PIN_FIELD_BASE(257, 259, 1, 0x0f0, 0x10, 22, 2),
	PINS_FIELD_BASE(260, 261, 1, 0x0f0, 0x10, 22, 2),
};

/*
 * Input and output buffer tuning for the MSDC pads. MSDC0 (eMMC): DAT0-3,
 * DAT4-7, CLK, and CMD/DSL/RSTB as one group (RDSEL: CLK in that group too).
 * MSDC1 (its supply switches between 3 V and 1.8 V): CMD, DAT0-3 as one
 * group, CLK.
 */
static const struct mtk_pin_field_calc mt6797_pin_tdsel_range[] = {
	PINS_FIELD_BASE(114, 117, 2, 0x0d0, 0x10, 0, 4),
	PINS_FIELD_BASE(118, 121, 2, 0x0d0, 0x10, 4, 4),
	PIN_FIELD_BASE(122, 122, 2, 0x0d0, 0x10, 8, 4),
	PIN_FIELD_BASE(123, 123, 2, 0x0d0, 0x10, 12, 4),
	PINS_FIELD_BASE(124, 125, 2, 0x0d0, 0x10, 8, 4),
	PIN_FIELD_BASE(129, 129, 2, 0x0c0, 0x10, 16, 4),
	PINS_FIELD_BASE(130, 133, 2, 0x0c0, 0x10, 20, 4),
	PIN_FIELD_BASE(134, 134, 2, 0x0c0, 0x10, 24, 4),
};

static const struct mtk_pin_field_calc mt6797_pin_rdsel_range[] = {
	PINS_FIELD_BASE(114, 117, 2, 0x080, 0x10, 0, 6),
	PINS_FIELD_BASE(118, 121, 2, 0x080, 0x10, 6, 6),
	PINS_FIELD_BASE(122, 125, 2, 0x080, 0x10, 12, 6),
	PIN_FIELD_BASE(129, 129, 2, 0x0a0, 0x10, 8, 6),
	PINS_FIELD_BASE(130, 133, 2, 0x0a0, 0x10, 14, 6),
	PIN_FIELD_BASE(134, 134, 2, 0x0a0, 0x10, 20, 6),
};

static const struct mtk_pin_reg_calc mt6797_reg_cals[PINCTRL_PIN_REG_MAX] = {
	[PINCTRL_PIN_REG_MODE] = MTK_RANGE(mt6797_pin_mode_range),
	[PINCTRL_PIN_REG_DIR] = MTK_RANGE(mt6797_pin_dir_range),
	[PINCTRL_PIN_REG_DI] = MTK_RANGE(mt6797_pin_di_range),
	[PINCTRL_PIN_REG_DO] = MTK_RANGE(mt6797_pin_do_range),
	[PINCTRL_PIN_REG_IES] = MTK_RANGE(mt6797_pin_ies_range),
	[PINCTRL_PIN_REG_SMT] = MTK_RANGE(mt6797_pin_smt_range),
	[PINCTRL_PIN_REG_PU] = MTK_RANGE(mt6797_pin_pu_range),
	[PINCTRL_PIN_REG_PD] = MTK_RANGE(mt6797_pin_pd_range),
	[PINCTRL_PIN_REG_PUPD] = MTK_RANGE(mt6797_pin_pupd_range),
	[PINCTRL_PIN_REG_R0] = MTK_RANGE(mt6797_pin_r0_range),
	[PINCTRL_PIN_REG_R1] = MTK_RANGE(mt6797_pin_r1_range),
	[PINCTRL_PIN_REG_DRV] = MTK_RANGE(mt6797_pin_drv_range),
	[PINCTRL_PIN_REG_TDSEL] = MTK_RANGE(mt6797_pin_tdsel_range),
	[PINCTRL_PIN_REG_RDSEL] = MTK_RANGE(mt6797_pin_rdsel_range),
};

static const char * const mt6797_pinctrl_register_base_names[] = {
	"gpio", "iocfgl", "iocfgb", "iocfgr", "iocfgt",
};

/* 192 EINTs; 0-171 are routed to GPIOs, 176 is the PMIC interrupt */
static const struct mtk_eint_hw mt6797_eint_hw = {
	.port_mask = 7,
	.ports     = 6,
	.ap_num    = 192,
	.db_cnt    = 16,
	.db_time   = debounce_time_mt6765,
};

static const struct mtk_pin_soc mt6797_data = {
	.reg_cal = mt6797_reg_cals,
	.pins = mtk_pins_mt6797,
	.npins = ARRAY_SIZE(mtk_pins_mt6797),
	.ngrps = ARRAY_SIZE(mtk_pins_mt6797),
	.eint_hw = &mt6797_eint_hw,
	.gpio_m = 0,
	.base_names = mt6797_pinctrl_register_base_names,
	.nbase_names = ARRAY_SIZE(mt6797_pinctrl_register_base_names),
	.bias_set_combo = mtk_pinconf_bias_set_combo,
	.bias_get_combo = mtk_pinconf_bias_get_combo,
	.drive_set = mtk_pinconf_drive_set_raw,
	.drive_get = mtk_pinconf_drive_get_raw,
	.adv_pull_get = mtk_pinconf_adv_pull_get,
	.adv_pull_set = mtk_pinconf_adv_pull_set,
};

static const struct of_device_id mt6797_pinctrl_of_match[] = {
	{ .compatible = "mediatek,mt6797-pinctrl", .data = &mt6797_data },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6797_pinctrl_of_match);

static struct platform_driver mt6797_pinctrl_driver = {
	.driver = {
		.name = "mt6797-pinctrl",
		.of_match_table = mt6797_pinctrl_of_match,
	},
	.probe = mtk_paris_pinctrl_probe,
};

static int __init mt6797_pinctrl_init(void)
{
	return platform_driver_register(&mt6797_pinctrl_driver);
}
arch_initcall(mt6797_pinctrl_init);

MODULE_DESCRIPTION("MediaTek MT6797 Pinctrl Driver");
MODULE_LICENSE("GPL v2");
