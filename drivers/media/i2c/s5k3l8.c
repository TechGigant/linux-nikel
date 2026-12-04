// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: Samsung S5K3L8 13 MP CMOS image sensor.
 *
 * Power sequence, register tables and values are those of the Xiaomi Redmi
 * Note 4 (MT6797) firmware. Two modes, four lanes, RAW10: 2104x1560 (2x2
 * binned, 30 fps, the default) and 4208x3120 (30 fps).
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#define S5K3L8_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K3L8_CHIP_ID			0x30c8
#define S5K3L8_REG_MODE_SELECT		CCI_REG16(0x0100)
#define S5K3L8_MODE_STREAMING		0x0100
#define S5K3L8_REG_EXPOSURE		CCI_REG16(0x0202)	/* lines */
#define S5K3L8_REG_AGAIN		CCI_REG16(0x0204)	/* 0x20 = 1x */
#define S5K3L8_REG_VTS			CCI_REG16(0x0340)

#define S5K3L8_MCLK_RATE		24000000
#define S5K3L8_PIXEL_RATE		566400000
#define S5K3L8_LINK_FREQ		562000000	/* 1124 Mbit/s per lane */
#define S5K3L8_VTS_MAX			0xffff
#define S5K3L8_EXPOSURE_MIN		4
#define S5K3L8_EXPOSURE_MARGIN		5
#define S5K3L8_AGAIN_MIN		0x20
#define S5K3L8_AGAIN_MAX		0x200

