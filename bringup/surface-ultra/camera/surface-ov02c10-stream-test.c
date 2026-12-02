// SPDX-License-Identifier: GPL-2.0
/* One-shot sensor-side test. Run after the stage-0 graph is complete. */
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/i2c.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <media/media-device.h>
#include <media/v4l2-common.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-subdev.h>
#include <media/v4l2-cci.h>

#define OV02C10_TEST_PATTERN CCI_REG8(0x4503)
#define OV02C10_PATTERN_ENABLE BIT(7)
#define OV02C10_PATTERN_SELECT GENMASK(1, 0)
#define OV02C10_OUTPUT_WIDTH CCI_REG16(0x3808)
#define OV02C10_OUTPUT_HEIGHT CCI_REG16(0x380a)
#define OV02C10_STREAM_CONTROL CCI_REG8(0x0100)
/* reg_addr_frame_count in the Surface OV02C10 sensor descriptor. */
#define OV02C10_FRAME_COUNT CCI_REG8(0x483f)

static bool expect_30fps;
module_param(expect_30fps, bool, 0444);
MODULE_PARM_DESC(expect_30fps, "Check the measured Surface frame rate");

static int read_stream_state(struct device *dev, struct regmap *map, u64 expected)
{
	u64 value;
	int ret = cci_read(map, OV02C10_STREAM_CONTROL, &value, NULL);

	if (ret)
		return ret;
	dev_info(dev, "stream control readback %llu (expected %llu)\n", value, expected);
	return value == expected ? 0 : -EIO;
}

static int check_output_size(struct v4l2_subdev *sd, struct regmap *map)
{
	struct v4l2_subdev_format fmt = { .which = V4L2_SUBDEV_FORMAT_ACTIVE };
	u64 width, height;
	int ret;

	ret = v4l2_subdev_call_state_active(sd, pad, get_fmt, &fmt);
	if (ret)
		return ret;
	ret = cci_read(map, OV02C10_OUTPUT_WIDTH, &width, NULL);
	if (ret)
		return ret;
	ret = cci_read(map, OV02C10_OUTPUT_HEIGHT, &height, NULL);
	if (ret)
		return ret;
	dev_info(sd->dev, "streaming output window %llux%llu, sensor pad %ux%u code %#x\n",
		 width, height, fmt.format.width, fmt.format.height, fmt.format.code);
	if (!width || !height || width != fmt.format.width || height != fmt.format.height ||
	    fmt.format.code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;
	return 0;
}

static int check_frame_counter(struct device *dev, struct regmap *map, bool streaming)
{
	u64 first, last;
	ktime_t start;
	s64 elapsed_ms;
	u8 frames;
	int ret;

	ret = cci_read(map, OV02C10_FRAME_COUNT, &first, NULL);
	if (ret)
		return ret;
	start = ktime_get();
	msleep(streaming ? 1500 : 150);
	ret = cci_read(map, OV02C10_FRAME_COUNT, &last, NULL);
	if (ret)
		return ret;
	elapsed_ms = ktime_ms_delta(ktime_get(), start);
	dev_info(dev, "sensor frame count %llu -> %llu over %lld ms in %s\n",
		 first, last, elapsed_ms,
		 streaming ? "streaming mode" : "standby");
	if (!streaming)
		return first == last ? 0 : -EIO;
	/* The sensor has an 8-bit counter. Discard excessively delayed samples. */
	if (elapsed_ms > 3000)
		return -EAGAIN;
	frames = (u8)(last - first);
	if (!frames)
		return -ETIMEDOUT;
	if (expect_30fps && (1000 * frames < 28 * elapsed_ms ||
			     1000 * frames > 32 * elapsed_ms))
		return -ERANGE;
	return 0;
}

/* Exercise the same color-bar control a capture application would use. */
static int test_color_bars(struct device *dev, struct v4l2_subdev *sd, struct regmap *map)
{
	struct v4l2_ctrl *ctrl = v4l2_ctrl_find(sd->ctrl_handler, V4L2_CID_TEST_PATTERN);
	u64 value;
	int ret, restore;

	if (!ctrl)
		return -ENODEV;
	if (v4l2_ctrl_g_ctrl(ctrl) != 0)
		return -EBUSY;

	ret = v4l2_ctrl_s_ctrl(ctrl, 1);
	if (!ret)
		ret = cci_read(map, OV02C10_TEST_PATTERN, &value, NULL);
	if (!ret && (value & (OV02C10_PATTERN_ENABLE | OV02C10_PATTERN_SELECT)) !=
		    OV02C10_PATTERN_ENABLE)
		ret = -EIO;
	if (!ret)
		ret = check_frame_counter(dev, map, true);

	restore = v4l2_ctrl_s_ctrl(ctrl, 0);
	if (!restore)
		restore = cci_read(map, OV02C10_TEST_PATTERN, &value, NULL);
	if (!restore && (value & OV02C10_PATTERN_ENABLE))
		restore = -EIO;
	if (!ret && !restore)
		dev_info(dev, "sensor color bars enabled during frame count and disabled afterward\n");
	return ret ? ret : restore;
}

static int test_sensor(struct device *sensor, struct device *receiver)
{
	struct v4l2_subdev *sd = dev_get_drvdata(sensor);
	struct regmap *map = dev_get_regmap(sensor, NULL);
	s64 freq;
	int ret, stop_ret;

	if (!sensor->driver || strcmp(sensor->driver->name, "ov02c10") ||
	    !receiver->driver || strcmp(receiver->driver->name, "n1x-seninf") ||
	    !map || !sd || !sd->entity.graph_obj.mdev ||
	    sd->entity.graph_obj.mdev->dev != receiver)
		return -ENODEV;

	freq = v4l2_get_link_freq(&sd->entity.pads[0], 0, 0);
	if (freq < 0)
		return freq;
	dev_info(sensor, "sensor advertises CSI-2 link frequency %lld Hz\n", freq);
	if (freq != (expect_30fps ? 382000000 : 400000000))
		return -ERANGE;

	/* Hold power through standby readback. */
	ret = pm_runtime_resume_and_get(sensor);
	if (ret < 0)
		return ret;
	ret = v4l2_subdev_enable_streams(sd, 0, BIT_ULL(0));
	if (!ret) {
		msleep(100);
		ret = read_stream_state(sensor, map, 1);
		if (!ret)
			ret = check_output_size(sd, map);
		if (!ret)
			ret = test_color_bars(sensor, sd, map);
		stop_ret = v4l2_subdev_disable_streams(sd, 0, BIT_ULL(0));
		if (!stop_ret)
			stop_ret = read_stream_state(sensor, map, 0);
		if (!stop_ret) {
			/* Let the final frame drain before checking for standby. */
			msleep(150);
			stop_ret = check_frame_counter(sensor, map, false);
		}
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
