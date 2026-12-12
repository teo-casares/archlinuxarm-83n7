// SPDX-License-Identifier: GPL-2.0
/*
 * Diagnostic board glue for the Microsoft Surface Laptop Ultra RGB camera.
 * Graph layout adapted from bringup/yoga-9n/camera/yoga9n-cam.c.
 * CAMF lists the GPIO roles in _DSM function 2, in _CRS order.
 * The stock sensor driver expects 19.2 MHz. Surface timing uses 12 MHz.
 * The Windows sensor tables select two lanes. The Surface mode specifies 764 Mbit/s per lane.
 */
#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/property.h>
#include <dt-bindings/media/video-interfaces.h>

static const struct acpi_gpio_params campower = { 0, 0, false };
static const struct acpi_gpio_params avdd = { 1, 0, false };
static const struct acpi_gpio_params reset = { 2, 0, true };
static const struct acpi_gpio_params mclk = { 3, 0, false };
static const struct acpi_gpio_params pled = { 4, 0, false };
static const struct acpi_gpio_mapping surface_gpios[] = {
	{ "campower-gpios", &campower, 1 },
	{ "avdd-gpios", &avdd, 1 },
	{ "reset-gpios", &reset, 1 },
	{ "mclk-gpios", &mclk, 1 },
	{ "pled-gpios", &pled, 1 },
	{}
};

static const u32 surface_camf_data_lanes[] = { 1, 2 };
static u64 surface_camf_link_freqs[] = { 400000000ULL };

static bool surface_timing;
module_param(surface_timing, bool, 0444);
MODULE_PARM_DESC(surface_timing, "Describe the Surface sensor's 12 MHz clock");

static const struct property_entry surface_12mhz_props[] = {
	PROPERTY_ENTRY_U32("clock-frequency", 12000000),
	{ }
};

static const struct property_entry surface_camf_sensor_props[] = {
	PROPERTY_ENTRY_U32("clock-frequency", 19200000),
	{ }
};

/* The two endpoints reference each other. */
static const struct software_node surface_camf_ep_node;
static const struct software_node surface_seni_ep_node;

static const struct property_entry surface_camf_ep_props[] = {
	PROPERTY_ENTRY_U32("bus-type", MEDIA_BUS_TYPE_CSI2_DPHY),
	PROPERTY_ENTRY_U32_ARRAY("data-lanes", surface_camf_data_lanes),
	PROPERTY_ENTRY_U64_ARRAY("link-frequencies", surface_camf_link_freqs),
	PROPERTY_ENTRY_REF("remote-endpoint", &surface_seni_ep_node),
	{ }
};

static const struct property_entry surface_seni_ep_props[] = {
	PROPERTY_ENTRY_U32("bus-type", MEDIA_BUS_TYPE_CSI2_DPHY),
	PROPERTY_ENTRY_U32_ARRAY("data-lanes", surface_camf_data_lanes),
	PROPERTY_ENTRY_REF("remote-endpoint", &surface_camf_ep_node),
	{ }
};

static struct software_node surface_camf_sensor_node = {
	.name = "surface-ov02c10",
	.properties = surface_camf_sensor_props,
};

static const struct software_node surface_camf_port_node = {
	.name = "port@0",
	.parent = &surface_camf_sensor_node,
};

static const struct software_node surface_camf_ep_node = {
	.name = "endpoint@0",
	.parent = &surface_camf_port_node,
	.properties = surface_camf_ep_props,
};

static const struct software_node surface_seni_node = {
	.name = "surface-seninf",
};

static const struct software_node surface_seni_port_node = {
	.name = "port@0",		/* = CAMF HWIF csiport 0 */
	.parent = &surface_seni_node,
};

static const struct software_node surface_seni_ep_node = {
	.name = "endpoint@0",
	.parent = &surface_seni_port_node,
	.properties = surface_seni_ep_props,
};

static const struct software_node *surface_camf_nodes[] = {
	&surface_camf_sensor_node,
	&surface_camf_port_node,
	&surface_camf_ep_node,
	&surface_seni_node,
	&surface_seni_port_node,
	&surface_seni_ep_node,
	NULL
};

static struct device *sensor, *receiver;
static bool mapped, nodes_ready, sensor_attached, receiver_attached;

