// SPDX-License-Identifier: GPL-2.0-only
/*
 * Touch controller prober for the Xiaomi Redmi Note 4 (MTK, "nikel")
 *
 * The phone was built with one of three touch controllers on the same
 * I2C bus, sharing supply, reset and interrupt lines: FocalTech FT5346
 * (0x38), Atmel maXTouch mXT308U (0x4a) or Goodix GT915L (0x5d). The
 * device tree describes all of them with status "fail-needs-probe". This
 * driver powers and resets the controllers once, enables the node of the
 * one that answers, and leaves everything else to its driver: no other
 * driver ever touches the shared lines of a controller that is not there.
 *
 * The reset is the Goodix one (interrupt line low while reset rises, so
 * that a GT915L takes address 0x5d), followed by the start-up time of the
 * slowest part. The resources are taken from the Goodix node, the only one
 * that names the interrupt line as a GPIO.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/i2c-of-prober.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/sysfs.h>

#define DRV_NAME		"nikel-ts-prober"
#define NIKEL_TS_TYPE		"touchscreen"
#define NIKEL_TS_RES_COMPATIBLE	"goodix,gt911"

/* Reset held after power-up (GT9xx T2 > 10 ms) */
#define NIKEL_TS_RESET_MS	20
/* Interrupt line held after the reset rises (GT9xx T4 > 5 ms) */
#define NIKEL_TS_ADDR_LATCH_US	6000
/* FT5x46 answers 200-300 ms after a reset; mXT and GT9xx are faster */
#define NIKEL_TS_BOOT_MS	300

struct nikel_ts_ctx {
	struct regulator *supply;
	struct gpio_desc *reset;
	struct gpio_desc *irq;
};

static void nikel_ts_put_gpios(struct nikel_ts_ctx *ctx)
{
	gpiod_put(ctx->irq);
	ctx->irq = NULL;
	gpiod_put(ctx->reset);
	ctx->reset = NULL;
}

static int nikel_ts_enable(struct device *dev, struct device_node *bus_node,
			   void *data)
{
	struct nikel_ts_ctx *ctx = data;
	struct fwnode_handle *fwnode;
	int ret;

	struct device_node *node __free(device_node) =
		of_get_compatible_child(bus_node, NIKEL_TS_RES_COMPATIBLE);
	if (!node)
		return dev_err_probe(dev, -ENODEV, "No %s node\n",
				     NIKEL_TS_RES_COMPATIBLE);
	fwnode = of_fwnode_handle(node);

	ctx->supply = of_regulator_get_optional(dev, node, "AVDD28");
	if (IS_ERR(ctx->supply))
		return dev_err_probe(dev, PTR_ERR(ctx->supply),
				     "Failed to get the supply\n");

	ctx->reset = fwnode_gpiod_get_index(fwnode, "reset", 0, GPIOD_ASIS,
					    DRV_NAME);
	if (IS_ERR(ctx->reset)) {
		ret = dev_err_probe(dev, PTR_ERR(ctx->reset),
				    "Failed to get the reset line\n");
		ctx->reset = NULL;
		goto err_put_supply;
	}

	ctx->irq = fwnode_gpiod_get_index(fwnode, "irq", 0, GPIOD_ASIS,
					  DRV_NAME);
	if (IS_ERR(ctx->irq)) {
		ret = dev_err_probe(dev, PTR_ERR(ctx->irq),
				    "Failed to get the interrupt line\n");
		ctx->irq = NULL;
		goto err_put_gpios;
	}

	/* Raw levels: the nodes do not agree on the reset line's polarity */
	ret = gpiod_direction_output_raw(ctx->reset, 0);
	if (!ret)
		ret = gpiod_direction_output_raw(ctx->irq, 0);
	if (ret)
		goto err_put_gpios;

	ret = regulator_enable(ctx->supply);
	if (ret)
		goto err_put_gpios;

	msleep(NIKEL_TS_RESET_MS);
	gpiod_set_raw_value_cansleep(ctx->reset, 1);
	usleep_range(NIKEL_TS_ADDR_LATCH_US, 2 * NIKEL_TS_ADDR_LATCH_US);
	gpiod_direction_input(ctx->irq);
	msleep(NIKEL_TS_BOOT_MS);

	return 0;

err_put_gpios:
	nikel_ts_put_gpios(ctx);
err_put_supply:
	regulator_put(ctx->supply);
	ctx->supply = NULL;
	return ret;
}