/* Global settings; ends with the stream stopped */
static const struct cci_reg_sequence s5k3l8_init[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6214), 0xffff },
	{ CCI_REG16(0x6216), 0xffff },
	{ CCI_REG16(0x6218), 0x0000 },
	{ CCI_REG16(0x621a), 0x0000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x2450 },
	{ CCI_REG16(0x6f12), 0x0448 },
	{ CCI_REG16(0x6f12), 0x0349 },
	{ CCI_REG16(0x6f12), 0x0160 },
	{ CCI_REG16(0x6f12), 0xc26a },
	{ CCI_REG16(0x6f12), 0x511a },
	{ CCI_REG16(0x6f12), 0x8180 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x48b8 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x2588 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x16c0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x10b5 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x5df8 },
	{ CCI_REG16(0x6f12), 0x2748 },
	{ CCI_REG16(0x6f12), 0x4078 },
	{ CCI_REG16(0x6f12), 0x0028 },
	{ CCI_REG16(0x6f12), 0x0ad0 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x5cf8 },
	{ CCI_REG16(0x6f12), 0x2549 },
	{ CCI_REG16(0x6f12), 0xb1f8 },
	{ CCI_REG16(0x6f12), 0x1403 },
	{ CCI_REG16(0x6f12), 0x4200 },
	{ CCI_REG16(0x6f12), 0x2448 },
	{ CCI_REG16(0x6f12), 0x4282 },
	{ CCI_REG16(0x6f12), 0x91f8 },
	{ CCI_REG16(0x6f12), 0x9610 },
	{ CCI_REG16(0x6f12), 0x4187 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x70b5 },
	{ CCI_REG16(0x6f12), 0x0446 },
	{ CCI_REG16(0x6f12), 0x2148 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0x4068 },
	{ CCI_REG16(0x6f12), 0x86b2 },
	{ CCI_REG16(0x6f12), 0x050c },
	{ CCI_REG16(0x6f12), 0x3146 },
	{ CCI_REG16(0x6f12), 0x2846 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x4cf8 },
	{ CCI_REG16(0x6f12), 0x2046 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x4ef8 },
	{ CCI_REG16(0x6f12), 0x14f8 },
	{ CCI_REG16(0x6f12), 0x680f },
	{ CCI_REG16(0x6f12), 0x6178 },
	{ CCI_REG16(0x6f12), 0x40ea },
	{ CCI_REG16(0x6f12), 0x4100 },
	{ CCI_REG16(0x6f12), 0x1749 },
	{ CCI_REG16(0x6f12), 0xc886 },
	{ CCI_REG16(0x6f12), 0x1848 },
	{ CCI_REG16(0x6f12), 0x2278 },
	{ CCI_REG16(0x6f12), 0x007c },
	{ CCI_REG16(0x6f12), 0x4240 },
	{ CCI_REG16(0x6f12), 0x1348 },
	{ CCI_REG16(0x6f12), 0xa230 },
	{ CCI_REG16(0x6f12), 0x8378 },
	{ CCI_REG16(0x6f12), 0x43ea },
	{ CCI_REG16(0x6f12), 0xc202 },
	{ CCI_REG16(0x6f12), 0x0378 },
	{ CCI_REG16(0x6f12), 0x4078 },
	{ CCI_REG16(0x6f12), 0x9b00 },
	{ CCI_REG16(0x6f12), 0x43ea },
	{ CCI_REG16(0x6f12), 0x4000 },
	{ CCI_REG16(0x6f12), 0x0243 },
	{ CCI_REG16(0x6f12), 0xd0b2 },
	{ CCI_REG16(0x6f12), 0x0882 },
	{ CCI_REG16(0x6f12), 0x3146 },
	{ CCI_REG16(0x6f12), 0x2846 },
	{ CCI_REG16(0x6f12), 0xbde8 },
	{ CCI_REG16(0x6f12), 0x7040 },
	{ CCI_REG16(0x6f12), 0x0122 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x2ab8 },
	{ CCI_REG16(0x6f12), 0x10b5 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0xaff2 },
	{ CCI_REG16(0x6f12), 0x8701 },
	{ CCI_REG16(0x6f12), 0x0b48 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x2df8 },
	{ CCI_REG16(0x6f12), 0x084c },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0xaff2 },
	{ CCI_REG16(0x6f12), 0x6d01 },
	{ CCI_REG16(0x6f12), 0x2060 },
	{ CCI_REG16(0x6f12), 0x0848 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x25f8 },
	{ CCI_REG16(0x6f12), 0x6060 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x0550 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x0c60 },
	{ CCI_REG16(0x6f12), 0x4000 },
	{ CCI_REG16(0x6f12), 0xd000 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x2580 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x16f0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x2221 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x2249 },
	{ CCI_REG16(0x6f12), 0x42f2 },
	{ CCI_REG16(0x6f12), 0x351c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x42f2 },
	{ CCI_REG16(0x6f12), 0xe11c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x40f2 },
	{ CCI_REG16(0x6f12), 0x077c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x42f2 },
	{ CCI_REG16(0x6f12), 0x492c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x4bf2 },
	{ CCI_REG16(0x6f12), 0x453c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x30c8 },
	{ CCI_REG16(0x6f12), 0x0157 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0003 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x1082 },
	{ CCI_REG16(0x6f12), 0x8010 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x31ce), 0x0001 },
	{ CCI_REG16(0x0200), 0x00c6 },
	{ CCI_REG16(0x3734), 0x0010 },
	{ CCI_REG16(0x3736), 0x0001 },
	{ CCI_REG16(0x3738), 0x0001 },
	{ CCI_REG16(0x37cc), 0x0001 },
	{ CCI_REG16(0x3744), 0x0100 },
	{ CCI_REG16(0x3762), 0x0105 },
	{ CCI_REG16(0x3764), 0x0105 },
	{ CCI_REG16(0x376a), 0x00f0 },
	{ CCI_REG16(0x344a), 0x000f },
	{ CCI_REG16(0x344c), 0x003d },
	{ CCI_REG16(0xf460), 0x0030 },
	{ CCI_REG16(0xf414), 0x24c2 },
	{ CCI_REG16(0xf416), 0x0183 },
	{ CCI_REG16(0xf468), 0x4005 },
	{ CCI_REG16(0x3424), 0x0a07 },
	{ CCI_REG16(0x3426), 0x0f07 },
	{ CCI_REG16(0x3428), 0x0f07 },
	{ CCI_REG16(0x341e), 0x0804 },
	{ CCI_REG16(0x3420), 0x0c0c },
	{ CCI_REG16(0x3422), 0x2d2d },
	{ CCI_REG16(0xf462), 0x003a },
	{ CCI_REG16(0x3450), 0x0010 },
	{ CCI_REG16(0x3452), 0x0010 },
	{ CCI_REG16(0xf446), 0x0020 },
	{ CCI_REG16(0xf44e), 0x000c },
	{ CCI_REG16(0x31fa), 0x0007 },
	{ CCI_REG16(0x31fc), 0x0161 },
	{ CCI_REG16(0x31fe), 0x0009 },
	{ CCI_REG16(0x3200), 0x000c },
	{ CCI_REG16(0x3202), 0x007f },
	{ CCI_REG16(0x3204), 0x00a2 },
	{ CCI_REG16(0x3206), 0x007d },
	{ CCI_REG16(0x3208), 0x00a4 },
	{ CCI_REG16(0x3334), 0x00a7 },
	{ CCI_REG16(0x3336), 0x00a5 },
	{ CCI_REG16(0x3338), 0x0033 },
	{ CCI_REG16(0x333a), 0x0006 },
	{ CCI_REG16(0x333c), 0x009f },
	{ CCI_REG16(0x333e), 0x008c },
	{ CCI_REG16(0x3340), 0x002d },
	{ CCI_REG16(0x3342), 0x000a },
	{ CCI_REG16(0x3344), 0x002f },
	{ CCI_REG16(0x3346), 0x0008 },
	{ CCI_REG16(0x3348), 0x009f },
	{ CCI_REG16(0x334a), 0x008c },
	{ CCI_REG16(0x334c), 0x002d },
	{ CCI_REG16(0x334e), 0x000a },
	{ CCI_REG16(0x3350), 0x000a },
	{ CCI_REG16(0x320a), 0x007b },
	{ CCI_REG16(0x320c), 0x0161 },
	{ CCI_REG16(0x320e), 0x007f },
	{ CCI_REG16(0x3210), 0x015f },
	{ CCI_REG16(0x3212), 0x007b },
	{ CCI_REG16(0x3214), 0x00b0 },
	{ CCI_REG16(0x3216), 0x0009 },
	{ CCI_REG16(0x3218), 0x0038 },
	{ CCI_REG16(0x321a), 0x0009 },
	{ CCI_REG16(0x321c), 0x0031 },
	{ CCI_REG16(0x321e), 0x0009 },
	{ CCI_REG16(0x3220), 0x0038 },
	{ CCI_REG16(0x3222), 0x0009 },
	{ CCI_REG16(0x3224), 0x007b },
	{ CCI_REG16(0x3226), 0x0001 },
	{ CCI_REG16(0x3228), 0x0010 },
	{ CCI_REG16(0x322a), 0x00a2 },
	{ CCI_REG16(0x322c), 0x00b1 },
	{ CCI_REG16(0x322e), 0x0002 },
	{ CCI_REG16(0x3230), 0x015d },
	{ CCI_REG16(0x3232), 0x0001 },
	{ CCI_REG16(0x3234), 0x015d },
	{ CCI_REG16(0x3236), 0x0001 },
	{ CCI_REG16(0x3238), 0x000b },
	{ CCI_REG16(0x323a), 0x0016 },
	{ CCI_REG16(0x323c), 0x000d },
	{ CCI_REG16(0x323e), 0x001c },
	{ CCI_REG16(0x3240), 0x000d },
	{ CCI_REG16(0x3242), 0x0054 },
	{ CCI_REG16(0x3244), 0x007b },
	{ CCI_REG16(0x3246), 0x00cc },
	{ CCI_REG16(0x3248), 0x015d },
	{ CCI_REG16(0x324a), 0x007e },
	{ CCI_REG16(0x324c), 0x0095 },
	{ CCI_REG16(0x324e), 0x0085 },
	{ CCI_REG16(0x3250), 0x009d },
	{ CCI_REG16(0x3252), 0x008d },
	{ CCI_REG16(0x3254), 0x009d },
	{ CCI_REG16(0x3256), 0x007e },
	{ CCI_REG16(0x3258), 0x0080 },
	{ CCI_REG16(0x325a), 0x0001 },
	{ CCI_REG16(0x325c), 0x0005 },
	{ CCI_REG16(0x325e), 0x0085 },
	{ CCI_REG16(0x3260), 0x009d },
	{ CCI_REG16(0x3262), 0x0001 },
	{ CCI_REG16(0x3264), 0x0005 },
	{ CCI_REG16(0x3266), 0x007e },
	{ CCI_REG16(0x3268), 0x0080 },
	{ CCI_REG16(0x326a), 0x0053 },
	{ CCI_REG16(0x326c), 0x007d },
	{ CCI_REG16(0x326e), 0x00cb },
	{ CCI_REG16(0x3270), 0x015e },
	{ CCI_REG16(0x3272), 0x0001 },
	{ CCI_REG16(0x3274), 0x0005 },
	{ CCI_REG16(0x3276), 0x0009 },
	{ CCI_REG16(0x3278), 0x000c },
	{ CCI_REG16(0x327a), 0x007e },
	{ CCI_REG16(0x327c), 0x0098 },
	{ CCI_REG16(0x327e), 0x0009 },
	{ CCI_REG16(0x3280), 0x000c },
	{ CCI_REG16(0x3282), 0x007e },
	{ CCI_REG16(0x3284), 0x0080 },
	{ CCI_REG16(0x3286), 0x0044 },
	{ CCI_REG16(0x3288), 0x0163 },
	{ CCI_REG16(0x328a), 0x0045 },
	{ CCI_REG16(0x328c), 0x0047 },
	{ CCI_REG16(0x328e), 0x007d },
	{ CCI_REG16(0x3290), 0x0080 },
	{ CCI_REG16(0x3292), 0x015f },
	{ CCI_REG16(0x3294), 0x0162 },
	{ CCI_REG16(0x3296), 0x007d },
	{ CCI_REG16(0x3298), 0x0000 },
	{ CCI_REG16(0x329a), 0x0000 },
	{ CCI_REG16(0x329c), 0x0000 },
	{ CCI_REG16(0x329e), 0x0000 },
	{ CCI_REG16(0x32a0), 0x0008 },
	{ CCI_REG16(0x32a2), 0x0010 },
	{ CCI_REG16(0x32a4), 0x0018 },
	{ CCI_REG16(0x32a6), 0x0020 },
	{ CCI_REG16(0x32a8), 0x0000 },
	{ CCI_REG16(0x32aa), 0x0008 },
	{ CCI_REG16(0x32ac), 0x0010 },
	{ CCI_REG16(0x32ae), 0x0018 },
	{ CCI_REG16(0x32b0), 0x0020 },
	{ CCI_REG16(0x32b2), 0x0020 },
	{ CCI_REG16(0x32b4), 0x0020 },
	{ CCI_REG16(0x32b6), 0x0020 },
	{ CCI_REG16(0x32b8), 0x0000 },
	{ CCI_REG16(0x32ba), 0x0000 },
	{ CCI_REG16(0x32bc), 0x0000 },
	{ CCI_REG16(0x32be), 0x0000 },
	{ CCI_REG16(0x32c0), 0x0000 },
	{ CCI_REG16(0x32c2), 0x0000 },
	{ CCI_REG16(0x32c4), 0x0000 },
	{ CCI_REG16(0x32c6), 0x0000 },
	{ CCI_REG16(0x32c8), 0x0000 },
	{ CCI_REG16(0x32ca), 0x0000 },
	{ CCI_REG16(0x32cc), 0x0000 },
	{ CCI_REG16(0x32ce), 0x0000 },
	{ CCI_REG16(0x32d0), 0x0000 },
	{ CCI_REG16(0x32d2), 0x0000 },
	{ CCI_REG16(0x32d4), 0x0000 },
	{ CCI_REG16(0x32d6), 0x0000 },
	{ CCI_REG16(0x32d8), 0x0000 },
	{ CCI_REG16(0x32da), 0x0000 },
	{ CCI_REG16(0x32dc), 0x0000 },
	{ CCI_REG16(0x32de), 0x0000 },
	{ CCI_REG16(0x32e0), 0x0000 },
	{ CCI_REG16(0x32e2), 0x0000 },
	{ CCI_REG16(0x32e4), 0x0000 },
	{ CCI_REG16(0x32e6), 0x0000 },
	{ CCI_REG16(0x32e8), 0x0000 },
	{ CCI_REG16(0x32ea), 0x0000 },
	{ CCI_REG16(0x32ec), 0x0000 },
	{ CCI_REG16(0x32ee), 0x0000 },
	{ CCI_REG16(0x32f0), 0x0000 },
	{ CCI_REG16(0x32f2), 0x0000 },
	{ CCI_REG16(0x32f4), 0x000a },
	{ CCI_REG16(0x32f6), 0x0002 },
	{ CCI_REG16(0x32f8), 0x0008 },
	{ CCI_REG16(0x32fa), 0x0010 },
	{ CCI_REG16(0x32fc), 0x0020 },
	{ CCI_REG16(0x32fe), 0x0028 },
	{ CCI_REG16(0x3300), 0x0038 },
	{ CCI_REG16(0x3302), 0x0040 },
	{ CCI_REG16(0x3304), 0x0050 },
	{ CCI_REG16(0x3306), 0x0058 },
	{ CCI_REG16(0x3308), 0x0068 },
	{ CCI_REG16(0x330a), 0x0070 },
	{ CCI_REG16(0x330c), 0x0080 },
	{ CCI_REG16(0x330e), 0x0088 },
	{ CCI_REG16(0x3310), 0x0098 },
	{ CCI_REG16(0x3312), 0x00a0 },
	{ CCI_REG16(0x3314), 0x00b0 },
	{ CCI_REG16(0x3316), 0x00b8 },
	{ CCI_REG16(0x3318), 0x00c8 },
	{ CCI_REG16(0x331a), 0x00d0 },
	{ CCI_REG16(0x331c), 0x00e0 },
	{ CCI_REG16(0x331e), 0x00e8 },
	{ CCI_REG16(0x3320), 0x0017 },
	{ CCI_REG16(0x3322), 0x002f },
	{ CCI_REG16(0x3324), 0x0047 },
	{ CCI_REG16(0x3326), 0x005f },
	{ CCI_REG16(0x3328), 0x0077 },
	{ CCI_REG16(0x332a), 0x008f },
	{ CCI_REG16(0x332c), 0x00a7 },
	{ CCI_REG16(0x332e), 0x00bf },
	{ CCI_REG16(0x3330), 0x00d7 },
	{ CCI_REG16(0x3332), 0x00ef },
	{ CCI_REG16(0x3352), 0x00a5 },
	{ CCI_REG16(0x3354), 0x00af },
	{ CCI_REG16(0x3356), 0x0187 },
	{ CCI_REG16(0x3358), 0x0000 },
	{ CCI_REG16(0x335a), 0x009e },
	{ CCI_REG16(0x335c), 0x016b },
	{ CCI_REG16(0x335e), 0x0015 },
	{ CCI_REG16(0x3360), 0x00a5 },
	{ CCI_REG16(0x3362), 0x00af },
	{ CCI_REG16(0x3364), 0x01fb },
	{ CCI_REG16(0x3366), 0x0000 },
	{ CCI_REG16(0x3368), 0x009e },
	{ CCI_REG16(0x336a), 0x016b },
	{ CCI_REG16(0x336c), 0x0015 },
	{ CCI_REG16(0x336e), 0x00a5 },
	{ CCI_REG16(0x3370), 0x00a6 },
	{ CCI_REG16(0x3372), 0x0187 },
	{ CCI_REG16(0x3374), 0x0000 },
	{ CCI_REG16(0x3376), 0x009e },
	{ CCI_REG16(0x3378), 0x016b },
	{ CCI_REG16(0x337a), 0x0015 },
	{ CCI_REG16(0x337c), 0x00a5 },
	{ CCI_REG16(0x337e), 0x00a6 },
	{ CCI_REG16(0x3380), 0x01fb },
	{ CCI_REG16(0x3382), 0x0000 },
	{ CCI_REG16(0x3384), 0x009e },
	{ CCI_REG16(0x3386), 0x016b },
	{ CCI_REG16(0x3388), 0x0015 },
	{ CCI_REG16(0x319a), 0x0005 },
	{ CCI_REG16(0x1006), 0x0005 },
	{ CCI_REG16(0x3416), 0x0001 },
	{ CCI_REG16(0x308c), 0x0008 },
	{ CCI_REG16(0x307c), 0x0240 },
	{ CCI_REG16(0x375e), 0x0050 },
	{ CCI_REG16(0x31ce), 0x0101 },
	{ CCI_REG16(0x374e), 0x0007 },
	{ CCI_REG16(0x3460), 0x0001 },
	{ CCI_REG16(0x3052), 0x0002 },
	{ CCI_REG16(0x3058), 0x0100 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x108a },
	{ CCI_REG16(0x6f12), 0x0359 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG8(0xb0a0), 0x7d },	/* continuous clock */
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x1124), 0x4100 },
	{ CCI_REG16(0x1126), 0x0000 },
	{ CCI_REG16(0x112c), 0x4100 },
	{ CCI_REG16(0x112e), 0x0000 },
	{ CCI_REG16(0x3442), 0x0100 },
	{ CCI_REG16(0x0100), 0x0000 },
};

