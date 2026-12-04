// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: Samsung S5K5E8 5 MP CMOS image sensor.
 *
 * Power sequence, register tables and values are those of the Xiaomi Redmi
 * Note 4 (MT6797) firmware. One mode so far: 1296x972 (2x2 binned), 30 fps,
 * two lanes, RAW10.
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

#define S5K5E8_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K5E8_CHIP_ID			0x5e80
#define S5K5E8_REG_MODE_SELECT		CCI_REG8(0x0100)
#define S5K5E8_REG_EXPOSURE		CCI_REG16(0x0202)	/* lines */
#define S5K5E8_REG_AGAIN		CCI_REG16(0x0204)	/* 0x20 = 1x */
#define S5K5E8_REG_VTS			CCI_REG16(0x0340)

#define S5K5E8_MCLK_RATE		24000000
#define S5K5E8_PIXEL_RATE		168000000
#define S5K5E8_LINK_FREQ		418000000	/* 836 Mbit/s per lane */
#define S5K5E8_HTS			5200
#define S5K5E8_VTS_DEFAULT		1062
#define S5K5E8_VTS_MAX			0xffff
#define S5K5E8_EXPOSURE_MIN		2
#define S5K5E8_EXPOSURE_MARGIN		6
#define S5K5E8_AGAIN_MIN		0x20
#define S5K5E8_AGAIN_MAX		0x200
#define S5K5E8_WIDTH			1296
#define S5K5E8_HEIGHT			972

/* Global settings; the stream is stopped */
static const struct cci_reg_sequence s5k5e8_init[] = {
	{ CCI_REG8(0x0100), 0x00 },
	{ CCI_REG8(0x3906), 0x7e },
	{ CCI_REG8(0x3c01), 0x0f },
	{ CCI_REG8(0x3c14), 0x00 },
	{ CCI_REG8(0x3235), 0x08 },
	{ CCI_REG8(0x3063), 0x2e },
	{ CCI_REG8(0x307a), 0x10 },
	{ CCI_REG8(0x307b), 0x0e },
	{ CCI_REG8(0x3079), 0x20 },
	{ CCI_REG8(0x3070), 0x05 },
	{ CCI_REG8(0x3067), 0x06 },
	{ CCI_REG8(0x3071), 0x62 },
	{ CCI_REG8(0x3203), 0x43 },
	{ CCI_REG8(0x3205), 0x43 },
	{ CCI_REG8(0x320b), 0x42 },
	{ CCI_REG8(0x3007), 0x00 },
	{ CCI_REG8(0x3008), 0x14 },
	{ CCI_REG8(0x3020), 0x58 },
	{ CCI_REG8(0x300d), 0x34 },
	{ CCI_REG8(0x300e), 0x17 },
	{ CCI_REG8(0x3021), 0x02 },
	{ CCI_REG8(0x3010), 0x59 },
	{ CCI_REG8(0x3002), 0x01 },
	{ CCI_REG8(0x3005), 0x01 },
	{ CCI_REG8(0x3008), 0x04 },
	{ CCI_REG8(0x300f), 0x70 },
	{ CCI_REG8(0x3010), 0x69 },
	{ CCI_REG8(0x3017), 0x10 },
	{ CCI_REG8(0x3019), 0x19 },
	{ CCI_REG8(0x300c), 0x62 },
	{ CCI_REG8(0x3064), 0x10 },
	{ CCI_REG8(0x3c08), 0x0e },
	{ CCI_REG8(0x3c09), 0x10 },
	{ CCI_REG8(0x3c31), 0x0d },
	{ CCI_REG8(0x3c32), 0xac },
};