/* The driver of the controller found requests the same lines */
static void nikel_ts_cleanup_early(struct device *dev, void *data)
{
	nikel_ts_put_gpios(data);
}

static void nikel_ts_cleanup(struct device *dev, void *data)
{
	struct nikel_ts_ctx *ctx = data;

	nikel_ts_put_gpios(ctx);
	regulator_disable(ctx->supply);
	regulator_put(ctx->supply);
	ctx->supply = NULL;
}

static const struct i2c_of_probe_ops nikel_ts_ops = {
	.enable = nikel_ts_enable,
	.cleanup_early = nikel_ts_cleanup_early,
	.cleanup = nikel_ts_cleanup,
};

static const struct i2c_of_probe_cfg nikel_ts_cfg = {
	.ops = &nikel_ts_ops,
	.type = NIKEL_TS_TYPE,
};

/*
 * A path that does not depend on the controller fitted, for userspace:
 * /sys/devices/platform/nikel-ts-prober/touchscreen/double_tap_wake.
 */
static void nikel_ts_link(struct device *dev)
{
	struct device_node *node;

	node = of_find_node_by_name(NULL, NIKEL_TS_TYPE);
	if (!node)
		return;

	struct device_node *bus_node __free(device_node) = of_get_parent(node);

	of_node_put(node);
	if (!bus_node)
		return;

	for_each_child_of_node_with_prefix(bus_node, child, NIKEL_TS_TYPE) {
		struct i2c_client *client;

		if (!of_device_is_available(child))
			continue;

		client = of_find_i2c_device_by_node(child);
		if (!client)
			continue;

		dev_info(dev, "touch controller at 0x%02x\n", client->addr);
		if (sysfs_create_link(&dev->kobj, &client->dev.kobj,
				      NIKEL_TS_TYPE))
			dev_warn(dev, "Failed to link the touchscreen\n");
		put_device(&client->dev);
		return;
	}

	dev_warn(dev, "No touch controller answered\n");
}

static int nikel_ts_prober_probe(struct platform_device *pdev)
{
	struct nikel_ts_ctx ctx = { };
	int ret;

	ret = i2c_of_probe_component(&pdev->dev, &nikel_ts_cfg, &ctx);
	if (ret)
		return ret;

	nikel_ts_link(&pdev->dev);

	return 0;
}

static void nikel_ts_prober_remove(struct platform_device *pdev)
{
	sysfs_remove_link(&pdev->dev.kobj, NIKEL_TS_TYPE);
}

static struct platform_driver nikel_ts_prober_driver = {
	.probe = nikel_ts_prober_probe,
	.remove = nikel_ts_prober_remove,
	.driver = {
		.name = DRV_NAME,
		/* The controllers take 300 ms to start: do not hold up boot */
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
};

static struct platform_device *nikel_ts_prober_pdev;

static int __init nikel_ts_prober_init(void)
{
	int ret;

	if (!of_machine_is_compatible("xiaomi,nikel"))
		return -ENODEV;

	ret = platform_driver_register(&nikel_ts_prober_driver);
	if (ret)
		return ret;

	nikel_ts_prober_pdev = platform_device_register_simple(DRV_NAME,
							       PLATFORM_DEVID_NONE,
							       NULL, 0);
	if (IS_ERR(nikel_ts_prober_pdev)) {
		platform_driver_unregister(&nikel_ts_prober_driver);
		return PTR_ERR(nikel_ts_prober_pdev);
	}

	return 0;
}
module_init(nikel_ts_prober_init);

static void __exit nikel_ts_prober_exit(void)
{
	platform_device_unregister(nikel_ts_prober_pdev);
	platform_driver_unregister(&nikel_ts_prober_driver);
}
module_exit(nikel_ts_prober_exit);

MODULE_DESCRIPTION("Touch controller prober for the Xiaomi Redmi Note 4 (MTK)");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("I2C_OF_PROBER");