/* 2104x1560 (2x2 binned), 30 fps, 4 lanes, RAW10; HTS 5808, VTS 3206 */
static const struct cci_reg_sequence s5k3l8_mode_2104x1560[] = {
	{ CCI_REG16(0x0100), 0x0000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0f74 },
	{ CCI_REG16(0x6f12), 0x0040 },
	{ CCI_REG16(0x6f12), 0x0040 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x0344), 0x0008 },
	{ CCI_REG16(0x0346), 0x0008 },
	{ CCI_REG16(0x0348), 0x1077 },
	{ CCI_REG16(0x034a), 0x0c37 },
	{ CCI_REG16(0x034c), 0x0838 },
	{ CCI_REG16(0x034e), 0x0618 },
	{ CCI_REG16(0x0900), 0x0112 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0003 },
	{ CCI_REG16(0x0400), 0x0001 },
	{ CCI_REG16(0x0404), 0x0020 },
	{ CCI_REG16(0x0114), 0x0300 },
	{ CCI_REG16(0x0110), 0x0002 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x00b1 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0005 },
	{ CCI_REG16(0x030c), 0x0006 },
	{ CCI_REG16(0x030e), 0x0119 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x0342), 0x16b0 },
	{ CCI_REG16(0x0340), 0x0c86 },
	{ CCI_REG16(0x0202), 0x0200 },
	{ CCI_REG16(0x0200), 0x00c6 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x0b08), 0x0000 },
	{ CCI_REG16(0x0b00), 0x0007 },
	{ CCI_REG16(0x316a), 0x00a0 },
};