/* Rails stay on only during this manual test. ov02c10 owns active-low reset. */
static const char * const supply_names[] = { "pled", "avdd", "campower", "mclk" };
static struct gpio_desc *supplies[ARRAY_SIZE(supply_names)];
static unsigned int enabled_supplies;

static struct device *physical_device(const char *hid)
{
	struct acpi_device *adev = acpi_dev_get_first_match_dev(hid, NULL, -1);
	struct device *dev;

	if (!adev)
		return NULL;
	dev = get_device(acpi_get_first_physical_node(adev));
	acpi_dev_put(adev);
	return dev;
}

static void surface_camera_cleanup(void)
{
	int i;

	if (receiver_attached) {
		device_release_driver(receiver);
		device_remove_software_node(receiver);
	}
	if (sensor_attached) {
		device_release_driver(sensor);
		device_remove_software_node(sensor);
	}
	if (nodes_ready)
		software_node_unregister_node_group(surface_camf_nodes);
	for (i = ARRAY_SIZE(supplies) - 1; i >= 0; i--) {
		if (supplies[i]) {
			if (i < enabled_supplies)
				gpiod_set_value_cansleep(supplies[i], 0);
			gpiod_put(supplies[i]);
		}
	}
	if (mapped)
		acpi_dev_remove_driver_gpios(ACPI_COMPANION(sensor));
	put_device(receiver);
	put_device(sensor);
}

static int __init surface_camera_init(void)
{
	struct i2c_client *client;
	int i, ret;

	if (!dmi_match(DMI_SYS_VENDOR, "Microsoft Corporation") ||
	    !dmi_match(DMI_PRODUCT_NAME, "Microsoft Surface Laptop Ultra"))
		return -ENODEV;

	if (surface_timing) {
		surface_camf_sensor_node.properties = surface_12mhz_props;
		surface_camf_link_freqs[0] = 382000000ULL;
	}

	sensor = physical_device("OVTI02C1");
	receiver = physical_device("NVDA2820");
	client = sensor ? i2c_verify_client(sensor) : NULL;
	if (!client || client->addr != 0x36 || !receiver) {
		ret = -ENODEV;
		goto err;
	}
	device_lock(sensor);
	device_lock(receiver);
	if (sensor->driver || receiver->driver || ACPI_COMPANION(sensor)->driver_gpios ||
	    dev_fwnode(sensor)->secondary || dev_fwnode(receiver)->secondary) {
		ret = -EBUSY;
		goto unlock;
	}
	ret = acpi_dev_add_driver_gpios(ACPI_COMPANION(sensor), surface_gpios);
	if (ret)
		goto unlock;
	mapped = true;
	for (i = 0; i < ARRAY_SIZE(supplies); i++) {
		struct gpio_desc *gpio = gpiod_get(sensor, supply_names[i], GPIOD_ASIS);

		if (IS_ERR(gpio)) {
			ret = dev_err_probe(sensor, PTR_ERR(gpio), "getting %s GPIO\n",
					    supply_names[i]);
			goto unlock;
		}
		supplies[i] = gpio;
		/* The diagnostic starts and finishes with these outputs low. */
		if (gpiod_get_direction(gpio) != 0 || gpiod_get_value_cansleep(gpio) != 0) {
			ret = -EBUSY;
			goto unlock;
		}
	}
	for (i = 0; i < ARRAY_SIZE(supplies); i++) {
		ret = gpiod_direction_output(supplies[i], 1);
		if (ret)
			goto unlock;
		enabled_supplies++;
		usleep_range(2000, 3000);
	}
	ret = software_node_register_node_group(surface_camf_nodes);
	if (ret)
		goto unlock;
	nodes_ready = true;
	ret = device_add_software_node(sensor, &surface_camf_sensor_node);
	if (ret)
		goto unlock;
	sensor_attached = true;
	ret = device_add_software_node(receiver, &surface_seni_node);
	receiver_attached = !ret;
	unlock:
	device_unlock(receiver);
	device_unlock(sensor);
	if (!ret)
		return 0;
err:
	surface_camera_cleanup();
	return ret;
}

module_init(surface_camera_init);
module_exit(surface_camera_cleanup);
MODULE_DESCRIPTION("Surface Laptop Ultra OV02C10 board probe");
MODULE_LICENSE("GPL");