/* 1296x972 (2x2 binned), 30 fps, 2 lanes, RAW10; HTS 5200, VTS 1062 */
static const struct cci_reg_sequence s5k5e8_mode_1296x972[] = {
	{ CCI_REG8(0x0100), 0x00 },
	{ CCI_REG8(0x0136), 0x18 },
	{ CCI_REG8(0x0137), 0x00 },
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x18 },
	{ CCI_REG8(0x0307), 0xa8 },
	{ CCI_REG8(0x0308), 0x34 },
	{ CCI_REG8(0x0309), 0x42 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x3c0b), 0x04 },
	{ CCI_REG8(0x3c1c), 0x47 },
	{ CCI_REG8(0x3c1d), 0x15 },
	{ CCI_REG8(0x3c14), 0x04 },
	{ CCI_REG8(0x3c16), 0x00 },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x44 },
	{ CCI_REG8(0x0114), 0x01 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x08 },
	{ CCI_REG8(0x0348), 0x0a },
	{ CCI_REG8(0x0349), 0x27 },
	{ CCI_REG8(0x034a), 0x07 },
	{ CCI_REG8(0x034b), 0x9f },
	{ CCI_REG8(0x034c), 0x05 },
	{ CCI_REG8(0x034d), 0x10 },
	{ CCI_REG8(0x034e), 0x03 },
	{ CCI_REG8(0x034f), 0xcc },
	{ CCI_REG8(0x0900), 0x01 },
	{ CCI_REG8(0x0901), 0x22 },
	{ CCI_REG8(0x0381), 0x01 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0385), 0x01 },
	{ CCI_REG8(0x0387), 0x03 },
	{ CCI_REG8(0x0340), 0x04 },
	{ CCI_REG8(0x0341), 0x26 },
	{ CCI_REG8(0x0342), 0x14 },
	{ CCI_REG8(0x0343), 0x50 },
	{ CCI_REG8(0x0200), 0x00 },
	{ CCI_REG8(0x0201), 0x00 },
	{ CCI_REG8(0x0202), 0x03 },
	{ CCI_REG8(0x0203), 0xde },
	{ CCI_REG8(0x3303), 0x02 },
	{ CCI_REG8(0x3400), 0x01 },
	{ CCI_REG8(0x3306), 0x00 },
	{ CCI_REG8(0x3307), 0x08 },
	{ CCI_REG8(0x3308), 0x0a },
	{ CCI_REG8(0x3309), 0x27 },
	{ CCI_REG8(0x330a), 0x01 },
	{ CCI_REG8(0x330b), 0x01 },
	{ CCI_REG8(0x330e), 0x00 },
	{ CCI_REG8(0x330f), 0x08 },
	{ CCI_REG8(0x3310), 0x07 },
	{ CCI_REG8(0x3311), 0x9f },
	{ CCI_REG8(0x3312), 0x03 },
	{ CCI_REG8(0x3313), 0x01 },
};

/* The firmware's way of starting the stream */
static const struct cci_reg_sequence s5k5e8_stream_on[] = {
	{ CCI_REG8(0x3c16), 0x00 },
	{ CCI_REG8(0x3c0d), 0x04 },
	{ CCI_REG8(0x0100), 0x01 },
	{ CCI_REG8(0x3c22), 0x00 },
	{ CCI_REG8(0x3c22), 0x00 },
	{ CCI_REG8(0x3c0d), 0x00 },
};

struct s5k5e8 {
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
};

#define to_s5k5e8(_sd) container_of(_sd, struct s5k5e8, sd)

static const s64 s5k5e8_link_freqs[] = { S5K5E8_LINK_FREQ };

/* Order and delays of the firmware: reset, AVDD, DVDD, DOVDD, clock, reset released */
static int s5k5e8_power_on(struct s5k5e8 *sensor)
{
	int ret;

	gpiod_set_value_cansleep(sensor->reset, 1);
	usleep_range(1000, 2000);
	ret = regulator_enable(sensor->avdd);
	if (ret)
		return ret;
	ret = regulator_enable(sensor->dvdd);
	if (ret)
		goto err_avdd;
	ret = regulator_enable(sensor->dovdd);
	if (ret)
		goto err_dvdd;
	ret = clk_prepare_enable(sensor->mclk);
	if (ret)
		goto err_dovdd;
	gpiod_set_value_cansleep(sensor->powerdown, 0);
	gpiod_set_value_cansleep(sensor->reset, 0);
	usleep_range(5000, 6000);

	return 0;

err_dovdd:
	regulator_disable(sensor->dovdd);
err_dvdd:
	regulator_disable(sensor->dvdd);
err_avdd:
	regulator_disable(sensor->avdd);
	return ret;
}

static void s5k5e8_power_off(struct s5k5e8 *sensor)
{
	gpiod_set_value_cansleep(sensor->reset, 1);
	gpiod_set_value_cansleep(sensor->powerdown, 1);
	clk_disable_unprepare(sensor->mclk);
	regulator_disable(sensor->dovdd);
	regulator_disable(sensor->dvdd);
	regulator_disable(sensor->avdd);
}

static int s5k5e8_runtime_resume(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);

	return s5k5e8_power_on(to_s5k5e8(sd));
}

static int s5k5e8_runtime_suspend(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);

	s5k5e8_power_off(to_s5k5e8(sd));

	return 0;
}

