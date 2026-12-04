// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: camera interface of the MediaTek MT6797: sensor interface (SENINF),
 * analogue CSI-2 receivers and the CAMSV raw capture block, as one device.
 *
 *   sensor --CSI-2--> analogue RX --> SENINF n (CSI-2 decoder) --> mux 0
 *          --> CAMSV 0 --> memory (16 bits per pixel, no ISP)
 *
 * There is one capture path, so there is one video node; each sensor has a
 * link to it and the enabled link selects the camera. The driver also provides
 * the sensors' master clocks, which come out of the timing generators of
 * SENINF0/1/2.
 *
 * Register values for the receiver are those of the vendor system on the
 * Xiaomi Redmi Note 4 with each camera streaming (docs/camera-study.md of the
 * nikel-mainline project); the SENINF and CAMSV programming follows the
 * MediaTek "ISP 3.0" series for MT8365 at this SoC's register offsets.
 *
 * Found on the device:
 * - MCLK needs SENINF_CTRL.SENINF_EN and the phase counter (PH_CNT bit 31)
 *   besides the output enable.
 * - Two pixels per clock (needed above about 200 Mpixel/s, the 13 MP mode at
 *   30 fps) takes four fields together: the mux's pixel select, the timing
 *   generator's double data bus, the packer's double mode and the output's
 *   bus size enable (from MediaTek's camera HAL for this SoC). Without the
 *   last the timing generator counts whole frames and no frame is written.
 * - The larb's per-port MMU enables are set after reset. Cleared, CAMSV writes
 *   to the physical address it is given (there is no IOMMU driver).
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/math64.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/unaligned.h>
#include <media/media-device.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-common.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mc.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-dma-contig.h>
#include <media/videobuf2-v4l2.h>

/* SENINF, one instance every 0x1000 */
#define SENINF_STRIDE			0x1000
#define SENINF_TOP_CTRL			0x000	/* instance 0 only */
#define  SENINF_TOP_CTRL_PCLK_EN	(BIT(10) | BIT(11))
#define SENINF_TOP_MUX_CTRL		0x008	/* one nibble per mux: its SENINF */
#define SENINF_TOP_CAM_MUX_CTRL		0x010	/* one nibble per target: its mux */
#define SENINF_CTRL			0x200
#define  SENINF_CTRL_SENINF_EN		BIT(0)
#define SENINF_CTRL_EXT			0x204
#define  SENINF_CTRL_EXT_CSI2_IP_EN	BIT(6)
#define SENINF_TG1_PH_CNT		0x600
#define  TG1_PH_CNT_TGCLK_SEL		GENMASK(1, 0)
#define  TG1_PH_CNT_TGCLK_SEL_48M	1
#define  TG1_PH_CNT_ADCLK_EN		BIT(29)
#define  TG1_PH_CNT_PCEN		BIT(31)
#define SENINF_TG1_SEN_CK		0x604
#define  TG1_SEN_CK_CLKFL		GENMASK(5, 0)
#define  TG1_SEN_CK_CLKRS		GENMASK(13, 8)
#define  TG1_SEN_CK_CLKCNT		GENMASK(21, 16)
/* Not decoded: written as the vendor system has them */
#define SENINF_CSI2_800			0x800
#define SENINF_CSI2_838			0x838
#define SENINF_CSI2_83C			0x83c
#define SENINF_CSI2_844			0x844
#define SENINF_CSI2_CTL			0xa00
#define SENINF_CSI2_LNRD_TIMING		0xa08
#define  CSI2_LNRD_TIMING_SETTLE	GENMASK(15, 8)
#define SENINF_CSI2_A18			0xa18
#define SENINF_CSI2_B10			0xb10
#define SENINF_MUX_CTRL			0xd00
#define  SENINF_MUX_CTRL_SW_RST		(BIT(0) | BIT(1))
#define SENINF_MUX_INTEN		0xd04
#define SENINF_MUX_CTRL_EXT		0xd3c

/* One pixel per clock, source CSI-2, FIFO settings of the vendor system */
#define SENINF_MUX_CTRL_CSI2_1PIX	0xa6df8080
#define  SENINF_MUX_CTRL_PIX_SEL		BIT(8)	/* two pixels per clock */
#define SENINF_MUX_CTRL_IDLE		0x86df0080
#define SENINF_CSI2_CTL_IDLE		0x01886160
#define SENINF_CSI2_SETTLE		0x26

/* Analogue receiver: sub-blocks of 0x200, two per four-lane port */
#define MIPI_RX_ANA00			0x00
#define MIPI_RX_ANA04			0x04
#define MIPI_RX_ANA18			0x18
#define MIPI_RX_ANA04_ON		0x00081644
#define MIPI_RX_ANA04_IDLE		0x00084444
#define MIPI_RX_ANA18_ON		0x88408840
#define MIPI_RX_ANA18_IDLE		0x88008800
#define MIPI_RX_ANA00_ON_A		0x00001a4e
#define MIPI_RX_ANA00_ON_B		0x0000124e
#define MIPI_RX_ANA00_IDLE		0x00000492

/* CAMSV (instance 0) */
#define CAMSV_MODULE_EN			0x010
#define  CAMSV_MODULE_EN_TG_EN		BIT(0)
#define  CAMSV_MODULE_EN_PAK_EN		BIT(2)
#define  CAMSV_MODULE_EN_IMGO_EN	BIT(4)
#define  CAMSV_MODULE_EN_DB_EN		BIT(30)
#define CAMSV_FMT_SEL			0x014
#define  CAMSV_FMT_SEL_RAW10		1
#define CAMSV_INT_EN			0x018
#define CAMSV_INT_STATUS		0x01c
#define  CAMSV_INT_TG_ERR		BIT(4)
#define  CAMSV_INT_TG_GBERR		BIT(5)
#define  CAMSV_INT_PASS1_DONE		BIT(10)
#define  CAMSV_INT_IMGO_ERR		BIT(16)
#define  CAMSV_INT_IMGO_OVERRUN		BIT(17)
#define  CAMSV_INT_ERRORS		(CAMSV_INT_TG_ERR | CAMSV_INT_TG_GBERR | \
					 CAMSV_INT_IMGO_ERR | CAMSV_INT_IMGO_OVERRUN)
#define CAMSV_SW_CTL			0x020
#define  CAMSV_SW_CTL_IMGO_RST_TRIG	BIT(0)
#define  CAMSV_SW_CTL_IMGO_RST_ST	BIT(1)
#define  CAMSV_SW_CTL_SW_RST		BIT(2)
#define CAMSV_CLK_EN			0x030
#define  CAMSV_CLK_EN_ALL		0x8005	/* TG, PAK, DMA */
#define CAMSV_PAK			0x04c
#define  CAMSV_PAK_UNPACK_10_IN_16	5	/* 10 bits in the low end of 16 */
#define  CAMSV_PAK_8			3	/* the upper 8 bits */
#define  CAMSV_PAK_DBL_MODE		BIT(4)
#define CAMSV_FBC_IMGO_CTL1		0x110
#define CAMSV_IMGO_BASE_ADDR		0x220
#define CAMSV_IMGO_OFST_ADDR		0x228
#define CAMSV_IMGO_XSIZE		0x230
#define CAMSV_IMGO_YSIZE		0x234
#define CAMSV_IMGO_STRIDE		0x238
#define  CAMSV_IMGO_STRIDE_BUS_SIZE	0x00830000	/* format enable, 32 bits */
#define  CAMSV_IMGO_STRIDE_BUS_SIZE_EN	BIT(24)
#define CAMSV_IMGO_CON			0x23c
#define CAMSV_IMGO_CON2			0x240
#define CAMSV_IMGO_ERR_STAT		0x444
#define CAMSV_TG_SEN_MODE		0x500
#define  CAMSV_TG_SEN_MODE_CMOS_EN	BIT(0)
#define  CAMSV_TG_SEN_MODE_DBL_DATA_BUS	BIT(1)
#define CAMSV_TG_VF_CON			0x504
#define  CAMSV_TG_VF_CON_VFDATA_EN	BIT(0)
#define CAMSV_TG_SEN_GRAB_PXL		0x508
#define CAMSV_TG_SEN_GRAB_LIN		0x50c
#define CAMSV_TG_PATH_CFG		0x510

/* larb2: one MMU enable bit per port; CAMSV0-2 are ports 6-8 */
/*
 * CAM_A, the ISP's pass 1 (docs/isp-pass1.md of the nikel-mainline project).
 * Its timing generator has the layout of CAMSV's at the same offsets.
 */
#define CAM_CTL_EN			0x004
#define  CAM_CTL_EN_TG			BIT(0)
#define  CAM_CTL_EN_DMX			BIT(1)
#define  CAM_CTL_EN_RRZ			BIT(10)
#define  CAM_CTL_EN_PAKG		BIT(12)
#define  CAM_CTL_EN_BMX			BIT(13)
#define  CAM_CTL_EN_PAK			BIT(15)
#define  CAM_CTL_EN_QBIN1		BIT(20)
#define  CAM_CTL_EN_QBIN2		BIT(22)
#define  CAM_CTL_EN_RCP			BIT(23)
#define  CAM_CTL_EN_PMX			BIT(25)
#define  CAM_CTL_EN_PKP			BIT(26)
#define  CAM_CTL_EN_BIN			BIT(27)
#define  CAM_CTL_EN_RAW			(CAM_CTL_EN_TG | CAM_CTL_EN_DMX | \
					 CAM_CTL_EN_BMX | CAM_CTL_EN_PAK | \
					 CAM_CTL_EN_QBIN1 | CAM_CTL_EN_QBIN2 | \
					 CAM_CTL_EN_RCP | CAM_CTL_EN_PMX | \
					 CAM_CTL_EN_PKP)
#define CAM_CTL_DMA_EN			0x008
#define  CAM_CTL_DMA_EN_IMGO		BIT(0)
#define  CAM_CTL_DMA_EN_RRZO		BIT(2)
#define CAM_CTL_FMT_SEL			0x00c
#define  CAM_CTL_FMT_SEL_PIX_ID		GENMASK(1, 0)
#define  CAM_CTL_FMT_SEL_RRZO_FMT	GENMASK(3, 2)
#define  CAM_RRZO_FMT_RAW8		0
#define  CAM_RRZO_FMT_RAW10		1
#define  CAM_CTL_FMT_SEL_IMGO_FMT	GENMASK(8, 4)
#define  CAM_IMGO_FMT_RAW10		9	/* packed */
#define  CAM_CTL_FMT_SEL_PIX_BUS_DMXO	GENMASK(11, 10)
#define  CAM_CTL_FMT_SEL_TG_FMT		GENMASK(14, 12)
#define  CAM_TG_FMT_RAW10		1
#define  CAM_CTL_FMT_SEL_PIX_BUS_DMXI	GENMASK(25, 24)
#define  CAM_CTL_FMT_SEL_RRZO_FG_MODE	BIT(30)	/* 3 samples per 2 pixels; unused */
#define CAM_CTL_SEL			0x010
#define  CAM_CTL_SEL_PURE_RAW		0x00015000	/* IMGO from the TG */
#define  CAM_CTL_SEL_HDS1		BIT(4)
#define CAM_CTL_MISC			0x014
#define  CAM_CTL_MISC_DB_EN		BIT(4)
#define CAM_CTL_RAW_INT_EN		0x020
#define CAM_CTL_RAW_INT_STATUS		0x024
#define  CAM_INT_TG_ERR			BIT(4)
#define  CAM_INT_TG_GBERR		BIT(5)
#define  CAM_INT_PASS1_DONE		BIT(11)
#define  CAM_INT_IMGO_ERR		BIT(20)
#define  CAM_INT_DMA_ERR		BIT(29)
#define  CAM_INT_ERRORS			(CAM_INT_TG_ERR | CAM_INT_TG_GBERR | \
					 CAM_INT_IMGO_ERR | CAM_INT_DMA_ERR)
#define CAM_CTL_SW_CTL			0x040
#define  CAM_CTL_SW_CTL_RST_TRIG	BIT(0)
#define  CAM_CTL_SW_CTL_RST_ST		BIT(1)
#define  CAM_CTL_SW_CTL_HW_RST		BIT(2)
#define CAM_CTL_UNI_DONE_SEL		0x04c
#define CAM_CTL_SW_PASS1_DONE		0x05c
#define CAM_FBC_IMGO_CTL1		0x110
#define CAM_FBC_RRZO_CTL1		0x118
#define CAM_CQ_EN			0x160
#define  CAM_CQ_EN_DB_EN		BIT(4)
#define  CAM_CQ_EN_DB_LOAD_MODE		BIT(8)
#define CAM_SPECIAL_FUN_EN		0x218
#define CAM_IMGO_BASE_ADDR		0x220
#define CAM_IMGO_OFST_ADDR		0x228
#define CAM_IMGO_XSIZE			0x230
#define CAM_IMGO_YSIZE			0x234
#define CAM_IMGO_STRIDE			0x238
#define CAM_IMGO_CON			0x23c
#define CAM_IMGO_CON2			0x240
#define CAM_IMGO_CON3			0x244
#define CAM_IMGO_CROP			0x248
#define CAM_RRZO_BASE_ADDR		0x250
#define CAM_RRZO_OFST_ADDR		0x258
#define CAM_RRZO_XSIZE			0x260
#define CAM_RRZO_YSIZE			0x264
#define CAM_RRZO_STRIDE			0x268
#define CAM_RRZO_CON			0x26c
#define CAM_RRZO_CON2			0x270
#define CAM_RRZO_CON3			0x274
#define CAM_RRZO_CROP			0x278
#define CAM_IMGO_ERR_STAT		0x444
#define CAM_RRZO_ERR_STAT		0x448
#define CAM_DMA_RSV1			0x470
#define CAM_DMA_RSV6			0x484
#define CAM_TG_SEN_MODE			0x500
#define CAM_TG_VF_CON			0x504
#define CAM_TG_SEN_GRAB_PXL		0x508
#define CAM_TG_SEN_GRAB_LIN		0x50c
#define CAM_TG_ERR_CTL			0x52c
#define  CAM_TG_ERR_CTL_GRAB_ERR_EN	BIT(5)
#define CAM_TG_SUB_PERIOD		0x574
#define CAM_DMX_CTL			0x580
#define CAM_DMX_CROP			0x584
#define CAM_DMX_VSIZE			0x588
#define CAM_BNR_BPC_CON			0x620
#define CAM_BNR_PDC_CON			0x660
#define CAM_RRZ_CTL			0x6e0
#define  CAM_RRZ_CTL_EN			(BIT(0) | BIT(1))	/* both directions */
#define  CAM_RRZ_CTL_HORI_TBL		GENMASK(21, 16)
#define  CAM_RRZ_CTL_VERT_TBL		GENMASK(29, 24)
#define CAM_RRZ_IN_IMG			0x6e4
#define CAM_RRZ_OUT_IMG			0x6e8
#define CAM_RRZ_HORI_STEP		0x6ec
#define CAM_RRZ_VERT_STEP		0x6f0
#define CAM_RRZ_HORI_INT_OFST		0x6f4
#define CAM_RRZ_HORI_SUB_OFST		0x6f8
#define CAM_RRZ_VERT_INT_OFST		0x6fc
#define CAM_RRZ_VERT_SUB_OFST		0x700
#define CAM_RRZ_MODE_TH			0x704
#define CAM_RRZ_MODE_CTL		0x708
#define CAM_RMX_CTL			0x740
#define CAM_RMX_CROP			0x744
#define CAM_RMX_VSIZE			0x748
#define CAM_BMX_CTL			0x780
#define CAM_BMX_CROP			0x784
#define CAM_BMX_VSIZE			0x788
#define CAM_RCP_CROP_CON1		0x8f0
#define CAM_RCP_CROP_CON2		0x8f4
#define CAM_QBN2_MODE			0x910
#define CAM_QBN1_MODE			0xac0
#define CAM_PMX_CTL			0xb00
#define CAM_PMX_CROP			0xb04
#define CAM_PMX_VSIZE			0xb08
#define CAM_BIN_CTL			0xb80
#define CAM_BIN_FTH			0xb84
#define CAM_BIN_SPARE			0xb88
#define CAM_DMA_FRAME_HEADER_EN		0xc00

#define  CAM_CTL_EN_OBC			BIT(5)
#define  CAM_CTL_EN_AA			BIT(19)
#define  CAM_CTL_DMA_EN_AAO		BIT(5)
#define CAM_FBC_AAO_CTL1		0x138
#define CAM_AAO_BASE_ADDR		0x280
#define CAM_AAO_XSIZE			0x290
#define CAM_AAO_YSIZE			0x294
#define CAM_AAO_STRIDE			0x298
#define CAM_AAO_CON			0x29c
#define CAM_AWB_WIN_ORG			0x920
#define CAM_AWB_WIN_SIZE		0x924
#define CAM_AWB_WIN_PIT			0x928
#define CAM_AWB_WIN_NUM			0x92c
#define CAM_AWB_GAIN1_0			0x930
#define CAM_AWB_L0_X			0x95c
#define CAM_AWB_MOTION_THR		0x9b0
#define CAM_AE_HST_CTL			0x9c0
#define  SMI_LARB_MMU_EN_AAO		BIT(2)
#define  SMI_LARB_MMU_EN_AFO		BIT(3)
#define  CAM_CTL_EN_AF			(BIT(17) | BIT(18))	/* with SGG1 */
#define  CAM_CTL_DMA_EN_AFO		BIT(3)
#define CAM_FBC_AFO_CTL1		0x130
#define CAM_AFO_BASE_ADDR		0x2b0
#define CAM_AFO_XSIZE			0x2c0
#define CAM_AFO_YSIZE			0x2c4
#define CAM_AFO_STRIDE			0x2c8
#define CAM_AFO_CON			0x2cc
#define CAM_AF_CON			0x800
#define CAM_AF_SIZE			0x830
#define CAM_AF_VLD			0x834
#define CAM_AF_BLK_0			0x838
#define CAM_AF_BLK_1			0x83c
#define CAM_SGG1_PGN			0x900

/* The focus statistics: blocks of 128x128 in the middle, 16 bytes each */
#define MT6797_AFO_NX			8
#define MT6797_AFO_NY			6
#define MT6797_AFO_BLOCK		128
/* The lens positions worth trying (the module's calibrated range is 300-500) */
#define MT6797_AF_MIN			260
#define MT6797_AF_MAX			560
#define MT6797_AF_STEP			20

/* The statistics grid: per window four bytes (R, G, B, flags), then luma */
#define MT6797_AAO_NX			32
#define MT6797_AAO_NY			24
#define MT6797_AAO_SIZE			(MT6797_AAO_NX * MT6797_AAO_NY * 5)
/* Mean of the linear 8-bit luma the exposure control aims for */
#define MT6797_AE_TARGET		46
/* Sensitivity the gain control counts in: the sensor's lowest gain is this */
#define MT6797_ISO_BASE			100
#define  CAM_CTL_EN_RPG			BIT(9)
#define CAM_OBC_OFFST0			0x5f0
#define CAM_OBC_GAIN0			0x600
#define CAM_RPG_SATU_1			0x6c0
#define CAM_RPG_SATU_2			0x6c4
#define CAM_RPG_GAIN_1			0x6c8	/* B [12:0], Gb [28:16]; 512 = 1 */
#define CAM_RPG_GAIN_2			0x6cc	/* Gr [12:0], R [28:16] */
#define CAM_RPG_OFST_1			0x6d0
#define CAM_RPG_OFST_2			0x6d4

