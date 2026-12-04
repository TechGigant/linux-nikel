// SPDX-License-Identifier: GPL-2.0-only
/*
 * LOCAL: restart the system when Power and Volume-Down are held together.
 *
 * The two keys sit on different input devices (PMIC keys and the SoC keypad),
 * so the sysrq reset sequence, which works per device, cannot be used. On the
 * Redmi Note 4 the bootloader enters fastboot when it sees the same two keys,
 * so keeping them held goes straight from a running system to fastboot.
 */

#include <linux/input.h>
#include <linux/module.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/syscalls.h>
#include <linux/workqueue.h>

static bool power_down, voldown_down;

static void keycombo_reboot_work(struct work_struct *work)
{
	pr_emerg("keycombo-reboot: Power + Volume-Down, restarting\n");
	ksys_sync();
	kernel_restart(NULL);
}
static DECLARE_WORK(keycombo_work, keycombo_reboot_work);

static void keycombo_event(struct input_handle *handle, unsigned int type,
			   unsigned int code, int value)
{
	if (type != EV_KEY)
		return;

	if (code == KEY_POWER)
		power_down = value;
	else if (code == KEY_VOLUMEDOWN)
		voldown_down = value;
	else
		return;

	if (power_down && voldown_down)
		schedule_work(&keycombo_work);
}

static int keycombo_connect(struct input_handler *handler,
			    struct input_dev *dev,
			    const struct input_device_id *id)
{
	struct input_handle *handle;
	int error;

	if (!test_bit(KEY_POWER, dev->keybit) &&
	    !test_bit(KEY_VOLUMEDOWN, dev->keybit))
		return -ENODEV;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "keycombo-reboot";

	error = input_register_handle(handle);
	if (error)
		goto err_free;

	error = input_open_device(handle);
	if (error)
		goto err_unregister;

	return 0;

err_unregister:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return error;
}

static void keycombo_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id keycombo_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ }
};

static struct input_handler keycombo_handler = {
	.event = keycombo_event,
	.connect = keycombo_connect,
	.disconnect = keycombo_disconnect,
	.name = "keycombo-reboot",
	.id_table = keycombo_ids,
};

static int __init keycombo_init(void)
{
	return input_register_handler(&keycombo_handler);
}
device_initcall(keycombo_init);

MODULE_DESCRIPTION("Restart on Power + Volume-Down (local)");
MODULE_LICENSE("GPL");