/*
 * 4208x3120 at 30 fps, the firmware's timing (line length 5808, frame length
 * 3206): 410 Mpixel/s during a line, twice the binned mode's.
 */
static const struct cci_reg_sequence s5k3l8_mode_4208x3120[] = {
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0f74 },
	{ CCI_REG16(0x6f12), 0x0040 },
	{ CCI_REG16(0x6f12), 0x0040 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x0344), 0x0008 },
	{ CCI_REG16(0x0346), 0x0008 },
	{ CCI_REG16(0x0348), 0x1077 },
	{ CCI_REG16(0x034a), 0x0c37 },
	{ CCI_REG16(0x034c), 0x1070 },
	{ CCI_REG16(0x034e), 0x0c30 },
	{ CCI_REG16(0x0900), 0x0011 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x0114), 0x0300 },
	{ CCI_REG16(0x0110), 0x0002 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x00b1 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0005 },
	{ CCI_REG16(0x030c), 0x0006 },
	{ CCI_REG16(0x030e), 0x0119 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x0342), 0x16b0 },
	{ CCI_REG16(0x0340), 0x0c86 },
	{ CCI_REG16(0x0202), 0x0200 },
	{ CCI_REG16(0x0200), 0x00c6 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x0b08), 0x0000 },
	{ CCI_REG16(0x0b00), 0x0007 },
	{ CCI_REG16(0x316a), 0x00a0 },
};