/*
 * The image system block: clock gates, its larb, and DIP_A, the ISP's pass 2
 * (docs/isp-pass2.md of the nikel-mainline project). Offsets from 0x15000000.
 */
#define IMG_CG_SET			0x004
#define IMG_CG_CLR			0x008
#define  IMG_CG_LARB6_DIP		(BIT(0) | BIT(6))
#define IMG_LARB6			0x1000
#define  IMG_LARB6_MMU_EN_DIP		GENMASK(4, 0)
#define DIP				0x22000
#define DIP_CTL_START			(DIP + 0x000)
#define DIP_CTL_YUV_EN			(DIP + 0x004)
#define DIP_CTL_YUV2_EN			(DIP + 0x008)
#define DIP_CTL_RGB_EN			(DIP + 0x00c)
#define DIP_CTL_DMA_EN			(DIP + 0x010)
#define DIP_CTL_FMT_SEL			(DIP + 0x014)
#define DIP_CTL_PATH_SEL		(DIP + 0x018)
#define DIP_CTL_MISC_SEL		(DIP + 0x01c)
#define DIP_CTL_INT_EN			(DIP + 0x020)
#define DIP_CTL_CQ_INT_EN		(DIP + 0x024)
#define DIP_CTL_INT_STATUS		(DIP + 0x030)
#define  DIP_INT_PASS2_DONE		BIT(16)
#define DIP_CTL_CQ_INT_STATUS		(DIP + 0x034)
#define DIP_CTL_TDR_CTL			(DIP + 0x050)
#define DIP_CTL_TDR_TILE		(DIP + 0x054)
#define DIP_CTL_SW_CTL			(DIP + 0x06c)
#define DIP_CQ_THR0_CTL			(DIP + 0x104)
#define DIP_CQ_THR0_BASEADDR		(DIP + 0x108)
#define DIP_CQ_THR0_DESC_SIZE		(DIP + 0x110)
#define DIP_IMG2O_BASE_ADDR		(DIP + 0x230)
#define DIP_IMG2O_OFST_ADDR		(DIP + 0x238)
#define DIP_IMG2O_XSIZE			(DIP + 0x240)
#define DIP_IMG2O_YSIZE			(DIP + 0x244)
#define DIP_IMG2O_STRIDE		(DIP + 0x248)
#define DIP_IMG2O_CON			(DIP + 0x24c)
#define DIP_IMG2O_CROP			(DIP + 0x258)
#define DIP_IMGI_BASE_ADDR		(DIP + 0x400)
#define DIP_IMGI_OFST_ADDR		(DIP + 0x408)
#define DIP_IMGI_XSIZE			(DIP + 0x410)
#define DIP_IMGI_YSIZE			(DIP + 0x414)
#define DIP_IMGI_STRIDE			(DIP + 0x418)
#define DIP_IMGI_CON			(DIP + 0x41c)
#define DIP_UDM				(DIP + 0x780)
#define DIP_G2G				(DIP + 0x7f0)
#define DIP_G2C				(DIP + 0x840)
#define DIP_C42_CON			(DIP + 0x880)
#define DIP_UNP_OFST			(DIP + 0xe30)
#define DIP_GGM_LUT_RB			(DIP + 0x1000)
#define DIP_GGM_LUT_G			(DIP + 0x1240)
#define DIP_GGM_CTRL			(DIP + 0x1480)

/* A single pass-2 run takes 768 pixels of width at most */
#define MT6797_DIP_STRIPE		704
#define MT6797_DIP_OVERLAP		16

#define SMI_LARB_MMU_EN			0xfc0
#define  SMI_LARB_MMU_EN_IMGO		BIT(0)
#define  SMI_LARB_MMU_EN_RRZO		BIT(1)
#define  SMI_LARB_MMU_EN_CAMSV		GENMASK(8, 6)

/* MediaTek's packed 10-bit Bayer, as the ISP's own outputs store it */
#define V4L2_PIX_FMT_MTISP_SBGGR10	v4l2_fourcc('M', 'B', 'B', 'A')
#define V4L2_PIX_FMT_MTISP_SGBRG10	v4l2_fourcc('M', 'B', 'G', 'A')
#define V4L2_PIX_FMT_MTISP_SGRBG10	v4l2_fourcc('M', 'B', 'g', 'A')
#define V4L2_PIX_FMT_MTISP_SRGGB10	v4l2_fourcc('M', 'B', 'R', 'A')

#define MT6797_SENINF_NUM_MCLK		3

/* One pixel per clock was seen working at 203 Mpixel/s and losing data at 410 */
#define MT6797_CAM_1PIX_MAX_RATE	250000000ULL
#define MT6797_SENINF_NUM_PORTS		2

struct mt6797_seninf;

struct mt6797_mclk {
	struct clk_hw hw;
	struct mt6797_seninf *seninf;
	void __iomem *base;
	unsigned int div;
};

struct mt6797_cam_port_info {
	u8 seninf;		/* SENINF instance behind this CSI port */
	u16 ana[2];		/* its analogue sub-blocks */
	u32 csi2_800[3];	/* +0x800..0x808, repeated at +0x844 */
	u32 csi2_ctl;
};

static const struct mt6797_cam_port_info mt6797_cam_ports[MT6797_SENINF_NUM_PORTS] = {
	{	/* CSI0, four lanes */
		.seninf = 0, .ana = { 0x000, 0x200 },
		.csi2_800 = { 0x1100000d, 0x00055100, 0x00007900 },
		.csi2_ctl = 0x0d89617f,
	}, {	/* CSI1, two lanes */
		.seninf = 1, .ana = { 0x400, 0x600 },
		.csi2_800 = { 0x19000049, 0x00595100, 0x00000500 },
		.csi2_ctl = 0x0d8961f3,
	},
};

/*
 * Tuning of one camera module, loaded as a firmware file: the ISP register
 * words of the manufacturer's own tuning for that module, extracted from the
 * phone's stock software by the installer. Little-endian words on disk.
 */
#define MT6797_TUNING_MAGIC		0x5437394d	/* "M97T" */
#define MT6797_TUNING_POLY_CCM		BIT(0)
#define MT6797_TUNING_LIGHTS		4

struct mt6797_cam_tuning {
	u32 magic;
	u32 version;
	u32 sensor_id;
	u32 flags;
	u32 obc[8];
	u32 udm[19];
	/* Light sources in ascending order of red gain over blue gain */
	u32 g2g[MT6797_TUNING_LIGHTS][6];
	u32 light_gain[MT6797_TUNING_LIGHTS][2];	/* R, B; 512 = 1 */
	/* Matrix x 10000 as a first-order polynomial in the two gains */
	s32 poly_norm[4];	/* R mean, R deviation, B mean, B deviation */
	s32 poly[3][9];		/* constant, R term, B term */
	u32 awb_start[2];	/* daylight R, B */
	u32 ggm_rb[144];
	u32 ggm_g[144];
};

static const char * const mt6797_cam_tuning_files[MT6797_SENINF_NUM_PORTS] = {
	"mt6797-cam-rear.bin", "mt6797-cam-front.bin",
};

struct mt6797_cam_buffer {
	struct vb2_v4l2_buffer vb;
	struct list_head list;
};

struct mt6797_cam_port {
	const struct mt6797_cam_port_info *info;
	struct v4l2_subdev *sd;
	struct media_pad *pad;		/* the sensor's source pad */
};

/* The capture node, and the outputs that can run next to it on the ISP path */
enum mt6797_cam_kind {
	MT6797_CAM_MAIN,
	MT6797_CAM_RAW,		/* full-size raw while the main node is scaled */
	MT6797_CAM_NUM_KINDS,
};

#define MT6797_CAM_NUM_AUX	(MT6797_CAM_NUM_KINDS - 1)

struct mt6797_cam_chan {
	struct mt6797_seninf *seninf;
	enum mt6797_cam_kind kind;
	/* Set for a self-contained camera node: YUYV from this port's sensor */
	struct mt6797_cam_port *fixed_port;
	const struct mt6797_cam_port_info *info;	/* of the selected port */
	struct video_device vdev;
	struct media_pad pad;
	struct vb2_queue queue;
	struct mutex lock;		/* the video node and its queue */
	struct v4l2_subdev *source;
	struct media_pad *source_pad;
	struct v4l2_pix_format format;
	spinlock_t buf_lock;		/* the buffer list and @cur */
	struct list_head bufs;
	struct mt6797_cam_buffer *cur;	/* the buffer CAMSV is writing to */
	unsigned int sequence;
	unsigned int errors;		/* error interrupts since the stream started */
	bool two_pixel;
	bool isp;			/* through CAM_A instead of CAMSV */
	bool scaled;			/* from the resizer's output */
	bool yuv;			/* through pass 2: YUYV */
	u32 src_code;
	bool active;			/* an auxiliary output is enabled */
	unsigned int skip;		/* frames to pass over after enabling */
	u32 src_width, src_height;	/* what the sensor sends */
};

/* Log the exposure, white balance and focus loops of the YUV output */
static bool debug3a;
module_param(debug3a, bool, 0644);
/* Which parts of a tuning file are used: black level 1, demosaic 2, matrix 4, gamma 8 */
static unsigned int tuning_mask = 0xf;
module_param(tuning_mask, uint, 0644);

struct mt6797_cam_asc {
	struct v4l2_async_connection asc;
	unsigned int port;
};

struct mt6797_seninf {
	struct device *dev;
	void __iomem *base;
	void __iomem *camsv;
	void __iomem *cam;	/* CAM_A; NULL if the device tree has none */
	void __iomem *img;	/* image system with DIP_A; NULL likewise */
	void __iomem *rx;
	void __iomem *larb;
	struct clk_bulk_data *clks;
	int num_clks;
	struct mt6797_mclk mclk[MT6797_SENINF_NUM_MCLK];

	struct media_device mdev;
	struct v4l2_device v4l2_dev;
	struct v4l2_async_notifier notifier;
	struct mt6797_cam_port ports[MT6797_SENINF_NUM_PORTS];
	struct mt6797_cam_chan chan;
	struct mt6797_cam_chan aux[MT6797_CAM_NUM_AUX];
	struct mt6797_cam_chan cams[MT6797_SENINF_NUM_PORTS];
	int irq;
	int cam_irq;
	int dip_irq;
	/* Pass 2: pass 1 writes Bayer frames to two buffers in turn */
	void *p1_buf[2];
	dma_addr_t p1_dma[2];
	size_t p1_size;
	u32 p1_bpl;
	unsigned int p1_cur;		/* being written; under the main buf_lock */
	unsigned int p1_ready;
	bool dip_busy;
	u32 *cq;
	dma_addr_t cq_dma;
	struct completion dip_done;
	struct workqueue_struct *wq;
	struct work_struct dip_work;
	u32 wb_gain[3];			/* R, G, B; 512 = 1 */
	struct mt6797_cam_tuning *tunings[MT6797_SENINF_NUM_PORTS];
	const struct mt6797_cam_tuning *tuning;	/* of the running stream */
	u32 ccm_gain[2];		/* gains the colour matrix was made for */
	/* The camera nodes' controls; the loops read them once per frame */
	struct v4l2_ctrl_handler ctrls;
	struct {
		struct v4l2_ctrl *exposure_auto, *exposure_abs, *gain, *bias;
		struct v4l2_ctrl *lock;
		struct v4l2_ctrl *awb, *red, *blue;
		struct v4l2_ctrl *focus_auto, *focus_abs, *focus_status;
	} c;
	bool af_request;		/* a search was asked for */
	s32 man_exposure, man_iso;	/* manual exposure: 100 us units, ISO */
	bool af_manual_hold;		/* keep a search's result over the manual position */
	u32 line_ns;			/* the sensor's line time */
	u8 *aao_buf;
	dma_addr_t aao_dma;
	struct v4l2_ctrl *ctrl_exposure, *ctrl_gain;
	unsigned int stats_frame;
	u32 *afo_buf;
	dma_addr_t afo_dma;
	struct v4l2_subdev *lens;	/* while a stream with autofocus runs */
	struct v4l2_ctrl *ctrl_focus;
	enum { MT6797_AF_SCAN, MT6797_AF_TRACK } af_state;
	unsigned int af_wait, af_changed;
	s32 af_pos, af_best_pos;
	u64 af_best, af_ref;
	u32 stats[4];			/* last means: R, G, B, luma */
	struct mt6797_cam_chan *streaming;	/* set while the capture path runs */
	struct mutex stream_lock;		/* @streaming */
};

/* -------------------------------------------------------------------------
 * Sensor master clocks
 */

#define to_mclk(_hw) container_of(_hw, struct mt6797_mclk, hw)

static int mt6797_mclk_prepare(struct clk_hw *hw)
{
	struct mt6797_mclk *mclk = to_mclk(hw);
	struct mt6797_seninf *seninf = mclk->seninf;
	u32 val, ck;
	int ret;

	ret = clk_bulk_prepare_enable(seninf->num_clks, seninf->clks);
	if (ret)
		return ret;

	val = readl(mclk->base + SENINF_CTRL);
	writel(val | SENINF_CTRL_SENINF_EN, mclk->base + SENINF_CTRL);

	ck = FIELD_PREP(TG1_SEN_CK_CLKCNT, mclk->div - 1) |
	     FIELD_PREP(TG1_SEN_CK_CLKRS, 0) |
	     FIELD_PREP(TG1_SEN_CK_CLKFL, mclk->div / 2);
	writel(ck, mclk->base + SENINF_TG1_SEN_CK);

	val = readl(mclk->base + SENINF_TG1_PH_CNT) & ~TG1_PH_CNT_TGCLK_SEL;
	val |= FIELD_PREP(TG1_PH_CNT_TGCLK_SEL, TG1_PH_CNT_TGCLK_SEL_48M) |
	       TG1_PH_CNT_PCEN | TG1_PH_CNT_ADCLK_EN;
	writel(val, mclk->base + SENINF_TG1_PH_CNT);

	return 0;
}

static void mt6797_mclk_unprepare(struct clk_hw *hw)
{
	struct mt6797_mclk *mclk = to_mclk(hw);
	struct mt6797_seninf *seninf = mclk->seninf;
	u32 val;

	val = readl(mclk->base + SENINF_TG1_PH_CNT);
	writel(val & ~(TG1_PH_CNT_ADCLK_EN | TG1_PH_CNT_PCEN),
	       mclk->base + SENINF_TG1_PH_CNT);
	val = readl(mclk->base + SENINF_CTRL);
	writel(val & ~SENINF_CTRL_SENINF_EN, mclk->base + SENINF_CTRL);

	clk_bulk_disable_unprepare(seninf->num_clks, seninf->clks);
}

static unsigned long mt6797_mclk_recalc_rate(struct clk_hw *hw,
					     unsigned long parent_rate)
{
	return parent_rate / to_mclk(hw)->div;
}

static int mt6797_mclk_determine_rate(struct clk_hw *hw,
				      struct clk_rate_request *req)
{
	unsigned int div;

	if (!req->rate)
		return -EINVAL;
	div = clamp(DIV_ROUND_CLOSEST(req->best_parent_rate, req->rate), 2UL, 64UL);
	req->rate = req->best_parent_rate / div;

	return 0;
}

static int mt6797_mclk_set_rate(struct clk_hw *hw, unsigned long rate,
				unsigned long parent_rate)
{
	struct mt6797_mclk *mclk = to_mclk(hw);

	/* Takes effect with the next prepare; sensors set the rate first */
	mclk->div = clamp(DIV_ROUND_CLOSEST(parent_rate, rate), 2UL, 64UL);

	return 0;
}

static const struct clk_ops mt6797_mclk_ops = {
	.prepare = mt6797_mclk_prepare,
	.unprepare = mt6797_mclk_unprepare,
	.recalc_rate = mt6797_mclk_recalc_rate,
	.determine_rate = mt6797_mclk_determine_rate,
	.set_rate = mt6797_mclk_set_rate,
};

static struct clk_hw *mt6797_seninf_clk_get(struct of_phandle_args *args,
					    void *data)
{
	struct mt6797_seninf *seninf = data;

	if (args->args[0] >= MT6797_SENINF_NUM_MCLK)
		return ERR_PTR(-EINVAL);

	return &seninf->mclk[args->args[0]].hw;
}

static int mt6797_seninf_register_mclk(struct mt6797_seninf *seninf)
{
	static const struct clk_parent_data parent = { .fw_name = "camtg" };
	struct device *dev = seninf->dev;
	int i, ret;

	for (i = 0; i < MT6797_SENINF_NUM_MCLK; i++) {
		struct mt6797_mclk *mclk = &seninf->mclk[i];
		struct clk_init_data init = {
			.ops = &mt6797_mclk_ops,
			.parent_data = &parent,
			.num_parents = 1,
			.flags = CLK_SET_RATE_GATE,
		};

		init.name = devm_kasprintf(dev, GFP_KERNEL, "cam_mclk%d", i);
		if (!init.name)
			return -ENOMEM;

		mclk->seninf = seninf;
		mclk->base = seninf->base + i * SENINF_STRIDE;
		mclk->div = 2;
		mclk->hw.init = &init;
		ret = devm_clk_hw_register(dev, &mclk->hw);
		if (ret)
			return dev_err_probe(dev, ret, "cannot register %s\n",
					     init.name);
	}

	return devm_of_clk_add_hw_provider(dev, mt6797_seninf_clk_get, seninf);
}

/*
 * The sensors deliver RAW10. CAMSV stores it either whole, in 16-bit words,
 * or reduced to its upper 8 bits. The 16-bit formats come first: they are the
 * default for each bus code.
 */
static const struct mt6797_cam_format {
	u32 code;
	u32 fourcc;
	u8 bpp;		/* bytes per pixel in memory; 0: packed, 10 bits */
	u8 pak;		/* CAMSV packer mode */
} mt6797_cam_formats[] = {
	{ MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_SBGGR10, 2, CAMSV_PAK_UNPACK_10_IN_16 },
	{ MEDIA_BUS_FMT_SGBRG10_1X10, V4L2_PIX_FMT_SGBRG10, 2, CAMSV_PAK_UNPACK_10_IN_16 },
	{ MEDIA_BUS_FMT_SGRBG10_1X10, V4L2_PIX_FMT_SGRBG10, 2, CAMSV_PAK_UNPACK_10_IN_16 },
	{ MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_SRGGB10, 2, CAMSV_PAK_UNPACK_10_IN_16 },
	{ MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_SBGGR8, 1, CAMSV_PAK_8 },
	{ MEDIA_BUS_FMT_SGBRG10_1X10, V4L2_PIX_FMT_SGBRG8, 1, CAMSV_PAK_8 },
	{ MEDIA_BUS_FMT_SGRBG10_1X10, V4L2_PIX_FMT_SGRBG8, 1, CAMSV_PAK_8 },
	{ MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_SRGGB8, 1, CAMSV_PAK_8 },
	/* Through the ISP's pass 1 */
	{ MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_MTISP_SBGGR10, 0, 0 },
	{ MEDIA_BUS_FMT_SGBRG10_1X10, V4L2_PIX_FMT_MTISP_SGBRG10, 0, 0 },
	{ MEDIA_BUS_FMT_SGRBG10_1X10, V4L2_PIX_FMT_MTISP_SGRBG10, 0, 0 },
	{ MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_MTISP_SRGGB10, 0, 0 },
};

