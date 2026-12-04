/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef __SOC_MEDIATEK_MT6797_MMSYS_H
#define __SOC_MEDIATEK_MT6797_MMSYS_H

#define MT6797_DISP_DSI0_SEL_IN			0x07c
#define MT6797_DSI0_SEL_IN_RDMA0			0x2
#define MT6797_DISP_RDMA0_SOUT_SEL_IN		0x090
#define MT6797_RDMA0_SOUT_DSI0				0x2

#define MT6797_MMSYS_SW0_RST_B			0x140
/*
 * The SMI common block, larb0, larb5 and every display block; bits 0-13 are
 * known to be laid out like the clock gates in MMSYS_CG_CON0, the rest is
 * assumed to be. The bootloader's overlay loses its clock in the middle of
 * a memory read when its framebuffer device goes away, and the request it
 * leaves behind blocks every later one. Resetting larb0 alone is not always
 * enough: on some boots the request stays in the common block (larb0 status
 * 1, common 0x400 = 0xb05) and no frame ever completes.
 */
#define MT6797_MMSYS_TAKEOVER_RST		(GENMASK(2, 0) | GENMASK(31, 15))

#define MT6797_DISP_OVL0_MOUT_EN			0x034
#define MT6797_OVL0_MOUT_COLOR0				BIT(0)
#define MT6797_DISP_DITHER_MOUT_EN		0x03c
#define MT6797_DITHER_MOUT_RDMA0			BIT(0)
#define MT6797_DISP_COLOR0_SEL_IN		0x068
#define MT6797_COLOR0_SEL_IN_OVL0			0x1
#define MT6797_DISP_OVL0_SOUT_SEL_IN		0x098
#define MT6797_OVL0_SOUT_OVL0_VIRTUAL			0x0
#define MT6797_DISP_OVL0_SEL_IN			0x09c
#define MT6797_OVL0_SEL_IN_OVL0_2L			0x0

/*
 * OVL0 -> OVL0_2L and COLOR0 ... DITHER are wired. The multiple-output
 * registers are written whole: a second output left on by the boot loader
 * would wait for a consumer that is not there.
 */
static const struct mtk_mmsys_routes mmsys_mt6797_routing_table[] = {
	MMSYS_ROUTE(OVL_2L, 0, COLOR, 0,
		    MT6797_DISP_OVL0_SOUT_SEL_IN, GENMASK(1, 0),
		    MT6797_OVL0_SOUT_OVL0_VIRTUAL),
	MMSYS_ROUTE(OVL_2L, 0, COLOR, 0,
		    MT6797_DISP_OVL0_SEL_IN, GENMASK(1, 0),
		    MT6797_OVL0_SEL_IN_OVL0_2L),
	MMSYS_ROUTE(OVL_2L, 0, COLOR, 0,
		    MT6797_DISP_OVL0_MOUT_EN, GENMASK(1, 0),
		    MT6797_OVL0_MOUT_COLOR0),
	MMSYS_ROUTE(OVL_2L, 0, COLOR, 0,
		    MT6797_DISP_COLOR0_SEL_IN, GENMASK(1, 0),
		    MT6797_COLOR0_SEL_IN_OVL0),
	MMSYS_ROUTE(DITHER, 0, RDMA, 0,
		    MT6797_DISP_DITHER_MOUT_EN, GENMASK(2, 0),
		    MT6797_DITHER_MOUT_RDMA0),
	MMSYS_ROUTE(RDMA, 0, DSI, 0,
		    MT6797_DISP_RDMA0_SOUT_SEL_IN, GENMASK(1, 0),
		    MT6797_RDMA0_SOUT_DSI0),
	MMSYS_ROUTE(RDMA, 0, DSI, 0,
		    MT6797_DISP_DSI0_SEL_IN, GENMASK(1, 0),
		    MT6797_DSI0_SEL_IN_RDMA0),
};

#endif /* __SOC_MEDIATEK_MT6797_MMSYS_H */