struct s5k3l8_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

static const struct s5k3l8_mode s5k3l8_modes[] = {
	{ 2104, 1560, 5808, 3206, s5k3l8_mode_2104x1560, ARRAY_SIZE(s5k3l8_mode_2104x1560) },
	{ 4208, 3120, 5808, 3206, s5k3l8_mode_4208x3120, ARRAY_SIZE(s5k3l8_mode_4208x3120) },
};

struct s5k3l8 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct regulator *dovdd, *avdd, *dvdd;
	struct gpio_desc *reset;
	struct gpio_desc *powerdown;

	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;
	const struct s5k3l8_mode *mode;
};

#define to_s5k3l8(_sd) container_of(_sd, struct s5k3l8, sd)

static const s64 s5k3l8_link_freqs[] = { S5K3L8_LINK_FREQ };

/* Order and delays of the firmware: clock, DOVDD, AVDD, DVDD, PDN, reset */
static int s5k3l8_power_on(struct s5k3l8 *sensor)
{
	int ret;

	ret = clk_prepare_enable(sensor->mclk);
	if (ret)
		return ret;
	ret = regulator_enable(sensor->dovdd);
	if (ret)
		goto err_clk;
	ret = regulator_enable(sensor->avdd);
	if (ret)
		goto err_dovdd;
	ret = regulator_enable(sensor->dvdd);
	if (ret)
		goto err_avdd;
	usleep_range(5000, 6000);

	gpiod_set_value_cansleep(sensor->powerdown, 1);
	usleep_range(4000, 5000);
	gpiod_set_value_cansleep(sensor->powerdown, 0);
	gpiod_set_value_cansleep(sensor->reset, 1);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(sensor->reset, 0);
	usleep_range(10000, 11000);

	return 0;

err_avdd:
	regulator_disable(sensor->avdd);
err_dovdd:
	regulator_disable(sensor->dovdd);
err_clk:
	clk_disable_unprepare(sensor->mclk);
	return ret;
}