static int s5k5e8_identify(struct s5k5e8 *sensor)
{
	u64 id;
	int ret;

	ret = cci_read(sensor->regmap, S5K5E8_REG_CHIP_ID, &id, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "cannot read the chip ID\n");
	if (id != S5K5E8_CHIP_ID)
		return dev_err_probe(sensor->dev, -ENODEV,
				     "unexpected chip ID %#llx\n", id);

	return 0;
}

static int s5k5e8_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k5e8 *sensor = container_of(ctrl->handler, struct s5k5e8, ctrls);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		/* The exposure has to stay below the frame length */
		int max = S5K5E8_HEIGHT + ctrl->val - S5K5E8_EXPOSURE_MARGIN;

		ret = __v4l2_ctrl_modify_range(sensor->exposure,
					       S5K5E8_EXPOSURE_MIN, max, 1,
					       min(sensor->exposure->val, max));
		if (ret)
			return ret;
	}

	if (!pm_runtime_get_if_in_use(sensor->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sensor->regmap, S5K5E8_REG_EXPOSURE, ctrl->val,
				NULL);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(sensor->regmap, S5K5E8_REG_AGAIN, ctrl->val,
				NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sensor->regmap, S5K5E8_REG_VTS,
				S5K5E8_HEIGHT + ctrl->val, NULL);
		break;
	default:
		break;
	}

	pm_runtime_put(sensor->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k5e8_ctrl_ops = {
	.s_ctrl = s5k5e8_s_ctrl,
};

static int s5k5e8_init_controls(struct s5k5e8 *sensor)
{
	struct v4l2_ctrl_handler *hdl = &sensor->ctrls;
	struct v4l2_fwnode_device_properties props;
	struct v4l2_ctrl *ctrl;
	int ret;

	v4l2_ctrl_handler_init(hdl, 8);

	v4l2_ctrl_new_std(hdl, &s5k5e8_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  S5K5E8_PIXEL_RATE, S5K5E8_PIXEL_RATE, 1,
			  S5K5E8_PIXEL_RATE);
	ctrl = v4l2_ctrl_new_int_menu(hdl, &s5k5e8_ctrl_ops, V4L2_CID_LINK_FREQ,
				      0, 0, s5k5e8_link_freqs);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	ctrl = v4l2_ctrl_new_std(hdl, &s5k5e8_ctrl_ops, V4L2_CID_HBLANK,
				 S5K5E8_HTS - S5K5E8_WIDTH,
				 S5K5E8_HTS - S5K5E8_WIDTH, 1,
				 S5K5E8_HTS - S5K5E8_WIDTH);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	sensor->vblank = v4l2_ctrl_new_std(hdl, &s5k5e8_ctrl_ops, V4L2_CID_VBLANK,
					   S5K5E8_VTS_DEFAULT - S5K5E8_HEIGHT,
					   S5K5E8_VTS_MAX - S5K5E8_HEIGHT, 1,
					   S5K5E8_VTS_DEFAULT - S5K5E8_HEIGHT);
	sensor->exposure = v4l2_ctrl_new_std(hdl, &s5k5e8_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5K5E8_EXPOSURE_MIN,
					     S5K5E8_VTS_DEFAULT - S5K5E8_EXPOSURE_MARGIN,
					     1, 0x03de);
	v4l2_ctrl_new_std(hdl, &s5k5e8_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K5E8_AGAIN_MIN, S5K5E8_AGAIN_MAX, 1, S5K5E8_AGAIN_MIN);

	ret = v4l2_fwnode_device_parse(sensor->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(hdl, &s5k5e8_ctrl_ops, &props);

	if (hdl->error) {
		ret = hdl->error;
		v4l2_ctrl_handler_free(hdl);
		return ret;
	}
	sensor->sd.ctrl_handler = hdl;

	return 0;
}

static int s5k5e8_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k5e8 *sensor = to_s5k5e8(sd);
	int ret;

	ret = pm_runtime_resume_and_get(sensor->dev);
	if (ret)
		return ret;

	ret = cci_multi_reg_write(sensor->regmap, s5k5e8_init,
				  ARRAY_SIZE(s5k5e8_init), NULL);
	if (!ret)
		ret = cci_multi_reg_write(sensor->regmap, s5k5e8_mode_1296x972,
					  ARRAY_SIZE(s5k5e8_mode_1296x972), NULL);
	if (!ret)
		ret = __v4l2_ctrl_handler_setup(&sensor->ctrls);
	if (!ret)
		ret = cci_multi_reg_write(sensor->regmap, s5k5e8_stream_on,
					  ARRAY_SIZE(s5k5e8_stream_on), NULL);
	if (ret) {
		dev_err(sensor->dev, "cannot start streaming: %d\n", ret);
		pm_runtime_put(sensor->dev);
	}

	return ret;
}

static int s5k5e8_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5k5e8 *sensor = to_s5k5e8(sd);

	cci_write(sensor->regmap, S5K5E8_REG_MODE_SELECT, 0, NULL);
	pm_runtime_put(sensor->dev);

	return 0;
}