static bool mt6797_cam_is_yuv(u32 fourcc)
{
	return fourcc == V4L2_PIX_FMT_YUYV;
}

/* The ISP's name for the colour of the first pixel */
static u32 mt6797_cam_pix_id(u32 code)
{
	switch (code) {
	case MEDIA_BUS_FMT_SBGGR10_1X10:
		return 0;
	case MEDIA_BUS_FMT_SGBRG10_1X10:
		return 1;
	case MEDIA_BUS_FMT_SGRBG10_1X10:
		return 2;
	default:
		return 3;
	}
}

static const struct mt6797_cam_format *mt6797_cam_find_format(u32 fourcc)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(mt6797_cam_formats); i++)
		if (mt6797_cam_formats[i].fourcc == fourcc)
			return &mt6797_cam_formats[i];
	return NULL;
}

/* -------------------------------------------------------------------------
 * Hardware: receiver, SENINF, CAMSV
 */

static void mt6797_cam_rx_setup(struct mt6797_seninf *seninf,
				const struct mt6797_cam_port_info *info, bool on)
{
	void __iomem *si = seninf->base + info->seninf * SENINF_STRIDE;
	unsigned int i;
	u32 val;

	for (i = 0; i < 2; i++) {
		void __iomem *ana = seninf->rx + info->ana[i];

		if (on)
			val = i ? MIPI_RX_ANA00_ON_B : MIPI_RX_ANA00_ON_A;
		else
			val = MIPI_RX_ANA00_IDLE;
		writel(val, ana + MIPI_RX_ANA00);
		writel(on ? MIPI_RX_ANA04_ON : MIPI_RX_ANA04_IDLE,
		       ana + MIPI_RX_ANA04);
		val = on ? MIPI_RX_ANA18_ON : MIPI_RX_ANA18_IDLE;
		writel(val, ana + MIPI_RX_ANA18);
		writel(val, ana + MIPI_RX_ANA18 + 4);
		writel(val, ana + MIPI_RX_ANA18 + 8);
	}
	if (on)
		usleep_range(1000, 2000);

	for (i = 0; i < 3; i++) {
		val = on ? info->csi2_800[i] : 0;
		writel(val, si + SENINF_CSI2_800 + i * 4);
		writel(val, si + SENINF_CSI2_844 + i * 4);
	}
	writel(on ? 0x00000002 : 0, si + SENINF_CSI2_838);
	writel(on ? 0x00001541 : 0, si + SENINF_CSI2_83C);
	writel(FIELD_PREP(CSI2_LNRD_TIMING_SETTLE, on ? SENINF_CSI2_SETTLE : 0x20),
	       si + SENINF_CSI2_LNRD_TIMING);
	writel(on ? 0x8000001a : 0, si + SENINF_CSI2_A18);
	writel(on ? 0x0000001f : 0x0000071f, si + SENINF_CSI2_B10);
	writel(on ? info->csi2_ctl : SENINF_CSI2_CTL_IDLE, si + SENINF_CSI2_CTL);

	/* The enable bit is shared with the sensor's master clock: leave it set */
	val = readl(si + SENINF_CTRL);
	if (on)
		writel(val | SENINF_CTRL_SENINF_EN, si + SENINF_CTRL);
	writel(on ? SENINF_CTRL_EXT_CSI2_IP_EN : 0, si + SENINF_CTRL_EXT);
}

static void mt6797_cam_mux_setup(struct mt6797_seninf *seninf,
				 const struct mt6797_cam_port_info *info, bool on,
				 bool two_pixel)
{
	void __iomem *top = seninf->base;
	u32 ctrl = SENINF_MUX_CTRL_CSI2_1PIX;
	u32 val;

	if (!on) {
		writel(SENINF_MUX_CTRL_IDLE, top + SENINF_MUX_CTRL);
		writel(0, top + SENINF_MUX_CTRL_EXT);
		writel(0x76543210, top + SENINF_TOP_CAM_MUX_CTRL);
		return;
	}

	val = readl(top + SENINF_TOP_CTRL);
	writel(val | SENINF_TOP_CTRL_PCLK_EN, top + SENINF_TOP_CTRL);
	/* Mux 0 takes this port's SENINF and feeds every capture target */
	val = readl(top + SENINF_TOP_MUX_CTRL) & ~0xf;
	writel(val | info->seninf, top + SENINF_TOP_MUX_CTRL);
	writel(0, top + SENINF_TOP_CAM_MUX_CTRL);

	if (two_pixel)
		ctrl |= SENINF_MUX_CTRL_PIX_SEL;
	writel(1, top + SENINF_MUX_CTRL_EXT);
	writel(ctrl, top + SENINF_MUX_CTRL);
	writel(0x8000007f, top + SENINF_MUX_INTEN);
	writel(ctrl | SENINF_MUX_CTRL_SW_RST, top + SENINF_MUX_CTRL);
	udelay(1);
	writel(ctrl, top + SENINF_MUX_CTRL);
}

/* Pixels per second while a line is being sent: what the receiver has to take */
static bool mt6797_cam_needs_two_pixel(struct mt6797_cam_chan *chan)
{
	struct v4l2_ctrl_handler *hdl = chan->source->ctrl_handler;
	struct v4l2_ctrl *rate, *hblank;
	u64 line_rate;

	if (!hdl)
		return false;
	rate = v4l2_ctrl_find(hdl, V4L2_CID_PIXEL_RATE);
	hblank = v4l2_ctrl_find(hdl, V4L2_CID_HBLANK);
	if (!rate || !hblank)
		return false;
	line_rate = v4l2_ctrl_g_ctrl_int64(rate) * chan->src_width;
	line_rate = div_u64(line_rate,
			    chan->src_width + v4l2_ctrl_g_ctrl(hblank));

	return line_rate > MT6797_CAM_1PIX_MAX_RATE;
}

static int mt6797_cam_camsv_setup(struct mt6797_cam_chan *chan, dma_addr_t addr)
{
	struct mt6797_seninf *seninf = chan->seninf;
	void __iomem *sv = seninf->camsv;
	u32 val;
	int ret;

	val = readl(seninf->larb + SMI_LARB_MMU_EN);
	writel(val & ~SMI_LARB_MMU_EN_CAMSV, seninf->larb + SMI_LARB_MMU_EN);

	writel(CAMSV_CLK_EN_ALL, sv + CAMSV_CLK_EN);
	writel(0, sv + CAMSV_TG_SEN_MODE);
	writel(chan->format.width << 16, sv + CAMSV_TG_SEN_GRAB_PXL);
	writel(chan->format.height << 16, sv + CAMSV_TG_SEN_GRAB_LIN);
	writel(0x1000, sv + CAMSV_TG_PATH_CFG);

	writel(CAMSV_SW_CTL_SW_RST, sv + CAMSV_SW_CTL);
	writel(0, sv + CAMSV_SW_CTL);
	writel(CAMSV_SW_CTL_IMGO_RST_TRIG, sv + CAMSV_SW_CTL);
	ret = readl_poll_timeout(sv + CAMSV_SW_CTL, val,
				 val == (CAMSV_SW_CTL_IMGO_RST_TRIG |
					 CAMSV_SW_CTL_IMGO_RST_ST), 10, 1000);
	writel(0, sv + CAMSV_SW_CTL);
	if (ret) {
		dev_err(seninf->dev, "CAMSV does not come out of reset\n");
		return ret;
	}

	readl(sv + CAMSV_INT_STATUS);	/* clears on read */
	/*
	 * The error interrupts come on with the first complete frame: one
	 * overrun is reported around every stream start (a partial first
	 * frame), and an error switches them off for the rest of the stream.
	 */
	writel(CAMSV_INT_PASS1_DONE, sv + CAMSV_INT_EN);

	writel(CAMSV_MODULE_EN_DB_EN | CAMSV_MODULE_EN_PAK_EN |
	       CAMSV_MODULE_EN_TG_EN, sv + CAMSV_MODULE_EN);
	writel(CAMSV_FMT_SEL_RAW10, sv + CAMSV_FMT_SEL);
	writel(mt6797_cam_find_format(chan->format.pixelformat)->pak |
	       (chan->two_pixel ? CAMSV_PAK_DBL_MODE : 0), sv + CAMSV_PAK);

	writel(chan->format.bytesperline - 1, sv + CAMSV_IMGO_XSIZE);
	writel(chan->format.height - 1, sv + CAMSV_IMGO_YSIZE);
	writel(CAMSV_IMGO_STRIDE_BUS_SIZE | chan->format.bytesperline |
	       (chan->two_pixel ? CAMSV_IMGO_STRIDE_BUS_SIZE_EN : 0),
	       sv + CAMSV_IMGO_STRIDE);
	writel(0x80000080, sv + CAMSV_IMGO_CON);
	writel(0x00020200, sv + CAMSV_IMGO_CON2);
	writel(0, sv + CAMSV_IMGO_OFST_ADDR);
	writel(0, sv + CAMSV_FBC_IMGO_CTL1);	/* no frame buffer control */
	writel(lower_32_bits(addr), sv + CAMSV_IMGO_BASE_ADDR);

	writel(CAMSV_TG_SEN_MODE_CMOS_EN |
	       (chan->two_pixel ? CAMSV_TG_SEN_MODE_DBL_DATA_BUS : 0),
	       sv + CAMSV_TG_SEN_MODE);
	writel(CAMSV_MODULE_EN_DB_EN | CAMSV_MODULE_EN_PAK_EN |
	       CAMSV_MODULE_EN_TG_EN | CAMSV_MODULE_EN_IMGO_EN,
	       sv + CAMSV_MODULE_EN);
	writel(CAMSV_TG_VF_CON_VFDATA_EN, sv + CAMSV_TG_VF_CON);

	return 0;
}

static void mt6797_cam_camsv_stop(struct mt6797_seninf *seninf)
{
	void __iomem *sv = seninf->camsv;

	writel(0, sv + CAMSV_INT_EN);
	writel(0, sv + CAMSV_TG_VF_CON);
	writel(0, sv + CAMSV_TG_SEN_MODE);
	writel(CAMSV_MODULE_EN_DB_EN, sv + CAMSV_MODULE_EN);
	readl(sv + CAMSV_INT_STATUS);
}

static void mt6797_cam_isp_set_wb(struct mt6797_seninf *seninf)
{
	void __iomem *cam = seninf->cam;

	writel(seninf->wb_gain[2] | seninf->wb_gain[1] << 16, cam + CAM_RPG_GAIN_1);
	writel(seninf->wb_gain[1] | seninf->wb_gain[0] << 16, cam + CAM_RPG_GAIN_2);
}

/* The AE/AWB statistics of the (binned) frame of @w x @h in front of the resizer */
static void mt6797_cam_isp_stats_setup(struct mt6797_seninf *seninf, u32 w, u32 h)
{
	static const u32 awb[] = {	/* from GAIN1_0 */
		0x02000200, 0x00000200, 0x0fff0fff, 0x00000fff, 0x00010101,
		0x00fefefe,
	};
	static const u32 ae[] = {	/* from HST_CTL: no histograms, plain luma */
		0, 0x02000200, 0x00000200, 0x0fff0fff, 0x00000fff,
		0x00000200, 0, 0x00000200, 0, 0x00090200,
		0x60402010, 0x00000080, 0, 0, 0, 0, 0, 0, 0x000000ff,
	};
	void __iomem *cam = seninf->cam;
	u32 pw = (w / MT6797_AAO_NX) & ~1U, ph = (h / MT6797_AAO_NY) & ~1U;
	u32 ox = (w - pw * MT6797_AAO_NX) / 2, oy = (h - ph * MT6797_AAO_NY) / 2;
	u32 pix = pw * ph;
	unsigned int i;

	writel(oy << 16 | ox, cam + CAM_AWB_WIN_ORG);
	writel(ph << 16 | pw, cam + CAM_AWB_WIN_SIZE);
	writel(ph << 16 | pw, cam + CAM_AWB_WIN_PIT);
	writel(MT6797_AAO_NY << 16 | MT6797_AAO_NX, cam + CAM_AWB_WIN_NUM);
	for (i = 0; i < ARRAY_SIZE(awb); i++)
		writel(awb[i], cam + CAM_AWB_GAIN1_0 + 4 * i);
	/* Reciprocals of the pixels per colour in a window: sums to averages */
	writel(DIV_ROUND_CLOSEST(1U << 24, pix / 4), cam + CAM_AWB_GAIN1_0 + 0x18);
	writel(DIV_ROUND_CLOSEST(1U << 24, pix / 2), cam + CAM_AWB_GAIN1_0 + 0x1c);
	writel(DIV_ROUND_CLOSEST(1U << 24, pix / 4), cam + CAM_AWB_GAIN1_0 + 0x20);
	writel(0x14, cam + CAM_AWB_GAIN1_0 + 0x24);
	writel(0x100, cam + CAM_AWB_GAIN1_0 + 0x28);
	for (i = 0; i < 20; i++)
		writel(0, cam + CAM_AWB_L0_X + 4 * i);
	writel(0x400, cam + CAM_AWB_MOTION_THR);
	for (i = 0; i < ARRAY_SIZE(ae); i++)
		writel(ae[i], cam + CAM_AE_HST_CTL + 4 * i);
	for (; i < 31; i++)
		writel(0, cam + CAM_AE_HST_CTL + 4 * i);

	writel(0, cam + CAM_FBC_AAO_CTL1);
	writel(MT6797_AAO_SIZE - 1, cam + CAM_AAO_XSIZE);
	writel(0, cam + CAM_AAO_YSIZE);
	writel(MT6797_AAO_SIZE, cam + CAM_AAO_STRIDE);
	writel(0x80000040, cam + CAM_AAO_CON);
	writel(0x00200020, cam + CAM_AAO_CON + 4);
	writel(0x00200020, cam + CAM_AAO_CON + 8);
	writel(lower_32_bits(seninf->aao_dma), cam + CAM_AAO_BASE_ADDR);
}

/* Contrast statistics of the (binned) frame of @w x @h, from its middle */
static void mt6797_cam_isp_af_setup(struct mt6797_seninf *seninf, u32 w, u32 h)
{
	static const u32 af[] = {	/* the vendor's filter set, from AF_CON */
		0x00301731, 0x00010001, 0x00f00001,
		0x242b240f, 0x00020a16, 0, 0x242b240f, 0x00020a16, 0,
		0x01000100, 0x07000700,
	};
	void __iomem *cam = seninf->cam;
	u32 x = ((w - MT6797_AFO_NX * MT6797_AFO_BLOCK) / 2) & ~1U;
	u32 y = ((h - MT6797_AFO_NY * MT6797_AFO_BLOCK) / 2) & ~1U;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(af); i++)
		writel(af[i], cam + CAM_AF_CON + 4 * i);
	writel(w, cam + CAM_AF_SIZE);
	writel(y << 16 | x, cam + CAM_AF_VLD);
	writel(MT6797_AFO_BLOCK << 16 | MT6797_AFO_BLOCK, cam + CAM_AF_BLK_0);
	writel(MT6797_AFO_NY << 16 | MT6797_AFO_NX, cam + CAM_AF_BLK_1);
	writel(0x10, cam + CAM_SGG1_PGN);
	writel(0x3e2b1d14, cam + CAM_SGG1_PGN + 4);
	writel(0x00b47e58, cam + CAM_SGG1_PGN + 8);

	writel(0, cam + CAM_FBC_AFO_CTL1);
	writel(MT6797_AFO_NX * 16 - 1, cam + CAM_AFO_XSIZE);
	writel(MT6797_AFO_NY - 1, cam + CAM_AFO_YSIZE);
	writel(MT6797_AFO_NX * 16, cam + CAM_AFO_STRIDE);
	writel(0x80000080, cam + CAM_AFO_CON);
	writel(0x00400040, cam + CAM_AFO_CON + 4);
	writel(0x00400040, cam + CAM_AFO_CON + 8);
	writel(lower_32_bits(seninf->afo_dma), cam + CAM_AFO_BASE_ADDR);
}

/*
 * Contrast autofocus: step the lens through its range, keep the position with
 * the highest horizontal high-pass sum, then watch for the sum to change by
 * much for half a second and search again. A lens step is judged three frames
 * later (the move, and the frame in flight).
 */
static void mt6797_cam_af(struct mt6797_seninf *seninf)
{
	u64 fv = 0;
	unsigned int i;

	for (i = 0; i < MT6797_AFO_NX * MT6797_AFO_NY; i++)
		fv += seninf->afo_buf[4 * i + 1] & GENMASK(29, 0);

	bool continuous = v4l2_ctrl_g_ctrl(seninf->c.focus_auto) &&
			  !(v4l2_ctrl_g_ctrl(seninf->c.lock) & V4L2_LOCK_FOCUS);

	if (seninf->af_request) {
		/* One search, whatever the mode */
		seninf->af_request = false;
		seninf->af_state = MT6797_AF_SCAN;
		seninf->af_best = 0;
		seninf->af_pos = MT6797_AF_MIN;
		seninf->af_wait = 4;
		v4l2_ctrl_s_ctrl(seninf->ctrl_focus, seninf->af_pos);
		return;
	}

	if (seninf->af_wait) {
		if (!--seninf->af_wait && seninf->af_state == MT6797_AF_TRACK)
			seninf->af_ref = fv;
		return;
	}

	if (seninf->af_state == MT6797_AF_TRACK &&
	    !v4l2_ctrl_g_ctrl(seninf->c.focus_auto)) {
		/* Manual focus: the lens follows the control, once settled */
		s32 pos = v4l2_ctrl_g_ctrl(seninf->c.focus_abs);

		if (pos != seninf->af_pos && !seninf->af_manual_hold) {
			seninf->af_pos = pos;
			v4l2_ctrl_s_ctrl(seninf->ctrl_focus, pos);
		}
		return;
	}

	if (seninf->af_state == MT6797_AF_SCAN) {
		if (fv > seninf->af_best) {
			seninf->af_best = fv;
			seninf->af_best_pos = seninf->af_pos;
		}
		seninf->af_pos += MT6797_AF_STEP;
		if (seninf->af_pos > MT6797_AF_MAX) {
			seninf->af_pos = seninf->af_best_pos;
			seninf->af_manual_hold = true;
			seninf->af_state = MT6797_AF_TRACK;
			seninf->af_changed = 0;
			seninf->af_wait = 6;
			if (debug3a)
				dev_info(seninf->dev, "af: lens at %d, sum %llu\n",
					 seninf->af_pos, seninf->af_best);
		} else {
			seninf->af_wait = 3;
		}
		v4l2_ctrl_s_ctrl(seninf->ctrl_focus, seninf->af_pos);
		return;
	}

	if (!continuous)
		return;
	if (fv * 10 < seninf->af_ref * 6 || fv * 10 > seninf->af_ref * 16) {
		if (++seninf->af_changed < 15)
			return;
		seninf->af_state = MT6797_AF_SCAN;
		seninf->af_best = 0;
		seninf->af_pos = MT6797_AF_MIN;
		seninf->af_wait = 4;
		v4l2_ctrl_s_ctrl(seninf->ctrl_focus, seninf->af_pos);
	} else {
		seninf->af_changed = 0;
	}
}

/*
 * Automatic exposure and white balance, once per processed frame. Exposure:
 * the mean luma is steered to a target with the sensor's exposure time first
 * and its gain after that; the sensor takes two frames to follow, so it is
 * touched every fourth frame. White balance: grey world over the windows that
 * are neither dark nor clipped.
 */