static void s5k3l8_power_off(struct s5k3l8 *sensor)
{
	gpiod_set_value_cansleep(sensor->reset, 1);
	gpiod_set_value_cansleep(sensor->powerdown, 1);
	regulator_disable(sensor->dvdd);
	regulator_disable(sensor->avdd);
	regulator_disable(sensor->dovdd);
	clk_disable_unprepare(sensor->mclk);
}

static int s5k3l8_runtime_resume(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);

	return s5k3l8_power_on(to_s5k3l8(sd));
}

static int s5k3l8_runtime_suspend(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);

	s5k3l8_power_off(to_s5k3l8(sd));

	return 0;
}

static int s5k3l8_identify(struct s5k3l8 *sensor)
{
	u64 id;
	int ret;

	ret = cci_read(sensor->regmap, S5K3L8_REG_CHIP_ID, &id, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "cannot read the chip ID\n");
	if (id != S5K3L8_CHIP_ID)
		return dev_err_probe(sensor->dev, -ENODEV,
				     "unexpected chip ID %#llx\n", id);

	return 0;
}

static int s5k3l8_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k3l8 *sensor = container_of(ctrl->handler, struct s5k3l8, ctrls);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		/* The exposure has to stay below the frame length */
		int max = sensor->mode->height + ctrl->val - S5K3L8_EXPOSURE_MARGIN;

		ret = __v4l2_ctrl_modify_range(sensor->exposure,
					       S5K3L8_EXPOSURE_MIN, max, 1,
					       min(sensor->exposure->val, max));
		if (ret)
			return ret;
	}

	if (!pm_runtime_get_if_in_use(sensor->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sensor->regmap, S5K3L8_REG_EXPOSURE, ctrl->val,
				NULL);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(sensor->regmap, S5K3L8_REG_AGAIN, ctrl->val,
				NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sensor->regmap, S5K3L8_REG_VTS,
				sensor->mode->height + ctrl->val, NULL);
		break;
	default:
		break;
	}

	pm_runtime_put(sensor->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k3l8_ctrl_ops = {
	.s_ctrl = s5k3l8_s_ctrl,
};

static int s5k3l8_init_controls(struct s5k3l8 *sensor)
{
	struct v4l2_ctrl_handler *hdl = &sensor->ctrls;
	struct v4l2_fwnode_device_properties props;
	const struct s5k3l8_mode *mode = sensor->mode;
	struct v4l2_ctrl *ctrl;
	int ret;

	v4l2_ctrl_handler_init(hdl, 8);

	v4l2_ctrl_new_std(hdl, &s5k3l8_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  S5K3L8_PIXEL_RATE, S5K3L8_PIXEL_RATE, 1,
			  S5K3L8_PIXEL_RATE);
	ctrl = v4l2_ctrl_new_int_menu(hdl, &s5k3l8_ctrl_ops, V4L2_CID_LINK_FREQ,
				      0, 0, s5k3l8_link_freqs);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	sensor->hblank = v4l2_ctrl_new_std(hdl, &s5k3l8_ctrl_ops, V4L2_CID_HBLANK,
					   mode->hts - mode->width,
					   mode->hts - mode->width, 1,
					   mode->hts - mode->width);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	sensor->vblank = v4l2_ctrl_new_std(hdl, &s5k3l8_ctrl_ops, V4L2_CID_VBLANK,
					   mode->vts - mode->height,
					   S5K3L8_VTS_MAX - mode->height, 1,
					   mode->vts - mode->height);
	sensor->exposure = v4l2_ctrl_new_std(hdl, &s5k3l8_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5K3L8_EXPOSURE_MIN,
					     mode->vts - S5K3L8_EXPOSURE_MARGIN,
					     1, 0x0200);
	v4l2_ctrl_new_std(hdl, &s5k3l8_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K3L8_AGAIN_MIN, S5K3L8_AGAIN_MAX, 1, S5K3L8_AGAIN_MIN);

	ret = v4l2_fwnode_device_parse(sensor->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(hdl, &s5k3l8_ctrl_ops, &props);

	if (hdl->error) {
		ret = hdl->error;
		v4l2_ctrl_handler_free(hdl);
		return ret;
	}
	sensor->sd.ctrl_handler = hdl;

	return 0;
}

static int s5k3l8_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k3l8 *sensor = to_s5k3l8(sd);
	int ret;

	ret = pm_runtime_resume_and_get(sensor->dev);
	if (ret)
		return ret;

	ret = cci_multi_reg_write(sensor->regmap, s5k3l8_init,
				  ARRAY_SIZE(s5k3l8_init), NULL);
	if (!ret)
		ret = cci_multi_reg_write(sensor->regmap, sensor->mode->regs,
					  sensor->mode->num_regs, NULL);
	if (!ret)
		ret = __v4l2_ctrl_handler_setup(&sensor->ctrls);
	if (!ret)
		ret = cci_write(sensor->regmap, S5K3L8_REG_MODE_SELECT,
				S5K3L8_MODE_STREAMING, NULL);
	if (ret) {
		dev_err(sensor->dev, "cannot start streaming: %d\n", ret);
		pm_runtime_put(sensor->dev);
	}

	return ret;
}

static int s5k3l8_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5k3l8 *sensor = to_s5k3l8(sd);

	cci_write(sensor->regmap, S5K3L8_REG_MODE_SELECT, 0, NULL);
	pm_runtime_put(sensor->dev);

	return 0;
}