static void s5k5e8_fill_format(struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	fmt->width = S5K5E8_WIDTH;
	fmt->height = S5K5E8_HEIGHT;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_601;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k5e8_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	s5k5e8_fill_format(v4l2_subdev_state_get_format(state, 0));

	return 0;
}

static int s5k5e8_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SGRBG10_1X10;

	return 0;
}

static int s5k5e8_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index || fse->code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;
	fse->min_width = S5K5E8_WIDTH;
	fse->max_width = S5K5E8_WIDTH;
	fse->min_height = S5K5E8_HEIGHT;
	fse->max_height = S5K5E8_HEIGHT;

	return 0;
}

static int s5k5e8_set_fmt(struct v4l2_subdev *sd,
			  const struct v4l2_subdev_client_info *ci,
  			struct v4l2_subdev_state *state,
			  struct v4l2_subdev_format *format)
{
	/* One mode */
	s5k5e8_fill_format(&format->format);
	*v4l2_subdev_state_get_format(state, 0) = format->format;

	return 0;
}

static int s5k5e8_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		/* Active array 2592x1944, read out 2x2 binned */
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = 2592;
		sel->r.height = 1944;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct v4l2_subdev_video_ops s5k5e8_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k5e8_pad_ops = {
	.enum_mbus_code = s5k5e8_enum_mbus_code,
	.enum_frame_size = s5k5e8_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = s5k5e8_set_fmt,
	.get_selection = s5k5e8_get_selection,
	.enable_streams = s5k5e8_enable_streams,
	.disable_streams = s5k5e8_disable_streams,
};

static const struct v4l2_subdev_ops s5k5e8_subdev_ops = {
	.video = &s5k5e8_video_ops,
	.pad = &s5k5e8_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k5e8_internal_ops = {
	.init_state = s5k5e8_init_state,
};

static int s5k5e8_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5k5e8 *sensor;
	int ret;

	sensor = devm_kzalloc(dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = dev;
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

	ret = clk_set_rate(sensor->mclk, S5K5E8_MCLK_RATE);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set the clock rate\n");
	if (clk_get_rate(sensor->mclk) != S5K5E8_MCLK_RATE)
		dev_warn(dev, "clock is %lu Hz, not %u Hz\n",
			 clk_get_rate(sensor->mclk), S5K5E8_MCLK_RATE);

	v4l2_i2c_subdev_init(&sensor->sd, client, &s5k5e8_subdev_ops);
	sensor->sd.internal_ops = &s5k5e8_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	sensor->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = s5k5e8_power_on(sensor);
	if (ret)
		return ret;
	ret = s5k5e8_identify(sensor);
	s5k5e8_power_off(sensor);
	if (ret)
		return ret;

	ret = s5k5e8_init_controls(sensor);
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

static void s5k5e8_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k5e8 *sensor = to_s5k5e8(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&sensor->ctrls);
	pm_runtime_disable(sensor->dev);
	if (!pm_runtime_status_suspended(sensor->dev))
		s5k5e8_power_off(sensor);
	pm_runtime_set_suspended(sensor->dev);
}

static DEFINE_RUNTIME_DEV_PM_OPS(s5k5e8_pm_ops, s5k5e8_runtime_suspend,
				 s5k5e8_runtime_resume, NULL);

static const struct of_device_id s5k5e8_of_match[] = {
	{ .compatible = "samsung,s5k5e8" },
	{ }
};
MODULE_DEVICE_TABLE(of, s5k5e8_of_match);

static struct i2c_driver s5k5e8_driver = {
	.driver = {
		.name = "s5k5e8",
		.of_match_table = s5k5e8_of_match,
		.pm = pm_ptr(&s5k5e8_pm_ops),
	},
	.probe = s5k5e8_probe,
	.remove = s5k5e8_remove,
};
module_i2c_driver(s5k5e8_driver);

MODULE_DESCRIPTION("Samsung S5K5E8 image sensor");
MODULE_LICENSE("GPL");