static void mt6797_cam_3a(struct mt6797_seninf *seninf)
{
	struct v4l2_ctrl *ce = seninf->ctrl_exposure, *cg = seninf->ctrl_gain;
	u32 lock = v4l2_ctrl_g_ctrl(seninf->c.lock);
	const u8 *p = seninf->aao_buf;
	u32 sr = 0, sg = 0, sb = 0, sy = 0, n = 0, x, y;

	for (y = 0; y < MT6797_AAO_NY; y++, p += MT6797_AAO_NX * 5) {
		for (x = 0; x < MT6797_AAO_NX; x++) {
			const u8 *w = p + 4 * x;

			sy += p[4 * MT6797_AAO_NX + x];
			if (w[1] < 8 || w[0] > 240 || w[1] > 240 || w[2] > 240)
				continue;
			sr += w[0];
			sg += w[1];
			sb += w[2];
			n++;
		}
	}
	sy /= MT6797_AAO_NX * MT6797_AAO_NY;
	if (n) {
		seninf->stats[0] = sr * 16 / n;
		seninf->stats[1] = sg * 16 / n;
		seninf->stats[2] = sb * 16 / n;
	}
	seninf->stats[3] = sy;
	seninf->stats_frame++;
	if (seninf->ctrl_focus)
		mt6797_cam_af(seninf);
	if (debug3a && !(seninf->stats_frame % 30))
		dev_info(seninf->dev,
			 "3a: luma %u, R/G/B x16 %u/%u/%u in %u windows; gains %u/%u, exposure %d gain %d\n",
			 sy, seninf->stats[0], seninf->stats[1], seninf->stats[2], n,
			 seninf->wb_gain[0], seninf->wb_gain[2],
			 seninf->ctrl_exposure ? v4l2_ctrl_g_ctrl(seninf->ctrl_exposure) : 0,
			 seninf->ctrl_gain ? v4l2_ctrl_g_ctrl(seninf->ctrl_gain) : 0);

	if (!v4l2_ctrl_g_ctrl(seninf->c.awb)) {
		u32 r = v4l2_ctrl_g_ctrl(seninf->c.red);
		u32 b = v4l2_ctrl_g_ctrl(seninf->c.blue);

		if (r != seninf->wb_gain[0] || b != seninf->wb_gain[2]) {
			seninf->wb_gain[0] = r;
			seninf->wb_gain[2] = b;
			mt6797_cam_isp_set_wb(seninf);
		}
	} else if (!(lock & V4L2_LOCK_WHITE_BALANCE) &&
		   n > MT6797_AAO_NX * MT6797_AAO_NY / 16 && sr && sb) {
		u32 gr = clamp(sg * 512 / sr, 300U, 2040U);
		u32 gb = clamp(sg * 512 / sb, 300U, 2040U);

		seninf->wb_gain[0] += ((int)gr - (int)seninf->wb_gain[0]) / 4;
		seninf->wb_gain[2] += ((int)gb - (int)seninf->wb_gain[2]) / 4;
		mt6797_cam_isp_set_wb(seninf);
	}

	if (!ce || !cg)
		return;
	if (v4l2_ctrl_g_ctrl(seninf->c.exposure_auto) == V4L2_EXPOSURE_MANUAL) {
		/* The time control counts 100 us, the gain control ISO */
		u64 lines = (u64)seninf->man_exposure * 100000;
		s32 exp, gain;

		exp = clamp_t(u64, div_u64(lines, max(seninf->line_ns, 1U)),
			      ce->minimum, ce->maximum);
		gain = clamp_t(s64, seninf->man_iso * cg->minimum / MT6797_ISO_BASE,
			       cg->minimum, cg->maximum);
		if (exp != v4l2_ctrl_g_ctrl(ce))
			v4l2_ctrl_s_ctrl(ce, exp);
		if (gain != v4l2_ctrl_g_ctrl(cg))
			v4l2_ctrl_s_ctrl(cg, gain);
	} else if (!(lock & V4L2_LOCK_EXPOSURE) && !(seninf->stats_frame % 4)) {
		/* Half a stop per step of the bias menu, -2 to +2 */
		static const u8 targets[] = { 12, 16, 23, 33, 46, 65, 92, 130, 184 };
		u32 target = targets[v4l2_ctrl_g_ctrl(seninf->c.bias)];
		u32 luma = max(sy, 1U);
		s32 exp = v4l2_ctrl_g_ctrl(ce), gain = v4l2_ctrl_g_ctrl(cg);
		u64 total;
		u32 ratio;

		if (luma * 8 > target * 7 && luma * 8 < target * 9)
			return;
		ratio = clamp(target * 1024U / luma, 400U, 2560U);
		total = (u64)exp * gain * ratio >> 10;
		exp = clamp_t(u64, div_u64(total, cg->minimum), ce->minimum,
			      ce->maximum);
		gain = clamp_t(u64, div_u64(total, exp), cg->minimum, cg->maximum);
		v4l2_ctrl_s_ctrl(ce, exp);
		v4l2_ctrl_s_ctrl(cg, gain);
	}
}

static void mt6797_cam_isp_imgo_setup(struct mt6797_seninf *seninf,
				      u32 bytesperline, u32 height,
				      dma_addr_t addr)
{
	void __iomem *cam = seninf->cam;

	writel(0, cam + CAM_FBC_IMGO_CTL1);	/* no frame buffer control */
	writel(bytesperline - 1, cam + CAM_IMGO_XSIZE);
	writel(height - 1, cam + CAM_IMGO_YSIZE);
	writel(bytesperline, cam + CAM_IMGO_STRIDE);
	writel(0, cam + CAM_IMGO_CROP);
	writel(0x80000100, cam + CAM_IMGO_CON);
	writel(0x00400040, cam + CAM_IMGO_CON2);
	writel(0x00400040, cam + CAM_IMGO_CON3);
	writel(0, cam + CAM_IMGO_OFST_ADDR);
	writel(lower_32_bits(addr), cam + CAM_IMGO_BASE_ADDR);
}

/*
 * The resizer's filter table for a ratio, as MediaTek's HAL picks it: 31 for
 * 1:1, then sharper to softer from 0.9 down to the limit of 0.25.
 */
static u32 mt6797_cam_rrz_table(u32 in, u32 out)
{
	static const u8 left[] = { 1, 1, 30, 30, 25, 19, 13, 8, 4, 0, 0 };
	static const u8 right[] = { 1, 1, 30, 30, 30, 24, 18, 12, 7, 3, 3 };
	u32 tenth = out * 10 / in, percent = out * 100 / in;

	if (out >= in)
		return 31;

	return min(31U, left[tenth] + ((tenth + 1) * 10 - percent) *
				      (right[tenth] - left[tenth]) / 10);
}

static int mt6797_cam_isp_setup(struct mt6797_cam_chan *chan, dma_addr_t addr)
{
	struct mt6797_seninf *seninf = chan->seninf;
	const struct mt6797_cam_format *fmt =
		mt6797_cam_find_format(chan->format.pixelformat);
	void __iomem *cam = seninf->cam;
	u32 width = chan->src_width, height = chan->src_height;
	/* What the resizer's output stores: for pass 2, packed frames of our own */
	u32 out_bpl = chan->yuv ? seninf->p1_bpl : chan->format.bytesperline;
	bool out8 = fmt && fmt->bpp;
	/* In two-pixel mode everything behind the raw output is binned 2x2 */
	unsigned int bin = chan->two_pixel ? 1 : 0;
	u32 val;
	int ret;

	val = readl(seninf->larb + SMI_LARB_MMU_EN);
	writel(val & ~(SMI_LARB_MMU_EN_IMGO | SMI_LARB_MMU_EN_RRZO |
		       SMI_LARB_MMU_EN_AAO | SMI_LARB_MMU_EN_AFO),
	       seninf->larb + SMI_LARB_MMU_EN);

	writel(0, cam + CAM_TG_SEN_MODE);
	writel(0, cam + CAM_TG_SUB_PERIOD);
	writel(0, cam + CAM_TG_VF_CON);
	writel(width << 16, cam + CAM_TG_SEN_GRAB_PXL);
	writel(height << 16, cam + CAM_TG_SEN_GRAB_LIN);
	writel(CAM_TG_ERR_CTL_GRAB_ERR_EN, cam + CAM_TG_ERR_CTL);
	writel(CAMSV_TG_SEN_MODE_CMOS_EN |
	       (chan->two_pixel ? CAMSV_TG_SEN_MODE_DBL_DATA_BUS : 0),
	       cam + CAM_TG_SEN_MODE);

	writel(CAM_CTL_SW_CTL_RST_TRIG, cam + CAM_CTL_SW_CTL);
	ret = readl_poll_timeout(cam + CAM_CTL_SW_CTL, val,
				 val & CAM_CTL_SW_CTL_RST_ST, 10, 1000);
	writel(CAM_CTL_SW_CTL_HW_RST, cam + CAM_CTL_SW_CTL);
	writel(0, cam + CAM_CTL_SW_CTL);
	if (ret) {
		dev_err(seninf->dev, "CAM_A does not come out of reset\n");
		return ret;
	}

	writel(CAM_CQ_EN_DB_EN, cam + CAM_CQ_EN);
	writel(CAM_CTL_EN_RAW | (bin ? CAM_CTL_EN_BIN : 0) |
	       (chan->scaled ? CAM_CTL_EN_RRZ | CAM_CTL_EN_PAKG : 0) |
	       (chan->yuv ? CAM_CTL_EN_OBC | CAM_CTL_EN_RPG | CAM_CTL_EN_AA : 0) |
	       (seninf->ctrl_focus ? CAM_CTL_EN_AF : 0),
	       cam + CAM_CTL_EN);
	writel(FIELD_PREP(CAM_CTL_FMT_SEL_PIX_ID, mt6797_cam_pix_id(chan->src_code)) |
	       FIELD_PREP(CAM_CTL_FMT_SEL_RRZO_FMT,
			  out8 ? CAM_RRZO_FMT_RAW8 : CAM_RRZO_FMT_RAW10) |
	       FIELD_PREP(CAM_CTL_FMT_SEL_IMGO_FMT, CAM_IMGO_FMT_RAW10) |
	       FIELD_PREP(CAM_CTL_FMT_SEL_TG_FMT, CAM_TG_FMT_RAW10) |
	       FIELD_PREP(CAM_CTL_FMT_SEL_PIX_BUS_DMXO, bin) |
	       FIELD_PREP(CAM_CTL_FMT_SEL_PIX_BUS_DMXI, bin),
	       cam + CAM_CTL_FMT_SEL);
	writel(CAM_CTL_SEL_PURE_RAW | (chan->scaled ? CAM_CTL_SEL_HDS1 : 0),
	       cam + CAM_CTL_SEL);

	readl(cam + CAM_CTL_RAW_INT_STATUS);	/* clears on read */
	writel(CAM_INT_PASS1_DONE, cam + CAM_CTL_RAW_INT_EN);
	writel(CAM_CTL_MISC_DB_EN, cam + CAM_CTL_MISC);
	writel(0, cam + CAM_DMA_FRAME_HEADER_EN);
	writel(0, cam + CAM_CTL_DMA_EN);
	writel(0, cam + CAM_CTL_SW_PASS1_DONE);
	/* Bit 31 holds the raw output back */
	writel(readl(cam + CAM_DMA_RSV1) & ~BIT(31), cam + CAM_DMA_RSV1);
	writel(0xffffffff, cam + CAM_DMA_RSV6);
	writel(readl(cam + CAM_SPECIAL_FUN_EN) | 0x61000000,
	       cam + CAM_SPECIAL_FUN_EN);

	/* The line buffers and crops behind the timing generator */
	writel(0x000f0360, cam + CAM_DMX_CTL);
	writel((width - 1) << 16, cam + CAM_DMX_CROP);
	writel(height, cam + CAM_DMX_VSIZE);
	writel(0x001f0360, cam + CAM_BMX_CTL);
	writel(((width >> bin) - 1) << 16, cam + CAM_BMX_CROP);
	writel(height >> bin, cam + CAM_BMX_VSIZE);
	writel(0x001f0240, cam + CAM_RMX_CTL);
	writel(0x001f0180, cam + CAM_PMX_CTL);
	writel(((width >> bin) - 1) << 16, cam + CAM_PMX_CROP);
	writel(height >> bin, cam + CAM_PMX_VSIZE);
	writel(((width >> bin) - 1) << 16, cam + CAM_RCP_CROP_CON1);
	writel(((height >> bin) - 1) << 16, cam + CAM_RCP_CROP_CON2);
	writel(0x00000c00, cam + CAM_BIN_CTL);
	writel(0x0c090603, cam + CAM_BIN_FTH);
	writel(0, cam + CAM_BIN_SPARE);
	writel(0x10, cam + CAM_QBN1_MODE);
	writel(0x10, cam + CAM_QBN2_MODE);

	if (chan->yuv) {
		unsigned int i;

		/*
		 * Black level and white balance in front of the resizer: the
		 * vendor's values for both sensors (-260 of 4095, and the gain
		 * that stretches the rest back to full scale).
		 */
		for (i = 0; i < 4; i++) {
			const struct mt6797_cam_tuning *t = seninf->tuning;

			if (!(tuning_mask & 1))
				t = NULL;
			writel(t ? t->obc[i] : 0x1efc,
			       cam + CAM_OBC_OFFST0 + 4 * i);
			writel(t ? t->obc[4 + i] : 0x222,
			       cam + CAM_OBC_GAIN0 + 4 * i);
		}
		writel(0x0fff0fff, cam + CAM_RPG_SATU_1);
		writel(0x0fff0fff, cam + CAM_RPG_SATU_2);
		writel(0, cam + CAM_RPG_OFST_1);
		writel(0, cam + CAM_RPG_OFST_2);
		mt6797_cam_isp_set_wb(seninf);
		mt6797_cam_isp_stats_setup(seninf, width >> bin, height >> bin);
		if (seninf->ctrl_focus)
			mt6797_cam_isp_af_setup(seninf, width >> bin, height >> bin);
	}

	if (chan->scaled) {
		u32 in_w = width >> bin, in_h = height >> bin;
		u32 out_w = chan->format.width, out_h = chan->format.height;
		u32 crop_w = in_w, crop_h = in_h;

		/*
		 * The YUV output keeps the picture's proportions: the resizer
		 * takes the centre part with the output's aspect ratio.
		 */
		if (chan->yuv) {
			if (out_w * in_h > out_h * in_w)
				crop_h = min(in_h, (in_w * out_h / out_w) & ~1U);
			else
				crop_w = min(in_w, (in_h * out_w / out_h) & ~1U);
		}

		writel(CAM_RRZ_CTL_EN |
		       FIELD_PREP(CAM_RRZ_CTL_HORI_TBL,
				  mt6797_cam_rrz_table(crop_w, out_w)) |
		       FIELD_PREP(CAM_RRZ_CTL_VERT_TBL,
				  mt6797_cam_rrz_table(crop_h, out_h)),
		       cam + CAM_RRZ_CTL);
		writel(in_h << 16 | in_w, cam + CAM_RRZ_IN_IMG);
		writel(out_h << 16 | out_w, cam + CAM_RRZ_OUT_IMG);
		writel((crop_w - 1) * 32768 / (out_w - 1), cam + CAM_RRZ_HORI_STEP);
		writel((crop_h - 1) * 32768 / (out_h - 1), cam + CAM_RRZ_VERT_STEP);
		/* Even offsets keep the colour pattern */
		writel(((in_w - crop_w) / 2) & ~1U, cam + CAM_RRZ_HORI_INT_OFST);
		writel(0, cam + CAM_RRZ_HORI_SUB_OFST);
		writel(((in_h - crop_h) / 2) & ~1U, cam + CAM_RRZ_VERT_INT_OFST);
		writel(0, cam + CAM_RRZ_VERT_SUB_OFST);
		/* The vendor's defaults for the resizer's filter blending */
		writel(0x00502850, cam + CAM_RRZ_MODE_TH);
		writel(0x00018000, cam + CAM_RRZ_MODE_CTL);
		writel((out_w - 1) << 16, cam + CAM_RMX_CROP);
		writel(out_h, cam + CAM_RMX_VSIZE);

		writel(0, cam + CAM_FBC_RRZO_CTL1);
		/* Pass 2 wants a stride of whole words; a line stays exact */
		writel((chan->yuv ? out_w * 10 / 8 : out_bpl) - 1,
		       cam + CAM_RRZO_XSIZE);
		writel(out_h - 1, cam + CAM_RRZO_YSIZE);
		writel(out_bpl, cam + CAM_RRZO_STRIDE);
		writel(0, cam + CAM_RRZO_CROP);
		writel(0x80000180, cam + CAM_RRZO_CON);
		writel(0x00200020, cam + CAM_RRZO_CON2);
		writel(0x00200020, cam + CAM_RRZO_CON3);
		writel(0, cam + CAM_RRZO_OFST_ADDR);
		writel(lower_32_bits(addr), cam + CAM_RRZO_BASE_ADDR);
		writel(CAM_CTL_DMA_EN_RRZO |
		       (chan->yuv ? CAM_CTL_DMA_EN_AAO : 0) |
		       (seninf->ctrl_focus ? CAM_CTL_DMA_EN_AFO : 0),
		       cam + CAM_CTL_DMA_EN);
	} else {
		mt6797_cam_isp_imgo_setup(seninf, chan->format.bytesperline,
					  height, addr);
		writel(CAM_CTL_DMA_EN_IMGO, cam + CAM_CTL_DMA_EN);
	}

	writel(0, cam + CAM_CTL_UNI_DONE_SEL);
	writel(CAM_CQ_EN_DB_EN | CAM_CQ_EN_DB_LOAD_MODE, cam + CAM_CQ_EN);
	readl(cam + CAM_CTL_RAW_INT_STATUS);
	writel(CAMSV_TG_VF_CON_VFDATA_EN, cam + CAM_TG_VF_CON);

	return 0;
}

static void mt6797_cam_isp_stop(struct mt6797_seninf *seninf)
{
	void __iomem *cam = seninf->cam;

	writel(0, cam + CAM_CTL_RAW_INT_EN);
	writel(0, cam + CAM_TG_VF_CON);
	/* Past the end of the frame in flight */
	msleep(40);
	writel(0, cam + CAM_CTL_MISC);
	/* The output first: left on without the TG it reports frames forever */
	writel(0, cam + CAM_CTL_DMA_EN);
	writel(CAM_CTL_EN_TG, cam + CAM_CTL_EN);
	writel(0, cam + CAM_BNR_BPC_CON);
	writel(0, cam + CAM_BNR_PDC_CON);
	writel(CAM_CTL_MISC_DB_EN, cam + CAM_CTL_MISC);
	writel(0, cam + CAM_CTL_SW_CTL);
	writel(CAM_CTL_SW_CTL_RST_TRIG, cam + CAM_CTL_SW_CTL);
	udelay(10);
	writel(CAM_CTL_SW_CTL_HW_RST, cam + CAM_CTL_SW_CTL);
	writel(0, cam + CAM_CTL_SW_CTL);
	writel(0, cam + CAM_TG_SEN_MODE);
	writel(0, cam + CAM_CTL_EN);
	readl(cam + CAM_CTL_RAW_INT_STATUS);
}

static void mt6797_cam_frame_done(struct mt6797_cam_chan *chan,
				  void __iomem *base_addr);

/* -------------------------------------------------------------------------
 * Pass 2: Bayer frames from memory to YUYV
 */