static void s5k3l8_fill_format(struct v4l2_mbus_framefmt *fmt,
			       const struct s5k3l8_mode *mode)
{
	fmt->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k3l8_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	s5k3l8_fill_format(v4l2_subdev_state_get_format(state, 0),
			   &s5k3l8_modes[0]);

	return 0;
}

static int s5k3l8_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SGRBG10_1X10;

	return 0;
}

static int s5k3l8_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5k3l8_modes) ||
	    fse->code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;
	fse->min_width = s5k3l8_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k3l8_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k3l8_set_fmt(struct v4l2_subdev *sd,
			  const struct v4l2_subdev_client_info *ci,
			  struct v4l2_subdev_state *state,
			  struct v4l2_subdev_format *format)
{
	struct s5k3l8 *sensor = to_s5k3l8(sd);
	const struct s5k3l8_mode *mode;

	mode = v4l2_find_nearest_size(s5k3l8_modes, ARRAY_SIZE(s5k3l8_modes),
				      width, height, format->format.width,
				      format->format.height);
	s5k3l8_fill_format(&format->format, mode);
	*v4l2_subdev_state_get_format(state, 0) = format->format;

	if (format->which == V4L2_SUBDEV_FORMAT_ACTIVE && mode != sensor->mode) {
		if (v4l2_subdev_is_streaming(sd))
			return -EBUSY;
		sensor->mode = mode;
		/* The blanking and exposure ranges follow the mode */
		__v4l2_ctrl_modify_range(sensor->hblank, mode->hts - mode->width,
					 mode->hts - mode->width, 1,
					 mode->hts - mode->width);
		__v4l2_ctrl_modify_range(sensor->vblank, mode->vts - mode->height,
					 S5K3L8_VTS_MAX - mode->height, 1,
					 mode->vts - mode->height);
		__v4l2_ctrl_s_ctrl(sensor->vblank, mode->vts - mode->height);
	}

	return 0;
}

