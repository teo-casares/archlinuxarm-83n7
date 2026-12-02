// SPDX-License-Identifier: GPL-2.0
/* One-shot sensor-side test. Run after the stage-0 graph is complete. */
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <media/media-device.h>
#include <media/v4l2-subdev.h>
#include <media/v4l2-cci.h>

#define OV02C10_STREAM_CONTROL CCI_REG8(0x0100)

static int read_stream_state(struct device *dev, struct regmap *map, u64 expected)
{
	u64 value;
	int ret = cci_read(map, OV02C10_STREAM_CONTROL, &value, NULL);

	if (ret)
		return ret;
	dev_info(dev, "stream control readback %llu (expected %llu)\n", value, expected);
	return value == expected ? 0 : -EIO;
}

static int test_sensor(struct device *sensor, struct device *receiver)
{
	struct v4l2_subdev *sd = dev_get_drvdata(sensor);
	struct regmap *map = dev_get_regmap(sensor, NULL);
	int ret, stop_ret;

	if (!sensor->driver || strcmp(sensor->driver->name, "ov02c10") ||
	    !receiver->driver || strcmp(receiver->driver->name, "n1x-seninf") ||
	    !map || !sd || !sd->entity.graph_obj.mdev ||
	    sd->entity.graph_obj.mdev->dev != receiver)
		return -ENODEV;

	/* Hold power through standby readback. */
	ret = pm_runtime_resume_and_get(sensor);
	if (ret < 0)
		return ret;
	ret = v4l2_subdev_enable_streams(sd, 0, BIT_ULL(0));
	if (!ret) {
		msleep(100);
		ret = read_stream_state(sensor, map, 1);
		stop_ret = v4l2_subdev_disable_streams(sd, 0, BIT_ULL(0));
		if (!stop_ret)
			stop_ret = read_stream_state(sensor, map, 0);
		if (!ret)
			ret = stop_ret;
	}
	pm_runtime_put(sensor);
	return ret;
}

static int __init stream_test_init(void)
{
	struct device *sensor, *receiver;
	int ret = -ENODEV;

	if (!dmi_match(DMI_SYS_VENDOR, "Microsoft Corporation") ||
	    !dmi_match(DMI_PRODUCT_NAME, "Microsoft Surface Laptop Ultra"))
		return -ENODEV;
	sensor = bus_find_device_by_name(&i2c_bus_type, NULL, "i2c-OVTI02C1:00");
	receiver = bus_find_device_by_name(&platform_bus_type, NULL, "NVDA2820:00");
	if (sensor && receiver) {
		device_lock(sensor);
		device_lock(receiver);
		ret = test_sensor(sensor, receiver);
		device_unlock(receiver);
		device_unlock(sensor);
	}
	put_device(receiver);
	put_device(sensor);
	return ret;
}

static void __exit stream_test_exit(void) {}
module_init(stream_test_init);
module_exit(stream_test_exit);
MODULE_DESCRIPTION("Bounded OV02C10 sensor streaming and standby test");
MODULE_LICENSE("GPL");