/*
 * sRGB gamma. 144 nodes at 0, 2 .. 126, 128, 132 .. 252, 256, 264 .. 504, 512,
 * 544 .. 992 of the 10-bit input; an entry is the output (bits 9:0) and the
 * step to the next node (15:10). Left out, pass 2 produces nothing.
 */
static const u16 mt6797_dip_gamma[144] = {
	0x6800, 0x641a, 0x5033, 0x4047, 0x3857, 0x3065, 0x2c71, 0x2c7c,
	0x2487, 0x2490, 0x2499, 0x20a2, 0x1caa, 0x20b1, 0x1cb9, 0x1cc0,
	0x18c7, 0x18cd, 0x18d3, 0x18d9, 0x18df, 0x18e5, 0x14eb, 0x14f0,
	0x18f5, 0x14fb, 0x1500, 0x1105, 0x1509, 0x150e, 0x1113, 0x1517,
	0x111c, 0x1520, 0x1125, 0x1129, 0x112d, 0x1131, 0x1135, 0x1139,
	0x113d, 0x1141, 0x0d45, 0x1148, 0x114c, 0x0d50, 0x1153, 0x0d57,
	0x115a, 0x0d5e, 0x1161, 0x0d65, 0x0d68, 0x116b, 0x0d6f, 0x0d72,
	0x0d75, 0x0d78, 0x117b, 0x0d7f, 0x0d82, 0x0d85, 0x0d88, 0x0d8b,
	0x198e, 0x1594, 0x1999, 0x199f, 0x15a5, 0x15aa, 0x19af, 0x15b5,
	0x15ba, 0x15bf, 0x15c4, 0x15c9, 0x15ce, 0x15d3, 0x15d8, 0x11dd,
	0x15e1, 0x11e6, 0x15ea, 0x11ef, 0x15f3, 0x11f8, 0x15fc, 0x1201,
	0x1205, 0x1209, 0x160d, 0x1212, 0x1216, 0x121a, 0x121e, 0x1222,
	0x2226, 0x1e2e, 0x2235, 0x1e3d, 0x1e44, 0x224b, 0x1e53, 0x1e5a,
	0x1e61, 0x1a68, 0x1e6e, 0x1e75, 0x1a7c, 0x1e82, 0x1a89, 0x1a8f,
	0x1a95, 0x1e9b, 0x1aa2, 0x1aa8, 0x16ae, 0x1ab3, 0x1ab9, 0x1abf,
	0x16c5, 0x1aca, 0x1ad0, 0x16d6, 0x1adb, 0x16e1, 0x16e6, 0x1aeb,
	0x52f1, 0x5305, 0x5319, 0x4b2d, 0x4f3f, 0x4752, 0x4b63, 0x4375,
	0x4785, 0x4396, 0x43a6, 0x3fb6, 0x3fc5, 0x3fd4, 0x3be3, 0x3bf1,
};

static const u32 mt6797_dip_udm[] = {
	0x38303060, 0x1430063f, 0x00600600, 0x07ff0100, 0x02008020, 0x003fffe0,
	0x08421000, 0x81028000, 0x00000050, 0x00000000, 0x145034dc, 0x0034ff55,
	0x00df2064, 0x007fa800, 0x0000000f, 0, 0, 0, 0,	/* [14]: tile edges */
};

/* The vendor's daylight matrix for the S5K3L8, 512 = 1; then the control word */
static const u32 mt6797_dip_g2g[] = {
	0x1e3d0449, 0x00001f7a, 0x03b71fad, 0x00001e9c, 0x1f191fee, 0x000002f9, 9,
};

/* BT.601 full range, then the shading and colour-suppression defaults */
static const u32 mt6797_dip_g2c[] = {
	0x012d0099, 0x0000003a, 0x075607aa, 0x00000100, 0x072a0100, 0x000007d6,
	0x0118000e, 0x0074b740, 0x00000133, 0x079f0a5a, 0x00000000, 0x03f70080,
	0x29485294,
};

/*
 * The module's file is asked for at each stream start until it is there: the
 * first request can come before the file system holding it.
 */
static void mt6797_cam_tuning_load(struct mt6797_seninf *seninf, unsigned int port)
{
	struct mt6797_cam_tuning *t;
	const struct firmware *fw;
	unsigned int i;

	seninf->tuning = seninf->tunings[port];
	if (seninf->tuning)
		return;
	if (firmware_request_nowarn(&fw, mt6797_cam_tuning_files[port], seninf->dev))
		return;
	t = devm_kmalloc(seninf->dev, sizeof(*t), GFP_KERNEL);
	if (fw->size != sizeof(*t) || !t) {
		dev_warn(seninf->dev, "%s: unusable\n", mt6797_cam_tuning_files[port]);
		goto out;
	}
	for (i = 0; i < sizeof(*t) / 4; i++)
		((u32 *)t)[i] = get_unaligned_le32(fw->data + 4 * i);
	if (t->magic != MT6797_TUNING_MAGIC || t->version != 1) {
		dev_warn(seninf->dev, "%s: unknown format\n",
			 mt6797_cam_tuning_files[port]);
		goto out;
	}
	seninf->tunings[port] = t;
	seninf->tuning = t;
	seninf->wb_gain[0] = t->awb_start[0];
	seninf->wb_gain[2] = t->awb_start[1];
	dev_info(seninf->dev, "%s: tuning of sensor 0x%04x\n",
		 mt6797_cam_tuning_files[port], t->sensor_id);
out:
	release_firmware(fw);
}

static u32 mt6797_cam_ccm_pair(int lo, int hi)
{
	return (lo & 0x1fff) | (hi & 0x1fff) << 16;
}

/*
 * The colour matrix for the white balance gains in use: the module's
 * polynomial, or its matrices for four light sources, the nearest two mixed.
 * Outside the light sources' range the gains are clamped.
 */
static void mt6797_cam_dip_ccm(struct mt6797_seninf *seninf, bool force)
{
	const struct mt6797_cam_tuning *t = seninf->tuning;
	void __iomem *img = seninf->img;
	const unsigned int last = MT6797_TUNING_LIGHTS - 1;
	u32 r = seninf->wb_gain[0], b = seninf->wb_gain[2];
	unsigned int i, k;
	int m[9];

	if (!t || !(tuning_mask & 4) ||
	    (!force && r == seninf->ccm_gain[0] && b == seninf->ccm_gain[1]))
		return;
	seninf->ccm_gain[0] = r;
	seninf->ccm_gain[1] = b;

	if (t->flags & MT6797_TUNING_POLY_CCM) {
		u32 rmin = U32_MAX, rmax = 0, bmin = U32_MAX, bmax = 0;
		s64 u, v;

		for (i = 0; i <= last; i++) {
			rmin = min(rmin, t->light_gain[i][0]);
			rmax = max(rmax, t->light_gain[i][0]);
			bmin = min(bmin, t->light_gain[i][1]);
			bmax = max(bmax, t->light_gain[i][1]);
		}
		/* Both in 1/1024 of the deviation */
		u = div_s64(((s64)clamp(r, rmin, rmax) * 100 - t->poly_norm[0]) * 1024,
			    t->poly_norm[1]);
		v = div_s64(((s64)clamp(b, bmin, bmax) * 100 - t->poly_norm[2]) * 1024,
			    t->poly_norm[3]);
		for (i = 0; i < 9; i++)
			m[i] = div_s64((s64)t->poly[0][i] * 1024 + t->poly[1][i] * u +
				       t->poly[2][i] * v, 10000 * 1024);
		/* A row adds up to one: the rounding goes to the diagonal */
		for (i = 0; i < 3; i++)
			m[4 * i] += 512 - m[3 * i] - m[3 * i + 1] - m[3 * i + 2];
		writel(mt6797_cam_ccm_pair(m[0], m[1]), img + DIP_G2G);
		writel(m[2] & 0x1fff, img + DIP_G2G + 4);
		writel(mt6797_cam_ccm_pair(m[3], m[4]), img + DIP_G2G + 8);
		writel(m[5] & 0x1fff, img + DIP_G2G + 12);
		writel(mt6797_cam_ccm_pair(m[6], m[7]), img + DIP_G2G + 16);
		writel(m[8] & 0x1fff, img + DIP_G2G + 20);
		return;
	}

	{
		u32 x = r * 512 / b, x0, x1, w;

		for (k = 0; k < last - 1; k++)
			if (x < t->light_gain[k + 1][0] * 512 / t->light_gain[k + 1][1])
				break;
		x0 = t->light_gain[k][0] * 512 / t->light_gain[k][1];
		x1 = t->light_gain[k + 1][0] * 512 / t->light_gain[k + 1][1];
		w = x1 > x0 ? (clamp(x, x0, x1) - x0) * 256 / (x1 - x0) : 0;
		for (i = 0; i < 6; i++) {
			u32 a = t->g2g[k][i], c = t->g2g[k + 1][i];
			int lo = sign_extend32(a, 12) * (int)(256 - w) +
				 sign_extend32(c, 12) * (int)w;
			int hi = sign_extend32(a >> 16, 12) * (int)(256 - w) +
				 sign_extend32(c >> 16, 12) * (int)w;

			writel(mt6797_cam_ccm_pair(lo / 256, hi / 256),
			       img + DIP_G2G + 4 * i);
		}
	}
}

static int mt6797_cam_dip_setup(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;
	const struct mt6797_cam_tuning *t = seninf->tuning;
	void __iomem *img = seninf->img;
	u32 width = chan->format.width, height = chan->format.height;
	unsigned int i;
	u32 val;
	int ret;

	writel(IMG_CG_LARB6_DIP, img + IMG_CG_CLR);
	val = readl(img + IMG_LARB6 + SMI_LARB_MMU_EN);
	writel(val & ~IMG_LARB6_MMU_EN_DIP, img + IMG_LARB6 + SMI_LARB_MMU_EN);

	writel(1, img + DIP_CTL_SW_CTL);
	ret = readl_poll_timeout(img + DIP_CTL_SW_CTL, val, val & 2, 10, 1000);
	writel(4, img + DIP_CTL_SW_CTL);
	writel(0, img + DIP_CTL_SW_CTL);
	if (ret) {
		dev_err(seninf->dev, "DIP does not come out of reset\n");
		return ret;
	}

	writel(0x80000080, img + DIP_IMGI_CON);
	writel(0x00800080, img + DIP_IMGI_CON + 4);
	writel(0x00800080, img + DIP_IMGI_CON + 8);
	writel(0x80000040, img + DIP_IMG2O_CON);
	writel(0x00400040, img + DIP_IMG2O_CON + 4);
	writel(0x00400040, img + DIP_IMG2O_CON + 8);
	/* Unpack, demosaic, colour matrix, gamma; RGB to YUV, 4:4:4 to 4:2:2 */
	writel(0xd1, img + DIP_CTL_RGB_EN);
	writel(0x18, img + DIP_CTL_YUV_EN);
	writel(0, img + DIP_CTL_YUV2_EN);
	writel(BIT(0) | BIT(11), img + DIP_CTL_DMA_EN);	/* IMGI, IMG2O */
	writel(9 | mt6797_cam_pix_id(chan->src_code) << 28, img + DIP_CTL_FMT_SEL);
	writel(0x00016040, img + DIP_CTL_PATH_SEL);
	writel(0, img + DIP_CTL_MISC_SEL);
	/* Frame mode: no tile table, every edge is a picture edge */
	writel(0, img + DIP_CTL_TDR_CTL);
	writel(0xf, img + DIP_CTL_TDR_TILE);

	writel(0, img + DIP_IMGI_OFST_ADDR);
	writel(height - 1, img + DIP_IMGI_YSIZE);
	writel(seninf->p1_bpl | 1 << 16, img + DIP_IMGI_STRIDE);
	writel(0, img + DIP_IMG2O_OFST_ADDR);
	writel(height - 1, img + DIP_IMG2O_YSIZE);
	/* YUYV: bus size 16 bits, format 1, both with their enables */
	writel(width * 2 | 1 << 16 | 1 << 20 | BIT(23) | BIT(24),
	       img + DIP_IMG2O_STRIDE);
	writel(0, img + DIP_UNP_OFST);
	/*
	 * The tuning ends before the tile edges, which are this driver's. Its
	 * link to SL2 (word 5, bit 0) stalls the pass without that block.
	 */
	for (i = 0; i < ARRAY_SIZE(mt6797_dip_udm); i++) {
		val = mt6797_dip_udm[i];
		if (t && i < 14 && tuning_mask & 2)
			val = i == 5 ? t->udm[i] & ~BIT(0) : t->udm[i];
		writel(val, img + DIP_UDM + 4 * i);
	}
	for (i = 0; i < ARRAY_SIZE(mt6797_dip_g2g); i++)
		writel(mt6797_dip_g2g[i], img + DIP_G2G + 4 * i);
	mt6797_cam_dip_ccm(seninf, true);
	for (i = 0; i < ARRAY_SIZE(mt6797_dip_g2c); i++)
		writel(mt6797_dip_g2c[i], img + DIP_G2C + 4 * i);
	writel(0xf0, img + DIP_C42_CON);
	for (i = 0; i < ARRAY_SIZE(mt6797_dip_gamma); i++) {
		u32 e = mt6797_dip_gamma[i];

		writel(t && tuning_mask & 8 ? t->ggm_rb[i] : e | e << 16,
		       img + DIP_GGM_LUT_RB + 4 * i);
		writel(t && tuning_mask & 8 ? t->ggm_g[i] : e,
		       img + DIP_GGM_LUT_G + 4 * i);
	}
	writel(0, img + DIP_GGM_CTRL);

	/*
	 * A frame only starts through a command queue thread. Ours gets an
	 * empty table: every register is written directly.
	 */
	seninf->cq[0] = 0x1c000000;
	seninf->cq[1] = 0;
	writel(0, img + DIP_CTL_CQ_INT_EN);
	readl(img + DIP_CTL_INT_STATUS);
	readl(img + DIP_CTL_CQ_INT_STATUS);
	writel(DIP_INT_PASS2_DONE, img + DIP_CTL_INT_EN);
	writel(8, img + DIP_CQ_THR0_DESC_SIZE);
	writel(lower_32_bits(seninf->cq_dma), img + DIP_CQ_THR0_BASEADDR);
	writel(0x11, img + DIP_CQ_THR0_CTL);

	return 0;
}

static void mt6797_cam_dip_stop(struct mt6797_seninf *seninf)
{
	void __iomem *img = seninf->img;

	writel(0, img + DIP_CTL_INT_EN);
	writel(0, img + DIP_CTL_START);
	readl(img + DIP_CTL_INT_STATUS);
	writel(IMG_CG_LARB6_DIP, img + IMG_CG_SET);
}

static irqreturn_t mt6797_cam_dip_irq(int irq, void *data)
{
	struct mt6797_seninf *seninf = data;
	u32 status = readl(seninf->img + DIP_CTL_INT_STATUS);

	readl(seninf->img + DIP_CTL_CQ_INT_STATUS);
	if (status & DIP_INT_PASS2_DONE)
		complete(&seninf->dip_done);

	return IRQ_HANDLED;
}

/*
 * One Bayer frame to the application's buffer, in vertical stripes. A stripe
 * reads its own columns and an overlap on its inner sides, so the demosaic
 * filter sees real neighbours, and stores only its own columns (the output's
 * crop drops the overlap). Four pixels are five packed bytes; the input's
 * start address and stride have to be multiples of four bytes.
 */
static void mt6797_cam_dip_work(struct work_struct *work)
{
	struct mt6797_seninf *seninf =
		container_of(work, struct mt6797_seninf, dip_work);
	struct mt6797_cam_chan *chan = seninf->streaming;
	void __iomem *img = seninf->img;
	struct mt6797_cam_buffer *buf;
	u32 width = chan->format.width;
	unsigned int n = DIV_ROUND_UP(width, MT6797_DIP_STRIPE);
	/* Stripes start on a multiple of 16 pixels: 20 bytes, whole words */
	unsigned int sw = ALIGN(DIV_ROUND_UP(width, n), 16), k;
	enum vb2_buffer_state state = VB2_BUF_STATE_DONE;
	unsigned long flags;
	dma_addr_t in, out;

	spin_lock_irqsave(&chan->buf_lock, flags);
	buf = list_first_entry_or_null(&chan->bufs, struct mt6797_cam_buffer, list);
	if (buf)
		list_del(&buf->list);
	spin_unlock_irqrestore(&chan->buf_lock, flags);
	if (!buf)
		goto out;

	in = seninf->p1_dma[seninf->p1_ready];
	out = vb2_dma_contig_plane_dma_addr(&buf->vb.vb2_buf, 0);
	mt6797_cam_dip_ccm(seninf, false);
	for (k = 0; k < n; k++) {
		u32 x0 = k * sw, x1 = k == n - 1 ? width : x0 + sw;
		u32 ix0 = k ? x0 - MT6797_DIP_OVERLAP : x0;
		u32 ix1 = k == n - 1 ? x1 : x1 + MT6797_DIP_OVERLAP;

		writel(lower_32_bits(in) + ix0 * 10 / 8, img + DIP_IMGI_BASE_ADDR);
		writel((ix1 - ix0) * 10 / 8 - 1, img + DIP_IMGI_XSIZE);
		writel(lower_32_bits(out) + x0 * 2, img + DIP_IMG2O_BASE_ADDR);
		writel((x1 - x0) * 2 - 1, img + DIP_IMG2O_XSIZE);
		writel(x0 - ix0, img + DIP_IMG2O_CROP);
		reinit_completion(&seninf->dip_done);
		writel(1, img + DIP_CTL_START);
		if (!wait_for_completion_timeout(&seninf->dip_done,
						 msecs_to_jiffies(100))) {
			dev_warn_ratelimited(seninf->dev,
					     "pass 2 timed out, status %#x\n",
					     readl(img + DIP_CTL_INT_STATUS));
			writel(0, img + DIP_CTL_START);
			state = VB2_BUF_STATE_ERROR;
			break;
		}
	}

	buf->vb.vb2_buf.timestamp = ktime_get_ns();
	buf->vb.sequence = chan->sequence;
	buf->vb.field = V4L2_FIELD_NONE;
	vb2_set_plane_payload(&buf->vb.vb2_buf, 0, chan->format.sizeimage);
	vb2_buffer_done(&buf->vb.vb2_buf, state);
	mt6797_cam_3a(seninf);
out:
	spin_lock_irqsave(&chan->buf_lock, flags);
	seninf->dip_busy = false;
	spin_unlock_irqrestore(&chan->buf_lock, flags);
}

/*
 * Pass 1 has finished a frame for pass 2. If pass 2 is free it gets this
 * frame and pass 1 moves to the other buffer; if not, the next frame goes
 * over this one.
 */
static void mt6797_cam_isp_yuv_frame(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;

	spin_lock(&chan->buf_lock);
	if (!seninf->dip_busy && !list_empty(&chan->bufs)) {
		seninf->p1_ready = seninf->p1_cur;
		seninf->p1_cur ^= 1;
		writel(lower_32_bits(seninf->p1_dma[seninf->p1_cur]),
		       seninf->cam + CAM_RRZO_BASE_ADDR);
		seninf->dip_busy = true;
		queue_work(seninf->wq, &seninf->dip_work);
	}
	chan->sequence++;
	spin_unlock(&chan->buf_lock);
}