static int s5k3l8_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		/* Both modes read the whole active array, 4208x3120 */
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = 4208;
		sel->r.height = 3120;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct v4l2_subdev_video_ops s5k3l8_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k3l8_pad_ops = {
	.enum_mbus_code = s5k3l8_enum_mbus_code,
	.enum_frame_size = s5k3l8_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = s5k3l8_set_fmt,
	.get_selection = s5k3l8_get_selection,
	.enable_streams = s5k3l8_enable_streams,
	.disable_streams = s5k3l8_disable_streams,
};

static const struct v4l2_subdev_ops s5k3l8_subdev_ops = {
	.video = &s5k3l8_video_ops,
	.pad = &s5k3l8_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k3l8_internal_ops = {
	.init_state = s5k3l8_init_state,
};

static int s5k3l8_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5k3l8 *sensor;
	int ret;

	sensor = devm_kzalloc(dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = dev;
	sensor->mode = &s5k3l8_modes[0];
	sensor->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(sensor->regmap))
		return PTR_ERR(sensor->regmap);

	sensor->mclk = devm_clk_get(dev, NULL);
	if (IS_ERR(sensor->mclk))
		return dev_err_probe(dev, PTR_ERR(sensor->mclk), "no clock\n");

	sensor->dovdd = devm_regulator_get(dev, "dovdd");
	if (IS_ERR(sensor->dovdd))
		return dev_err_probe(dev, PTR_ERR(sensor->dovdd), "no dovdd\n");
	sensor->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(sensor->avdd))
		return dev_err_probe(dev, PTR_ERR(sensor->avdd), "no avdd\n");
	sensor->dvdd = devm_regulator_get(dev, "dvdd");
	if (IS_ERR(sensor->dvdd))
		return dev_err_probe(dev, PTR_ERR(sensor->dvdd), "no dvdd\n");

	/* Both held asserted (low) while the sensor is off */
	sensor->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->reset))
		return dev_err_probe(dev, PTR_ERR(sensor->reset), "no reset GPIO\n");
	sensor->powerdown = devm_gpiod_get_optional(dev, "powerdown",
						    GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->powerdown))
		return dev_err_probe(dev, PTR_ERR(sensor->powerdown),
				     "no powerdown GPIO\n");

	ret = clk_set_rate(sensor->mclk, S5K3L8_MCLK_RATE);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set the clock rate\n");
	if (clk_get_rate(sensor->mclk) != S5K3L8_MCLK_RATE)
		dev_warn(dev, "clock is %lu Hz, not %u Hz\n",
			 clk_get_rate(sensor->mclk), S5K3L8_MCLK_RATE);

	v4l2_i2c_subdev_init(&sensor->sd, client, &s5k3l8_subdev_ops);
	sensor->sd.internal_ops = &s5k3l8_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	sensor->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = s5k3l8_power_on(sensor);
	if (ret)
		return ret;
	ret = s5k3l8_identify(sensor);
	s5k3l8_power_off(sensor);
	if (ret)
		return ret;

	ret = s5k3l8_init_controls(sensor);
	if (ret)
		return ret;
	ret = media_entity_pads_init(&sensor->sd.entity, 1, &sensor->pad);
	if (ret)
		goto err_ctrls;
	sensor->sd.state_lock = sensor->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&sensor->sd);
	if (ret)
		goto err_entity;

	pm_runtime_enable(dev);
	ret = v4l2_async_register_subdev_sensor(&sensor->sd);
	if (ret)
		goto err_pm;

	return 0;

err_pm:
	pm_runtime_disable(dev);
	v4l2_subdev_cleanup(&sensor->sd);
err_entity:
	media_entity_cleanup(&sensor->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&sensor->ctrls);
	return ret;
}

static void s5k3l8_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k3l8 *sensor = to_s5k3l8(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&sensor->ctrls);
	pm_runtime_disable(sensor->dev);
	if (!pm_runtime_status_suspended(sensor->dev))
		s5k3l8_power_off(sensor);
	pm_runtime_set_suspended(sensor->dev);
}

static DEFINE_RUNTIME_DEV_PM_OPS(s5k3l8_pm_ops, s5k3l8_runtime_suspend,
				 s5k3l8_runtime_resume, NULL);

static const struct of_device_id s5k3l8_of_match[] = {
	{ .compatible = "samsung,s5k3l8" },
	{ }
};
MODULE_DEVICE_TABLE(of, s5k3l8_of_match);

static struct i2c_driver s5k3l8_driver = {
	.driver = {
		.name = "s5k3l8",
		.of_match_table = s5k3l8_of_match,
		.pm = pm_ptr(&s5k3l8_pm_ops),
	},
	.probe = s5k3l8_probe,
	.remove = s5k3l8_remove,
};
module_i2c_driver(s5k3l8_driver);

MODULE_DESCRIPTION("Samsung S5K3L8 image sensor");
MODULE_LICENSE("GPL");