static irqreturn_t mt6797_cam_isp_irq(int irq, void *data)
{
	struct mt6797_seninf *seninf = data;
	struct mt6797_cam_chan *chan = seninf->streaming;
	void __iomem *cam = seninf->cam;
	u32 status;

	status = readl(cam + CAM_CTL_RAW_INT_STATUS);
	if (!status)
		return IRQ_NONE;
	if (!chan)
		return IRQ_HANDLED;

	if (status & CAM_INT_ERRORS) {
		/* As on CAMSV: one report, then the error interrupts go off */
		writel(CAM_INT_PASS1_DONE, cam + CAM_CTL_RAW_INT_EN);
		chan->errors++;
		dev_warn(seninf->dev,
			 "ISP capture error, status %#x, IMGO/RRZO error status %#x %#x; error interrupts off\n",
			 status, readl(cam + CAM_IMGO_ERR_STAT),
			 readl(cam + CAM_RRZO_ERR_STAT));
	}

	if (!(status & CAM_INT_PASS1_DONE))
		return IRQ_HANDLED;

	if (!chan->sequence && !chan->errors)
		writel(CAM_INT_PASS1_DONE | CAM_INT_ERRORS,
		       cam + CAM_CTL_RAW_INT_EN);

	if (chan->yuv)
		mt6797_cam_isp_yuv_frame(chan);
	else
		mt6797_cam_frame_done(chan, cam + (chan->scaled ?
						   CAM_RRZO_BASE_ADDR :
						   CAM_IMGO_BASE_ADDR));
	if (READ_ONCE(seninf->aux[0].active)) {
		struct mt6797_cam_chan *raw = &seninf->aux[0];

		/* The frame during which the output was switched on */
		if (raw->skip)
			raw->skip--;
		else
			mt6797_cam_frame_done(raw, cam + CAM_IMGO_BASE_ADDR);
	}

	return IRQ_HANDLED;
}

static irqreturn_t mt6797_cam_irq(int irq, void *data)
{
	struct mt6797_seninf *seninf = data;
	struct mt6797_cam_chan *chan = seninf->streaming;
	u32 status;

	status = readl(seninf->camsv + CAMSV_INT_STATUS);
	if (!status)
		return IRQ_NONE;
	if (!chan)
		return IRQ_HANDLED;

	if (status & CAMSV_INT_ERRORS) {
		/*
		 * The DMA error bit stays set once raised (reading the status
		 * does not clear it): left enabled it fires without end, which
		 * has frozen the phone. Report the first error and take the
		 * error interrupts out until the next stream start.
		 */
		writel(CAMSV_INT_PASS1_DONE, seninf->camsv + CAMSV_INT_EN);
		chan->errors++;
		dev_warn(seninf->dev,
			 "capture error, status %#x, IMGO error status %#x; error interrupts off\n",
			 status, readl(seninf->camsv + CAMSV_IMGO_ERR_STAT));
	}

	if (!(status & CAMSV_INT_PASS1_DONE))
		return IRQ_HANDLED;

	if (!chan->sequence && !chan->errors)
		writel(CAMSV_INT_PASS1_DONE | CAMSV_INT_ERRORS,
		       seninf->camsv + CAMSV_INT_EN);

	mt6797_cam_frame_done(chan, seninf->camsv + CAMSV_IMGO_BASE_ADDR);

	return IRQ_HANDLED;
}

/*
 * The frame in @cur is complete. Hand it over only if there is another buffer
 * to write the next frame to (the new address is taken at the next start of
 * frame); otherwise @cur is written again.
 */
static void mt6797_cam_frame_done(struct mt6797_cam_chan *chan,
				  void __iomem *base_addr)
{
	struct mt6797_cam_buffer *next, *done = NULL;

	spin_lock(&chan->buf_lock);
	next = list_first_entry_or_null(&chan->bufs, struct mt6797_cam_buffer,
					list);
	if (next && chan->cur) {
		list_del(&next->list);
		done = chan->cur;
		chan->cur = next;
		writel(lower_32_bits(vb2_dma_contig_plane_dma_addr(&next->vb.vb2_buf, 0)),
		       base_addr);
	}
	chan->sequence++;
	spin_unlock(&chan->buf_lock);

	if (done) {
		done->vb.vb2_buf.timestamp = ktime_get_ns();
		done->vb.sequence = chan->sequence - 1;
		done->vb.field = V4L2_FIELD_NONE;
		vb2_set_plane_payload(&done->vb.vb2_buf, 0,
				      chan->format.sizeimage);
		vb2_buffer_done(&done->vb.vb2_buf, VB2_BUF_STATE_DONE);
	}
}

/* -------------------------------------------------------------------------
 * Formats
 */

static u32 mt6797_cam_code_to_fourcc(u32 code)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(mt6797_cam_formats); i++)
		if (mt6797_cam_formats[i].code == code)
			return mt6797_cam_formats[i].fourcc;
	return 0;
}

static void mt6797_cam_fill_format(struct v4l2_pix_format *pix, u32 fourcc,
				   u32 width, u32 height)
{
	const struct mt6797_cam_format *fmt = mt6797_cam_find_format(fourcc);

	pix->pixelformat = fourcc;
	pix->field = V4L2_FIELD_NONE;
	if (mt6797_cam_is_yuv(fourcc)) {
		/* Eight pixels are ten bytes of pass 1's packed lines */
		pix->width = clamp(width, 64U, 4208U) & ~7U;
		pix->height = clamp(height, 64U, 3120U) & ~1U;
		pix->colorspace = V4L2_COLORSPACE_SRGB;
		pix->bytesperline = pix->width * 2;
		pix->sizeimage = pix->bytesperline * pix->height;
		return;
	}
	pix->width = clamp(width, 16U, 8190U) & ~3U;
	pix->height = clamp(height, 16U, 8190U) & ~1U;
	pix->colorspace = V4L2_COLORSPACE_RAW;
	if (fmt->bpp)
		pix->bytesperline = pix->width * fmt->bpp;
	else
		/* Exactly the bytes of a line: the output waits for all of them */
		pix->bytesperline = ALIGN(DIV_ROUND_UP(pix->width * 10, 8), 2);
	pix->sizeimage = pix->bytesperline * pix->height;
}

static int mt6797_cam_port_format(struct mt6797_cam_port *port,
				  struct v4l2_mbus_framefmt *fmt)
{
	struct v4l2_subdev_format sd_fmt = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = port->pad->index,
	};
	int ret;

	ret = v4l2_subdev_call_state_active(port->sd, pad, get_fmt, &sd_fmt);
	if (ret)
		return ret;
	*fmt = sd_fmt.format;

	return 0;
}

/* The camera whose link to the video node is enabled */
static struct mt6797_cam_port *mt6797_cam_selected_port(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;
	struct media_pad *remote;
	unsigned int i;

	if (chan->fixed_port)
		return chan->fixed_port;

	remote = media_pad_remote_pad_unique(&chan->pad);
	if (IS_ERR(remote))
		return NULL;
	for (i = 0; i < MT6797_SENINF_NUM_PORTS; i++)
		if (seninf->ports[i].sd && seninf->ports[i].pad == remote)
			return &seninf->ports[i];

	return NULL;
}

/* -------------------------------------------------------------------------
 * Video node
 */

static int mt6797_cam_querycap(struct file *file, void *priv,
			       struct v4l2_capability *cap)
{
	strscpy(cap->driver, "mt6797-seninf", sizeof(cap->driver));
	strscpy(cap->card, "MT6797 camera interface", sizeof(cap->card));

	return 0;
}

static int mt6797_cam_enum_fmt(struct file *file, void *priv,
			       struct v4l2_fmtdesc *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);
	unsigned int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(mt6797_cam_formats); i++) {
		if (f->mbus_code && f->mbus_code != mt6797_cam_formats[i].code)
			continue;
		if (!mt6797_cam_formats[i].bpp && !chan->seninf->cam)
			continue;
		if (mt6797_cam_formats[i].bpp && chan->kind == MT6797_CAM_RAW)
			continue;
		if (n++ == f->index) {
			f->pixelformat = mt6797_cam_formats[i].fourcc;
			/* Not a format the core has a name for */
			if (!mt6797_cam_formats[i].bpp)
				strscpy(f->description,
					"10-bit Bayer, MediaTek packed",
					sizeof(f->description));
			return 0;
		}
	}
	if (chan->kind == MT6797_CAM_MAIN && chan->seninf->img &&
	    n == f->index) {
		f->pixelformat = V4L2_PIX_FMT_YUYV;
		return 0;
	}

	return -EINVAL;
}

static int mt6797_cam_g_fmt(struct file *file, void *priv,
			    struct v4l2_format *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);

	f->fmt.pix = chan->format;

	return 0;
}

static int mt6797_cam_try_fmt(struct file *file, void *priv,
			      struct v4l2_format *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);
	struct v4l2_pix_format *pix = &f->fmt.pix;
	const struct mt6797_cam_format *fmt;
	u32 fourcc = pix->pixelformat;

	if (chan->kind == MT6797_CAM_MAIN && chan->seninf->img &&
	    mt6797_cam_is_yuv(fourcc)) {
		mt6797_cam_fill_format(pix, fourcc, pix->width, pix->height);
		return 0;
	}

	fmt = mt6797_cam_find_format(fourcc);
	if (chan->kind == MT6797_CAM_RAW) {
		if (!fmt || fmt->bpp)
			fourcc = V4L2_PIX_FMT_MTISP_SGRBG10;
	} else if (!fmt || (!fmt->bpp && !chan->seninf->cam)) {
		fourcc = V4L2_PIX_FMT_SGRBG10;
	}

	mt6797_cam_fill_format(pix, fourcc, pix->width, pix->height);

	return 0;
}

static int mt6797_cam_s_fmt(struct file *file, void *priv,
			    struct v4l2_format *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);

	if (vb2_is_busy(&chan->queue))
		return -EBUSY;

	mt6797_cam_try_fmt(file, priv, f);
	chan->format = f->fmt.pix;

	return 0;
}

static int mt6797_cam_enum_framesizes(struct file *file, void *priv,
				      struct v4l2_frmsizeenum *fsize)
{
	if (fsize->index || (!mt6797_cam_find_format(fsize->pixel_format) &&
			     !mt6797_cam_is_yuv(fsize->pixel_format)))
		return -EINVAL;

	fsize->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	fsize->stepwise.min_width = 16;
	fsize->stepwise.max_width = 8190;
	fsize->stepwise.step_width = 4;
	fsize->stepwise.min_height = 16;
	fsize->stepwise.max_height = 8190;
	fsize->stepwise.step_height = 2;

	return 0;
}

static int mt6797_cam_enum_input(struct file *file, void *priv,
				 struct v4l2_input *inp)
{
	if (inp->index)
		return -EINVAL;
	inp->type = V4L2_INPUT_TYPE_CAMERA;
	strscpy(inp->name, "Camera", sizeof(inp->name));

	return 0;
}

static int mt6797_cam_g_input(struct file *file, void *priv, unsigned int *i)
{
	*i = 0;
	return 0;
}

static int mt6797_cam_s_input(struct file *file, void *priv, unsigned int i)
{
	return i ? -EINVAL : 0;
}

/* -------------------------------------------------------------------------
 * Self-contained camera nodes: one per sensor, YUYV, no media controller needed
 */

/*
 * Their controls are the usual ones of a camera with its own processing. The
 * loops that run once per frame read the values; only the two triggers act
 * here.
 */
static int mt6797_cam_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct mt6797_seninf *seninf =
		container_of(ctrl->handler, struct mt6797_seninf, ctrls);

	switch (ctrl->id) {
	case V4L2_CID_AUTO_FOCUS_START:
		seninf->af_request = true;
		break;
	case V4L2_CID_FOCUS_ABSOLUTE:
		seninf->af_manual_hold = false;
		break;
	case V4L2_CID_EXPOSURE_ABSOLUTE:
		seninf->man_exposure = ctrl->val;
		break;
	case V4L2_CID_GAIN:
		seninf->man_iso = ctrl->val;
		break;
	}

	return 0;
}

static int mt6797_cam_g_volatile_ctrl(struct v4l2_ctrl *ctrl)
{
	struct mt6797_seninf *seninf =
		container_of(ctrl->handler, struct mt6797_seninf, ctrls);

	switch (ctrl->id) {
	case V4L2_CID_AUTO_FOCUS_STATUS:
		ctrl->val = seninf->af_request || (seninf->ctrl_focus &&
			    seninf->af_state == MT6797_AF_SCAN) ?
			    V4L2_AUTO_FOCUS_STATUS_BUSY :
			    V4L2_AUTO_FOCUS_STATUS_REACHED;
		break;
	/* Reading these gives what the sensor is set to, in either mode */
	case V4L2_CID_EXPOSURE_ABSOLUTE:
		ctrl->val = seninf->man_exposure;
		if (seninf->streaming && seninf->ctrl_exposure)
			ctrl->val = clamp_t(u64, div_u64((u64)v4l2_ctrl_g_ctrl(seninf->ctrl_exposure) *
							 seninf->line_ns, 100000), 1, 333);
		break;
	case V4L2_CID_GAIN:
		ctrl->val = seninf->man_iso;
		if (seninf->streaming && seninf->ctrl_gain)
			ctrl->val = clamp(v4l2_ctrl_g_ctrl(seninf->ctrl_gain) * MT6797_ISO_BASE /
					  (s32)seninf->ctrl_gain->minimum,
					  MT6797_ISO_BASE, 1600);
		break;
	}

	return 0;
}

static const struct v4l2_ctrl_ops mt6797_cam_ctrl_ops = {
	.s_ctrl = mt6797_cam_s_ctrl,
	.g_volatile_ctrl = mt6797_cam_g_volatile_ctrl,
};

static int mt6797_cam_ctrls_init(struct mt6797_seninf *seninf)
{
	static const s64 bias[] = {
		-2000, -1500, -1000, -500, 0, 500, 1000, 1500, 2000,
	};
	struct v4l2_ctrl_handler *hdl = &seninf->ctrls;
	const struct v4l2_ctrl_ops *ops = &mt6797_cam_ctrl_ops;

	v4l2_ctrl_handler_init(hdl, 12);
	seninf->c.exposure_auto =
		v4l2_ctrl_new_std_menu(hdl, ops, V4L2_CID_EXPOSURE_AUTO,
				       V4L2_EXPOSURE_MANUAL,
				       ~(BIT(V4L2_EXPOSURE_AUTO) | BIT(V4L2_EXPOSURE_MANUAL)),
				       V4L2_EXPOSURE_AUTO);
	/* In units of 100 us, up to a frame period */
	seninf->c.exposure_abs = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_EXPOSURE_ABSOLUTE,
						   1, 333, 1, 100);
	/* As ISO */
	seninf->c.gain = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_GAIN,
					   MT6797_ISO_BASE, 1600, 1, MT6797_ISO_BASE);
	seninf->c.bias = v4l2_ctrl_new_int_menu(hdl, ops, V4L2_CID_AUTO_EXPOSURE_BIAS,
						ARRAY_SIZE(bias) - 1, 4, bias);
	seninf->c.lock = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_3A_LOCK, 0,
					   V4L2_LOCK_EXPOSURE | V4L2_LOCK_WHITE_BALANCE |
					   V4L2_LOCK_FOCUS, 0, 0);
	seninf->c.awb = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_AUTO_WHITE_BALANCE,
					  0, 1, 1, 1);
	/* Gains, 512 = 1 */
	seninf->c.red = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_RED_BALANCE,
					  300, 2040, 1, 960);
	seninf->c.blue = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_BLUE_BALANCE,
					   300, 2040, 1, 800);
	seninf->c.focus_auto = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_FOCUS_AUTO,
						 0, 1, 1, 1);
	seninf->c.focus_abs = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_FOCUS_ABSOLUTE,
						0, 1023, 1, 300);
	v4l2_ctrl_new_std(hdl, ops, V4L2_CID_AUTO_FOCUS_START, 0, 0, 0, 0);
	seninf->c.focus_status =
		v4l2_ctrl_new_std(hdl, ops, V4L2_CID_AUTO_FOCUS_STATUS, 0,
				  V4L2_AUTO_FOCUS_STATUS_BUSY |
				  V4L2_AUTO_FOCUS_STATUS_REACHED, 0,
				  V4L2_AUTO_FOCUS_STATUS_IDLE);
	if (seninf->c.focus_status)
		seninf->c.focus_status->flags |= V4L2_CTRL_FLAG_VOLATILE |
						 V4L2_CTRL_FLAG_READ_ONLY;
	/* Writing the position it already has still moves the lens there */
	if (seninf->c.focus_abs)
		seninf->c.focus_abs->flags |= V4L2_CTRL_FLAG_EXECUTE_ON_WRITE;
	if (seninf->c.exposure_abs)
		seninf->c.exposure_abs->flags |= V4L2_CTRL_FLAG_VOLATILE |
						 V4L2_CTRL_FLAG_EXECUTE_ON_WRITE;
	if (seninf->c.gain)
		seninf->c.gain->flags |= V4L2_CTRL_FLAG_VOLATILE |
					 V4L2_CTRL_FLAG_EXECUTE_ON_WRITE;
	seninf->man_exposure = 100;
	seninf->man_iso = MT6797_ISO_BASE;

	return hdl->error;
}

static const struct v4l2_frmsize_discrete mt6797_cam_sizes[] = {
	{ 2104, 1560 }, { 1920, 1080 }, { 1600, 1200 }, { 1296, 972 },
	{ 1280, 960 }, { 1280, 720 }, { 1024, 768 }, { 800, 600 }, { 640, 480 },
};

/*
 * The sensor's modes: the largest one the resizer can take whole (@max, for
 * the list of sizes), or the smallest one that covers @w x @h (@pick).
 */
static int mt6797_cam_sensor_modes(struct mt6797_cam_port *port, u32 w, u32 h,
				   struct v4l2_frmsize_discrete *max,
				   struct v4l2_mbus_framefmt *pick)
{
	struct v4l2_subdev_frame_size_enum fse = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = port->pad->index,
	};
	struct v4l2_mbus_framefmt fmt;
	int ret;

	ret = mt6797_cam_port_format(port, &fmt);
	if (ret)
		return ret;
	fse.code = fmt.code;
	if (max)
		max->width = max->height = 0;
	if (pick)
		pick->width = 0;
	for (; !v4l2_subdev_call_state_active(port->sd, pad, enum_frame_size,
					       &fse); fse.index++) {
		/* One pixel per clock up to here; above, the resizer sees half */
		if (fse.max_width > 2304)
			continue;
		if (max && fse.max_width > max->width) {
			max->width = fse.max_width;
			max->height = fse.max_height;
		}
		if (pick && fse.max_width >= w && fse.max_height >= h &&
		    (!pick->width || fse.max_width < pick->width)) {
			*pick = fmt;
			pick->width = fse.max_width;
			pick->height = fse.max_height;
		}
	}

	return 0;
}

static int mt6797_cam_cam_size(struct mt6797_cam_chan *chan, unsigned int index,
			       struct v4l2_frmsize_discrete *size)
{
	struct v4l2_frmsize_discrete max;
	unsigned int i, n = 0;

	if (mt6797_cam_sensor_modes(chan->fixed_port, 0, 0, &max, NULL))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(mt6797_cam_sizes); i++) {
		const struct v4l2_frmsize_discrete *sz = &mt6797_cam_sizes[i];

		if (sz->width > max.width || sz->height > max.height ||
		    sz->width * 4 < max.width)
			continue;
		if (n++ == index) {
			*size = *sz;
			return 0;
		}
	}

	return -EINVAL;
}

static int mt6797_cam_cam_enum_fmt(struct file *file, void *priv,
				   struct v4l2_fmtdesc *f)
{
	if (f->index)
		return -EINVAL;
	f->pixelformat = V4L2_PIX_FMT_YUYV;

	return 0;
}

static int mt6797_cam_cam_try_fmt(struct file *file, void *priv,
				  struct v4l2_format *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);
	struct v4l2_pix_format *pix = &f->fmt.pix;
	struct v4l2_frmsize_discrete sz, best = { 0, 0 };
	unsigned int i;
	u32 err = ~0U;

	for (i = 0; !mt6797_cam_cam_size(chan, i, &sz); i++) {
		u32 e = abs((int)sz.width - (int)pix->width) +
			abs((int)sz.height - (int)pix->height);

		if (e < err) {
			err = e;
			best = sz;
		}
	}
	if (!best.width)
		return -EINVAL;
	mt6797_cam_fill_format(pix, V4L2_PIX_FMT_YUYV, best.width, best.height);

	return 0;
}

static int mt6797_cam_cam_s_fmt(struct file *file, void *priv,
				struct v4l2_format *f)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);
	int ret;

	if (vb2_is_busy(&chan->queue))
		return -EBUSY;
	ret = mt6797_cam_cam_try_fmt(file, priv, f);
	if (ret)
		return ret;
	chan->format = f->fmt.pix;

	return 0;
}

static int mt6797_cam_cam_enum_framesizes(struct file *file, void *priv,
					  struct v4l2_frmsizeenum *fsize)
{
	struct mt6797_cam_chan *chan = video_drvdata(file);

	if (fsize->pixel_format != V4L2_PIX_FMT_YUYV)
		return -EINVAL;
	fsize->type = V4L2_FRMSIZE_TYPE_DISCRETE;

	return mt6797_cam_cam_size(chan, fsize->index, &fsize->discrete);
}

/* The sensor modes in use all run at 30 frames per second */
static int mt6797_cam_cam_enum_frameintervals(struct file *file, void *priv,
					      struct v4l2_frmivalenum *fival)
{
	if (fival->index || fival->pixel_format != V4L2_PIX_FMT_YUYV)
		return -EINVAL;
	fival->type = V4L2_FRMIVAL_TYPE_DISCRETE;
	fival->discrete.numerator = 1;
	fival->discrete.denominator = 30;

	return 0;
}

static int mt6797_cam_cam_parm(struct file *file, void *priv,
			       struct v4l2_streamparm *parm)
{
	if (parm->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
		return -EINVAL;
	memset(&parm->parm.capture, 0, sizeof(parm->parm.capture));
	parm->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
	parm->parm.capture.timeperframe.numerator = 1;
	parm->parm.capture.timeperframe.denominator = 30;
	parm->parm.capture.readbuffers = 2;

	return 0;
}

static const struct v4l2_ioctl_ops mt6797_cam_cam_ioctl_ops = {
	.vidioc_querycap = mt6797_cam_querycap,
	.vidioc_enum_fmt_vid_cap = mt6797_cam_cam_enum_fmt,
	.vidioc_g_fmt_vid_cap = mt6797_cam_g_fmt,
	.vidioc_s_fmt_vid_cap = mt6797_cam_cam_s_fmt,
	.vidioc_try_fmt_vid_cap = mt6797_cam_cam_try_fmt,
	.vidioc_enum_framesizes = mt6797_cam_cam_enum_framesizes,
	.vidioc_enum_frameintervals = mt6797_cam_cam_enum_frameintervals,
	.vidioc_g_parm = mt6797_cam_cam_parm,
	.vidioc_s_parm = mt6797_cam_cam_parm,
	.vidioc_enum_input = mt6797_cam_enum_input,
	.vidioc_g_input = mt6797_cam_g_input,
	.vidioc_s_input = mt6797_cam_s_input,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_create_bufs = vb2_ioctl_create_bufs,
	.vidioc_prepare_buf = vb2_ioctl_prepare_buf,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_expbuf = vb2_ioctl_expbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
};

static const struct v4l2_ioctl_ops mt6797_cam_ioctl_ops = {
	.vidioc_querycap = mt6797_cam_querycap,
	.vidioc_enum_fmt_vid_cap = mt6797_cam_enum_fmt,
	.vidioc_g_fmt_vid_cap = mt6797_cam_g_fmt,
	.vidioc_s_fmt_vid_cap = mt6797_cam_s_fmt,
	.vidioc_try_fmt_vid_cap = mt6797_cam_try_fmt,
	.vidioc_enum_framesizes = mt6797_cam_enum_framesizes,
	.vidioc_enum_input = mt6797_cam_enum_input,
	.vidioc_g_input = mt6797_cam_g_input,
	.vidioc_s_input = mt6797_cam_s_input,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_create_bufs = vb2_ioctl_create_bufs,
	.vidioc_prepare_buf = vb2_ioctl_prepare_buf,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_expbuf = vb2_ioctl_expbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
};

static const struct v4l2_file_operations mt6797_cam_fops = {
	.owner = THIS_MODULE,
	.open = v4l2_fh_open,
	.release = vb2_fop_release,
	.unlocked_ioctl = video_ioctl2,
	.mmap = vb2_fop_mmap,
	.poll = vb2_fop_poll,
};

/* -------------------------------------------------------------------------
 * Buffer queue
 */

static int mt6797_cam_queue_setup(struct vb2_queue *q, unsigned int *nbuffers,
				  unsigned int *nplanes, unsigned int sizes[],
				  struct device *alloc_devs[])
{
	struct mt6797_cam_chan *chan = vb2_get_drv_priv(q);

	if (*nplanes)
		return sizes[0] < chan->format.sizeimage ? -EINVAL : 0;

	*nplanes = 1;
	sizes[0] = chan->format.sizeimage;

	return 0;
}

static int mt6797_cam_buf_prepare(struct vb2_buffer *vb)
{
	struct mt6797_cam_chan *chan = vb2_get_drv_priv(vb->vb2_queue);

	if (vb2_plane_size(vb, 0) < chan->format.sizeimage)
		return -EINVAL;
	/* No IOMMU, and the address register is 32 bits wide */
	if (upper_32_bits(vb2_dma_contig_plane_dma_addr(vb, 0)))
		return -EINVAL;

	return 0;
}

static void mt6797_cam_buf_queue(struct vb2_buffer *vb)
{
	struct mt6797_cam_chan *chan = vb2_get_drv_priv(vb->vb2_queue);
	struct vb2_v4l2_buffer *vbuf = to_vb2_v4l2_buffer(vb);
	struct mt6797_cam_buffer *buf =
		container_of(vbuf, struct mt6797_cam_buffer, vb);
	unsigned long flags;

	spin_lock_irqsave(&chan->buf_lock, flags);
	list_add_tail(&buf->list, &chan->bufs);
	spin_unlock_irqrestore(&chan->buf_lock, flags);
}

static void mt6797_cam_return_buffers(struct mt6797_cam_chan *chan,
				      enum vb2_buffer_state state)
{
	struct mt6797_cam_buffer *buf, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&chan->buf_lock, flags);
	if (chan->cur) {
		vb2_buffer_done(&chan->cur->vb.vb2_buf, state);
		chan->cur = NULL;
	}
	list_for_each_entry_safe(buf, tmp, &chan->bufs, list) {
		list_del(&buf->list);
		vb2_buffer_done(&buf->vb.vb2_buf, state);
	}
	spin_unlock_irqrestore(&chan->buf_lock, flags);
}

/* Pass 1's two frames for pass 2, kept until the size changes */
static int mt6797_cam_p1_alloc(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;
	u32 bpl = ALIGN(chan->format.width * 10 / 8, 4);
	size_t size = PAGE_ALIGN((size_t)bpl * chan->format.height);
	unsigned int i;

	seninf->p1_bpl = bpl;
	if (seninf->p1_size == size)
		return 0;
	for (i = 0; i < 2; i++) {
		if (seninf->p1_buf[i])
			dma_free_coherent(seninf->dev, seninf->p1_size,
					  seninf->p1_buf[i], seninf->p1_dma[i]);
		seninf->p1_buf[i] = dma_alloc_coherent(seninf->dev, size,
						       &seninf->p1_dma[i],
						       GFP_KERNEL);
		if (!seninf->p1_buf[i]) {
			seninf->p1_size = 0;
			if (i)
				dma_free_coherent(seninf->dev, size,
						  seninf->p1_buf[0],
						  seninf->p1_dma[0]);
			seninf->p1_buf[0] = NULL;
			return -ENOMEM;
		}
	}
	seninf->p1_size = size;

	return 0;
}

/*
 * The rear camera's lens: powered for the stream, starting a focus search
 * from the far end. Without one, or with a picture too small for the
 * statistics window, there is no autofocus.
 */
static void mt6797_cam_lens_get(struct mt6797_seninf *seninf,
				struct mt6797_cam_port *port, u32 w, u32 h)
{
	struct v4l2_subdev *sd;

	seninf->lens = NULL;
	seninf->ctrl_focus = NULL;
	if (port != &seninf->ports[0] ||
	    w < MT6797_AFO_NX * MT6797_AFO_BLOCK + 64 ||
	    h < MT6797_AFO_NY * MT6797_AFO_BLOCK + 64)
		return;
	v4l2_device_for_each_subdev(sd, &seninf->v4l2_dev) {
		if (sd->entity.function != MEDIA_ENT_F_LENS || !sd->ctrl_handler)
			continue;
		if (pm_runtime_resume_and_get(sd->dev))
			return;
		seninf->lens = sd;
		seninf->ctrl_focus = v4l2_ctrl_find(sd->ctrl_handler,
						    V4L2_CID_FOCUS_ABSOLUTE);
		seninf->af_request = false;
		seninf->af_manual_hold = false;
		seninf->af_best = 0;
		seninf->af_wait = 6;
		if (v4l2_ctrl_g_ctrl(seninf->c.focus_auto)) {
			seninf->af_state = MT6797_AF_SCAN;
			seninf->af_pos = MT6797_AF_MIN;
		} else {
			seninf->af_state = MT6797_AF_TRACK;
			seninf->af_pos = v4l2_ctrl_g_ctrl(seninf->c.focus_abs);
		}
		if (seninf->ctrl_focus)
			v4l2_ctrl_s_ctrl(seninf->ctrl_focus, seninf->af_pos);
		return;
	}
}

/* After pass 1 has stopped */
static void mt6797_cam_yuv_stop(struct mt6797_seninf *seninf)
{
	cancel_work_sync(&seninf->dip_work);
	if (seninf->lens) {
		pm_runtime_put(seninf->lens->dev);
		seninf->lens = NULL;
		seninf->ctrl_focus = NULL;
	}
	disable_irq(seninf->dip_irq);
	mt6797_cam_dip_stop(seninf);
}

/*
 * An auxiliary output joins the stream the main node runs through the ISP:
 * the full-size raw output next to a scaled main stream.
 */
static int mt6797_cam_aux_start(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;
	struct mt6797_cam_chan *main;
	unsigned long flags;
	dma_addr_t addr;
	int ret = 0;

	mutex_lock(&seninf->stream_lock);
	main = seninf->streaming;
	if (!main || !main->isp || !main->scaled ||
	    chan->format.width != main->src_width ||
	    chan->format.height != main->src_height ||
	    mt6797_cam_find_format(chan->format.pixelformat)->code !=
	    main->src_code) {
		ret = -EPIPE;
		goto out;
	}

	spin_lock_irqsave(&chan->buf_lock, flags);
	chan->cur = list_first_entry(&chan->bufs, struct mt6797_cam_buffer, list);
	list_del(&chan->cur->list);
	chan->sequence = 0;
	addr = vb2_dma_contig_plane_dma_addr(&chan->cur->vb.vb2_buf, 0);
	spin_unlock_irqrestore(&chan->buf_lock, flags);

	mt6797_cam_isp_imgo_setup(seninf, chan->format.bytesperline,
				  chan->format.height, addr);
	writel(readl(seninf->cam + CAM_CTL_DMA_EN) | CAM_CTL_DMA_EN_IMGO,
	       seninf->cam + CAM_CTL_DMA_EN);
	chan->skip = 1;
	WRITE_ONCE(chan->active, true);
out:
	mutex_unlock(&seninf->stream_lock);
	if (ret)
		mt6797_cam_return_buffers(chan, VB2_BUF_STATE_QUEUED);

	return ret;
}

static void mt6797_cam_aux_stop(struct mt6797_cam_chan *chan)
{
	struct mt6797_seninf *seninf = chan->seninf;

	mutex_lock(&seninf->stream_lock);
	if (chan->active) {
		WRITE_ONCE(chan->active, false);
		/* Still powered: the main stream ends under the same lock */
		writel(readl(seninf->cam + CAM_CTL_DMA_EN) & ~CAM_CTL_DMA_EN_IMGO,
		       seninf->cam + CAM_CTL_DMA_EN);
		msleep(40);
	}
	mutex_unlock(&seninf->stream_lock);

	mt6797_cam_return_buffers(chan, VB2_BUF_STATE_ERROR);
}

static int mt6797_cam_start_streaming(struct vb2_queue *q, unsigned int count)
{
	struct mt6797_cam_chan *chan = vb2_get_drv_priv(q);
	struct mt6797_seninf *seninf = chan->seninf;
	const struct mt6797_cam_format *finfo;
	struct mt6797_cam_port *port;
	struct v4l2_mbus_framefmt fmt;
	unsigned long flags;
	dma_addr_t addr;
	int ret;

	if (chan->kind != MT6797_CAM_MAIN)
		return mt6797_cam_aux_start(chan);

	mutex_lock(&seninf->stream_lock);
	if (seninf->streaming) {
		ret = -EBUSY;
		goto err_unlock;
	}

	port = mt6797_cam_selected_port(chan);
	if (!port) {
		ret = -EPIPE;
		goto err_unlock;
	}
	chan->info = port->info;
	mt6797_cam_tuning_load(seninf, port->info - mt6797_cam_ports);
	chan->source = port->sd;
	chan->source_pad = port->pad;

	if (chan->fixed_port) {
		struct v4l2_subdev_format sf = {
			.which = V4L2_SUBDEV_FORMAT_ACTIVE,
			.pad = port->pad->index,
		};

		/* A camera node picks the sensor's mode itself */
		ret = mt6797_cam_sensor_modes(port, chan->format.width,
					      chan->format.height, NULL,
					      &sf.format);
		if (!ret && !sf.format.width)
			ret = -EPIPE;
		if (!ret) {
			struct v4l2_subdev_state *state =
				v4l2_subdev_lock_and_get_active_state(port->sd);

			ret = v4l2_subdev_call(port->sd, pad, set_fmt, NULL,
					       state, &sf);
			if (state)
				v4l2_subdev_unlock_state(state);
		}
		if (ret)
			goto err_unlock;
	}

	ret = mt6797_cam_port_format(port, &fmt);
	if (ret)
		goto err_unlock;
	/*
	 * The packed formats always come from the ISP; so does an 8-bit
	 * format in a size other than the sensor's (CAMSV cannot scale).
	 */
	finfo = mt6797_cam_find_format(chan->format.pixelformat);
	chan->yuv = !finfo;
	chan->isp = chan->yuv || !finfo->bpp ||
		    (seninf->cam && finfo->bpp == 1 &&
		     (fmt.width != chan->format.width ||
		      fmt.height != chan->format.height));
	chan->src_code = fmt.code;
	chan->src_width = fmt.width;
	chan->src_height = fmt.height;
	chan->two_pixel = mt6797_cam_needs_two_pixel(chan);
	/*
	 * The ISP path can scale down, to a quarter at most; in two-pixel
	 * mode the resizer's input is already halved.
	 */
	chan->scaled = chan->yuv ||
		       (chan->isp && (fmt.width != chan->format.width ||
				      fmt.height != chan->format.height));
	if (chan->scaled) {
		u32 in_w = fmt.width >> chan->two_pixel;
		u32 in_h = fmt.height >> chan->two_pixel;

		if (chan->format.width > in_w || chan->format.height > in_h ||
		    chan->format.width * 4 < in_w ||
		    chan->format.height * 4 < in_h)
			chan->scaled = false;
	}
	if ((!chan->scaled && (fmt.width != chan->format.width ||
			       fmt.height != chan->format.height)) ||
	    (finfo && finfo->code != fmt.code)) {
		dev_dbg(seninf->dev, "format mismatch: sensor %ux%u code %#x\n",
			fmt.width, fmt.height, fmt.code);
		ret = -EPIPE;
		goto err_unlock;
	}

	ret = video_device_pipeline_alloc_start(&chan->vdev);
	if (ret)
		goto err_unlock;

	ret = pm_runtime_resume_and_get(seninf->dev);
	if (ret)
		goto err_pipeline;
	ret = clk_bulk_prepare_enable(seninf->num_clks, seninf->clks);
	if (ret)
		goto err_pm;

	if (chan->yuv) {
		struct v4l2_ctrl_handler *hdl = chan->source->ctrl_handler;

		ret = mt6797_cam_p1_alloc(chan);
		if (ret)
			goto err_clk;
		seninf->ctrl_exposure = hdl ? v4l2_ctrl_find(hdl, V4L2_CID_EXPOSURE) : NULL;
		seninf->ctrl_gain = hdl ? v4l2_ctrl_find(hdl, V4L2_CID_ANALOGUE_GAIN) : NULL;
		seninf->stats_frame = 0;
		{
			struct v4l2_ctrl *rate = hdl ? v4l2_ctrl_find(hdl, V4L2_CID_PIXEL_RATE) : NULL;
			struct v4l2_ctrl *hb = hdl ? v4l2_ctrl_find(hdl, V4L2_CID_HBLANK) : NULL;

			seninf->line_ns = 33333;
			if (rate && hb)
				seninf->line_ns = div64_u64((u64)(fmt.width + v4l2_ctrl_g_ctrl(hb)) *
							     NSEC_PER_SEC,
							     v4l2_ctrl_g_ctrl_int64(rate));
		}
		mt6797_cam_lens_get(seninf, port, fmt.width >> chan->two_pixel,
				    fmt.height >> chan->two_pixel);
	}

	spin_lock_irqsave(&chan->buf_lock, flags);
	chan->sequence = 0;
	chan->errors = 0;
	if (chan->yuv) {
		seninf->p1_cur = 0;
		seninf->dip_busy = false;
		addr = seninf->p1_dma[0];
	} else {
		chan->cur = list_first_entry(&chan->bufs,
					     struct mt6797_cam_buffer, list);
		list_del(&chan->cur->list);
		addr = vb2_dma_contig_plane_dma_addr(&chan->cur->vb.vb2_buf, 0);
	}
	spin_unlock_irqrestore(&chan->buf_lock, flags);

	seninf->streaming = chan;
	enable_irq(chan->isp ? seninf->cam_irq : seninf->irq);
	mt6797_cam_rx_setup(seninf, chan->info, true);
	mt6797_cam_mux_setup(seninf, chan->info, true, chan->two_pixel);
	if (chan->yuv) {
		ret = mt6797_cam_dip_setup(chan);
		if (ret)
			goto err_hw;
		enable_irq(seninf->dip_irq);
	}
	if (chan->isp)
		ret = mt6797_cam_isp_setup(chan, addr);
	else
		ret = mt6797_cam_camsv_setup(chan, addr);
	if (ret)
		goto err_hw;

	ret = v4l2_subdev_call(chan->source, video, s_stream, 1);
	if (ret && ret != -ENOIOCTLCMD)
		goto err_hw;

	mutex_unlock(&seninf->stream_lock);

	return 0;

err_hw:
	if (chan->isp)
		mt6797_cam_isp_stop(seninf);
	else
		mt6797_cam_camsv_stop(seninf);
	if (chan->yuv)
		mt6797_cam_yuv_stop(seninf);
	mt6797_cam_mux_setup(seninf, chan->info, false, false);
	mt6797_cam_rx_setup(seninf, chan->info, false);
	disable_irq(chan->isp ? seninf->cam_irq : seninf->irq);
	seninf->streaming = NULL;
err_clk:
	clk_bulk_disable_unprepare(seninf->num_clks, seninf->clks);
err_pm:
	pm_runtime_put(seninf->dev);
err_pipeline:
	video_device_pipeline_stop(&chan->vdev);
err_unlock:
	mutex_unlock(&seninf->stream_lock);
	mt6797_cam_return_buffers(chan, VB2_BUF_STATE_QUEUED);

	return ret;
}

static void mt6797_cam_stop_streaming(struct vb2_queue *q)
{
	struct mt6797_cam_chan *chan = vb2_get_drv_priv(q);
	struct mt6797_seninf *seninf = chan->seninf;
	unsigned int i;

	if (chan->kind != MT6797_CAM_MAIN) {
		mt6797_cam_aux_stop(chan);
		return;
	}

	mutex_lock(&seninf->stream_lock);

	/* Their queues keep their buffers until they are stopped themselves */
	for (i = 0; i < MT6797_CAM_NUM_AUX; i++)
		WRITE_ONCE(seninf->aux[i].active, false);

	v4l2_subdev_call(chan->source, video, s_stream, 0);
	if (chan->isp) {
		mt6797_cam_isp_stop(seninf);
		if (chan->yuv)
			mt6797_cam_yuv_stop(seninf);
	} else {
		mt6797_cam_camsv_stop(seninf);
		/* Let a frame in flight end before the buffers go back */
		msleep(40);
	}
	mt6797_cam_mux_setup(seninf, chan->info, false, false);
	mt6797_cam_rx_setup(seninf, chan->info, false);
	disable_irq(chan->isp ? seninf->cam_irq : seninf->irq);
	seninf->streaming = NULL;

	clk_bulk_disable_unprepare(seninf->num_clks, seninf->clks);
	pm_runtime_put(seninf->dev);
	video_device_pipeline_stop(&chan->vdev);

	mutex_unlock(&seninf->stream_lock);

	mt6797_cam_return_buffers(chan, VB2_BUF_STATE_ERROR);
}

static const struct vb2_ops mt6797_cam_vb2_ops = {
	.queue_setup = mt6797_cam_queue_setup,
	.buf_prepare = mt6797_cam_buf_prepare,
	.buf_queue = mt6797_cam_buf_queue,
	.start_streaming = mt6797_cam_start_streaming,
	.stop_streaming = mt6797_cam_stop_streaming,
};

/* -------------------------------------------------------------------------
 * Media graph
 */

static int mt6797_cam_link_validate(struct media_link *link)
{
	/* Checked against the sensor's format when streaming starts */
	return 0;
}

static int mt6797_cam_link_setup(struct media_entity *entity,
				 const struct media_pad *local,
				 const struct media_pad *remote, u32 flags)
{
	struct video_device *vdev = media_entity_to_video_device(entity);
	struct mt6797_cam_chan *chan = video_get_drvdata(vdev);
	struct media_pad *enabled;

	if (vb2_is_busy(&chan->queue))
		return -EBUSY;
	if (!(flags & MEDIA_LNK_FL_ENABLED))
		return 0;

	/* One camera at a time: the other link has to be disabled first */
	enabled = media_pad_remote_pad_first(&chan->pad);
	if (enabled && enabled != remote)
		return -EBUSY;

	return 0;
}

static const struct media_entity_operations mt6797_cam_entity_ops = {
	.link_setup = mt6797_cam_link_setup,
	.link_validate = mt6797_cam_link_validate,
};

static int mt6797_cam_chan_init(struct mt6797_seninf *seninf,
				struct mt6797_cam_chan *chan,
				enum mt6797_cam_kind kind, const char *name,
				struct mt6797_cam_port *fixed_port)
{
	struct video_device *vdev = &chan->vdev;
	struct vb2_queue *q = &chan->queue;
	int ret;

	chan->seninf = seninf;
	chan->kind = kind;
	chan->fixed_port = fixed_port;
	mutex_init(&chan->lock);
	spin_lock_init(&chan->buf_lock);
	INIT_LIST_HEAD(&chan->bufs);
	if (fixed_port)
		mt6797_cam_fill_format(&chan->format, V4L2_PIX_FMT_YUYV, 640, 480);
	else
		mt6797_cam_fill_format(&chan->format,
				       kind == MT6797_CAM_MAIN ?
				       V4L2_PIX_FMT_SGRBG10 :
				       V4L2_PIX_FMT_MTISP_SGRBG10, 2104, 1560);

	q->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	q->io_modes = VB2_MMAP | VB2_DMABUF;
	q->drv_priv = chan;
	q->buf_struct_size = sizeof(struct mt6797_cam_buffer);
	q->ops = &mt6797_cam_vb2_ops;
	q->mem_ops = &vb2_dma_contig_memops;
	q->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
	q->lock = &chan->lock;
	q->dev = seninf->dev;
	q->min_queued_buffers = 1;
	/*
	 * Ordinary cached pages, synced around each capture, for every user:
	 * reads from the uncached "coherent" mapping of this non-coherent
	 * device took twice the frame period for a quarter of the pixels.
	 */
	q->allow_cache_hints = true;
	q->prefer_non_coherent_mem = true;
	ret = vb2_queue_init(q);
	if (ret)
		return ret;

	chan->pad.flags = MEDIA_PAD_FL_SINK;
	if (kind == MT6797_CAM_MAIN && !fixed_port) {
		chan->pad.flags |= MEDIA_PAD_FL_MUST_CONNECT;
		vdev->entity.ops = &mt6797_cam_entity_ops;
	}
	ret = media_entity_pads_init(&vdev->entity, 1, &chan->pad);
	if (ret)
		return ret;

	strscpy(vdev->name, name, sizeof(vdev->name));
	vdev->v4l2_dev = &seninf->v4l2_dev;
	vdev->fops = &mt6797_cam_fops;
	vdev->ioctl_ops = fixed_port ? &mt6797_cam_cam_ioctl_ops :
				       &mt6797_cam_ioctl_ops;
	if (fixed_port)
		vdev->ctrl_handler = &seninf->ctrls;
	vdev->release = video_device_release_empty;
	vdev->lock = &chan->lock;
	vdev->queue = q;
	vdev->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING |
			    (fixed_port ? 0 : V4L2_CAP_IO_MC);
	video_set_drvdata(vdev, chan);

	return video_register_device(vdev, VFL_TYPE_VIDEO, -1);
}

static int mt6797_cam_bound(struct v4l2_async_notifier *notifier,
			    struct v4l2_subdev *sd,
			    struct v4l2_async_connection *asc)
{
	struct mt6797_seninf *seninf =
		container_of(notifier, struct mt6797_seninf, notifier);
	struct mt6797_cam_asc *casc =
		container_of(asc, struct mt6797_cam_asc, asc);
	struct mt6797_cam_port *port = &seninf->ports[casc->port];
	struct mt6797_cam_chan *chan = &seninf->chan;
	struct v4l2_mbus_framefmt fmt;
	bool first;
	int pad, ret;

	pad = media_entity_get_fwnode_pad(&sd->entity, sd->fwnode,
					  MEDIA_PAD_FL_SOURCE);
	if (pad < 0)
		return pad;

	port->info = &mt6797_cam_ports[casc->port];
	port->sd = sd;
	port->pad = &sd->entity.pads[pad];

	/* The first camera to appear is selected, and sets the default format */
	mutex_lock(&chan->lock);
	first = !media_pad_remote_pad_first(&chan->pad) &&
		!vb2_is_busy(&chan->queue);
	ret = media_create_pad_link(&sd->entity, pad, &chan->vdev.entity, 0,
				    first ? MEDIA_LNK_FL_ENABLED : 0);
	if (!ret && first && !mt6797_cam_port_format(port, &fmt) &&
	    mt6797_cam_code_to_fourcc(fmt.code))
		mt6797_cam_fill_format(&chan->format,
				       mt6797_cam_code_to_fourcc(fmt.code),
				       fmt.width, fmt.height);
	mutex_unlock(&chan->lock);
	if (ret)
		return ret;

	/* Each camera is usable without the other: show its node now */
	return v4l2_device_register_subdev_nodes(&seninf->v4l2_dev);
}

static void mt6797_cam_unbind(struct v4l2_async_notifier *notifier,
			      struct v4l2_subdev *sd,
			      struct v4l2_async_connection *asc)
{
	struct mt6797_seninf *seninf =
		container_of(notifier, struct mt6797_seninf, notifier);
	struct mt6797_cam_asc *casc =
		container_of(asc, struct mt6797_cam_asc, asc);

	seninf->ports[casc->port].sd = NULL;
}

/* Sub-devices found through the sensors (lens actuators) come in after them */
static int mt6797_cam_complete(struct v4l2_async_notifier *notifier)
{
	static const char * const names[MT6797_SENINF_NUM_PORTS] = {
		"mt6797 rear camera", "mt6797 front camera",
	};
	struct mt6797_seninf *seninf =
		container_of(notifier, struct mt6797_seninf, notifier);
	unsigned int i;
	int ret;

	/* With pass 2, every sensor also gets a node that needs no setting up */
	for (i = 0; seninf->img && i < MT6797_SENINF_NUM_PORTS; i++) {
		if (!seninf->ports[i].sd ||
		    video_is_registered(&seninf->cams[i].vdev))
			continue;
		ret = mt6797_cam_chan_init(seninf, &seninf->cams[i],
					   MT6797_CAM_MAIN,
					   names[i] ?: "mt6797 camera",
					   &seninf->ports[i]);
		if (ret)
			return ret;
	}

	return v4l2_device_register_subdev_nodes(&seninf->v4l2_dev);
}

static const struct v4l2_async_notifier_operations mt6797_cam_notifier_ops = {
	.bound = mt6797_cam_bound,
	.unbind = mt6797_cam_unbind,
	.complete = mt6797_cam_complete,
};

static int mt6797_cam_media_init(struct mt6797_seninf *seninf)
{
	struct device *dev = seninf->dev;
	unsigned int port, found = 0;
	int ret;

	seninf->mdev.dev = dev;
	strscpy(seninf->mdev.model, "mt6797-cam", sizeof(seninf->mdev.model));
	/*
	 * libcamera's simple pipeline handler only takes media devices whose
	 * driver name is on its built-in list, and runs its software ISP only
	 * for some of them. Until libcamera knows this driver, borrow the name
	 * of another plain CSI-2 receiver that gets the software ISP ("mtk-seninf"
	 * is on the list too, but without it).
	 */
	strscpy(seninf->mdev.driver_name, "j721e-csi2rx",
		sizeof(seninf->mdev.driver_name));
	media_device_init(&seninf->mdev);
	seninf->v4l2_dev.mdev = &seninf->mdev;
	ret = v4l2_device_register(dev, &seninf->v4l2_dev);
	if (ret)
		goto err_mdev;

	v4l2_async_nf_init(&seninf->notifier, &seninf->v4l2_dev);
	seninf->notifier.ops = &mt6797_cam_notifier_ops;

	for (port = 0; port < MT6797_SENINF_NUM_PORTS; port++) {
		struct fwnode_handle *ep;
		struct mt6797_cam_asc *casc;

		ep = fwnode_graph_get_endpoint_by_id(dev_fwnode(dev), port, 0, 0);
		if (!ep)
			continue;

		casc = v4l2_async_nf_add_fwnode_remote(&seninf->notifier, ep,
						       struct mt6797_cam_asc);
		fwnode_handle_put(ep);
		if (IS_ERR(casc)) {
			ret = PTR_ERR(casc);
			goto err_nf;
		}
		casc->port = port;
		found++;
	}
	if (!found) {
		/* Master clocks only */
		v4l2_async_nf_cleanup(&seninf->notifier);
		v4l2_device_unregister(&seninf->v4l2_dev);
		media_device_cleanup(&seninf->mdev);
		seninf->v4l2_dev.dev = NULL;
		return 0;
	}

	ret = mt6797_cam_chan_init(seninf, &seninf->chan, MT6797_CAM_MAIN,
				   "mt6797-cam capture", NULL);
	if (ret)
		goto err_nf;
	if (seninf->cam) {
		ret = mt6797_cam_chan_init(seninf, &seninf->aux[0],
					   MT6797_CAM_RAW, "mt6797-cam raw",
					   NULL);
		if (ret)
			goto err_vdev;
	}

	ret = v4l2_async_nf_register(&seninf->notifier);
	if (ret)
		goto err_vdev;

	ret = media_device_register(&seninf->mdev);
	if (ret)
		goto err_unreg;

	return 0;

err_unreg:
	v4l2_async_nf_unregister(&seninf->notifier);
err_vdev:
	if (video_is_registered(&seninf->aux[0].vdev))
		vb2_video_unregister_device(&seninf->aux[0].vdev);
	vb2_video_unregister_device(&seninf->chan.vdev);
err_nf:
	v4l2_async_nf_cleanup(&seninf->notifier);
	v4l2_device_unregister(&seninf->v4l2_dev);
err_mdev:
	media_device_cleanup(&seninf->mdev);
	return ret;
}

static int mt6797_seninf_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6797_seninf *seninf;
	int irq, ret;

	seninf = devm_kzalloc(dev, sizeof(*seninf), GFP_KERNEL);
	if (!seninf)
		return -ENOMEM;

	seninf->dev = dev;
	mutex_init(&seninf->stream_lock);
	platform_set_drvdata(pdev, seninf);

	seninf->base = devm_platform_ioremap_resource_byname(pdev, "seninf");
	if (IS_ERR(seninf->base))
		return PTR_ERR(seninf->base);
	seninf->camsv = devm_platform_ioremap_resource_byname(pdev, "camsv");
	if (IS_ERR(seninf->camsv))
		return PTR_ERR(seninf->camsv);
	if (platform_get_resource_byname(pdev, IORESOURCE_MEM, "cam-a")) {
		seninf->cam = devm_platform_ioremap_resource_byname(pdev, "cam-a");
		if (IS_ERR(seninf->cam))
			return PTR_ERR(seninf->cam);
	}
	if (seninf->cam &&
	    platform_get_resource_byname(pdev, IORESOURCE_MEM, "img")) {
		seninf->img = devm_platform_ioremap_resource_byname(pdev, "img");
		if (IS_ERR(seninf->img))
			return PTR_ERR(seninf->img);
	}
	seninf->rx = devm_platform_ioremap_resource_byname(pdev, "mipi-rx");
	if (IS_ERR(seninf->rx))
		return PTR_ERR(seninf->rx);
	seninf->larb = devm_platform_ioremap_resource_byname(pdev, "larb");
	if (IS_ERR(seninf->larb))
		return PTR_ERR(seninf->larb);

	/* The gates in front of the registers; camtg is the parent of the master clocks */
	seninf->num_clks = devm_clk_bulk_get_all(dev, &seninf->clks);
	if (seninf->num_clks < 0)
		return dev_err_probe(dev, seninf->num_clks, "no clocks\n");

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	seninf->irq = irq;
	/*
	 * The status register can only be read with the block powered:
	 * the interrupt is enabled while streaming and no longer.
	 */
	ret = devm_request_irq(dev, irq, mt6797_cam_irq, IRQF_NO_AUTOEN,
			       dev_name(dev), seninf);
	if (ret)
		return ret;

	if (seninf->cam) {
		irq = platform_get_irq_byname(pdev, "cam-a");
		if (irq < 0)
			return irq;
		seninf->cam_irq = irq;
		ret = devm_request_irq(dev, irq, mt6797_cam_isp_irq,
				       IRQF_NO_AUTOEN, "mt6797-cam-a", seninf);
		if (ret)
			return ret;
	}

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	if (seninf->img) {
		irq = platform_get_irq_byname(pdev, "dip");
		if (irq < 0)
			return irq;
		seninf->dip_irq = irq;
		ret = devm_request_irq(dev, irq, mt6797_cam_dip_irq,
				       IRQF_NO_AUTOEN, "mt6797-dip", seninf);
		if (ret)
			return ret;
		init_completion(&seninf->dip_done);
		INIT_WORK(&seninf->dip_work, mt6797_cam_dip_work);
		seninf->cq = dmam_alloc_coherent(dev, PAGE_SIZE, &seninf->cq_dma,
						 GFP_KERNEL);
		seninf->aao_buf = dmam_alloc_coherent(dev, PAGE_ALIGN(MT6797_AAO_SIZE),
						      &seninf->aao_dma, GFP_KERNEL);
		seninf->wq = alloc_ordered_workqueue("mt6797-dip", WQ_HIGHPRI);
		seninf->afo_buf = dmam_alloc_coherent(dev, PAGE_SIZE,
						      &seninf->afo_dma, GFP_KERNEL);
		if (!seninf->cq || !seninf->aao_buf || !seninf->afo_buf ||
		    !seninf->wq)
			return -ENOMEM;
		ret = mt6797_cam_ctrls_init(seninf);
		if (ret)
			return ret;
		/* Daylight, roughly; a starting point for white balance */
		seninf->wb_gain[0] = 960;
		seninf->wb_gain[1] = 512;
		seninf->wb_gain[2] = 800;
	}

	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;

	ret = mt6797_seninf_register_mclk(seninf);
	if (ret)
		return ret;

	return mt6797_cam_media_init(seninf);
}

static void mt6797_seninf_remove(struct platform_device *pdev)
{
	struct mt6797_seninf *seninf = platform_get_drvdata(pdev);
	unsigned int i;

	if (!seninf->v4l2_dev.dev)
		return;

	v4l2_async_nf_unregister(&seninf->notifier);
	v4l2_async_nf_cleanup(&seninf->notifier);
	for (i = 0; i < MT6797_SENINF_NUM_PORTS; i++)
		if (video_is_registered(&seninf->cams[i].vdev))
			vb2_video_unregister_device(&seninf->cams[i].vdev);
	if (video_is_registered(&seninf->aux[0].vdev))
		vb2_video_unregister_device(&seninf->aux[0].vdev);
	vb2_video_unregister_device(&seninf->chan.vdev);
	media_device_unregister(&seninf->mdev);
	v4l2_device_unregister(&seninf->v4l2_dev);
	media_device_cleanup(&seninf->mdev);
}

static const struct of_device_id mt6797_seninf_of_match[] = {
	{ .compatible = "mediatek,mt6797-seninf" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6797_seninf_of_match);

static struct platform_driver mt6797_seninf_driver = {
	.driver = {
		.name = "mt6797-seninf",
		.of_match_table = mt6797_seninf_of_match,
	},
	.probe = mt6797_seninf_probe,
	.remove = mt6797_seninf_remove,
};
module_platform_driver(mt6797_seninf_driver);

MODULE_DESCRIPTION("MediaTek MT6797 camera interface (SENINF, CSI-2 receiver, CAMSV)");
MODULE_LICENSE("GPL");
