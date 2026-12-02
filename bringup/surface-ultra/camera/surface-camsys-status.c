// SPDX-License-Identifier: GPL-2.0
/* One-shot Surface ISP1 mailbox resource check and optional status snapshot. */
#include <linux/acpi.h>
#include <linux/dmi.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define CAMSYS_BASE 0x31160000
#define CAMSYS_SIZE 0x1000
#define CAMSYS_IRQ 802
#define CAMSYS_IN_STATUS 0x100
#define CAMSYS_OUT_STATUS 0x104

static bool read_status;
module_param(read_status, bool, 0400);
MODULE_PARM_DESC(read_status, "Read two hardware status registers after resource checks");

static const guid_t mailbox_guid =
	GUID_INIT(0xefbc31ec, 0x204e, 0x48c1,
		  0x99, 0xf6, 0x2f, 0x2a, 0xfb, 0x3a, 0x2b, 0x00);

struct mailbox_resources {
	u32 mem_index;
	u32 irq_index;
	u32 current_index;
	bool mem_found;
	bool irq_found;
};

static int get_resource_index(acpi_handle handle, u32 function, u32 *index)
{
	union acpi_object *pkg, *item;
	int ret = -EINVAL;

	pkg = acpi_evaluate_dsm_typed(handle, &mailbox_guid, 1, function, NULL,
				      ACPI_TYPE_PACKAGE);
	if (!pkg)
		return -ENODEV;
	if (pkg->package.count == 1) {
		item = pkg->package.elements;
		if (item->type == ACPI_TYPE_INTEGER && item->integer.value <= U32_MAX) {
			*index = item->integer.value;
			ret = 0;
		}
	}
	ACPI_FREE(pkg);
	return ret;
}

static acpi_status match_resource(struct acpi_resource *res, void *context)
{
	struct mailbox_resources *info = context;
	u32 index = info->current_index++;

	if (index == info->mem_index && res->type == ACPI_RESOURCE_TYPE_FIXED_MEMORY32)
		info->mem_found = res->data.fixed_memory32.address == CAMSYS_BASE &&
				  res->data.fixed_memory32.address_length == CAMSYS_SIZE;
	if (index == info->irq_index && res->type == ACPI_RESOURCE_TYPE_EXTENDED_IRQ)
		info->irq_found = res->data.extended_irq.interrupt_count == 1 &&
				  res->data.extended_irq.interrupts[0] == CAMSYS_IRQ;
	return AE_OK;
}

static int check_mailbox(struct platform_device *pdev)
{
	struct mailbox_resources info = {};
	acpi_handle handle = ACPI_HANDLE(&pdev->dev);
	void __iomem *regs;
	struct resource *res;
	u32 in_status, out_status;
	int ret, i;

	if (!handle || !device_is_registered(&pdev->dev))
		return -ENODEV;
	if (pdev->dev.driver)
		return -EBUSY;
	ret = get_resource_index(handle, 1, &info.mem_index);
	if (ret)
		return ret;
	ret = get_resource_index(handle, 2, &info.irq_index);
	if (ret)
		return ret;
	if (ACPI_FAILURE(acpi_walk_resources(handle, METHOD_NAME__CRS, match_resource, &info)) ||
	    !info.mem_found || !info.irq_found)
		return -ENODEV;

	for (i = 0; (res = platform_get_resource(pdev, IORESOURCE_MEM, i)); i++)
		if (res->start == CAMSYS_BASE && resource_size(res) == CAMSYS_SIZE)
			break;
	if (!res)
		return -ENODEV;
	if (!request_mem_region(res->start, resource_size(res), KBUILD_MODNAME))
		return -EBUSY;
	dev_info(&pdev->dev, "camera mailbox %pR (ACPI index %u), GSI %u (index %u)\n",
		 res, info.mem_index, CAMSYS_IRQ, info.irq_index);
	if (!read_status) {
		release_mem_region(res->start, resource_size(res));
		return 0;
	}
	regs = ioremap(res->start, resource_size(res));
	if (!regs) {
		release_mem_region(res->start, resource_size(res));
		return -ENOMEM;
	}
	in_status = readl(regs + CAMSYS_IN_STATUS);
	out_status = readl(regs + CAMSYS_OUT_STATUS);
	iounmap(regs);
	release_mem_region(res->start, resource_size(res));
	dev_info(&pdev->dev, "camera mailbox status IN=%#010x OUT=%#010x\n",
		 in_status, out_status);
	return 0;
}

static int __init surface_camsys_status_init(void)
{
	struct device *dev;
	int ret;

	if (!dmi_match(DMI_SYS_VENDOR, "Microsoft Corporation") ||
	    !dmi_match(DMI_PRODUCT_NAME, "Microsoft Surface Laptop Ultra"))
		return -ENODEV;
	dev = bus_find_device_by_name(&platform_bus_type, NULL, "NVDA2801:00");
	if (!dev)
		return -ENODEV;
	device_lock(dev);
	ret = check_mailbox(to_platform_device(dev));
	device_unlock(dev);
	put_device(dev);
	return ret;
}

static void __exit surface_camsys_status_exit(void) {}
module_init(surface_camsys_status_init);
module_exit(surface_camsys_status_exit);
MODULE_DESCRIPTION("Surface Laptop Ultra camera mailbox resource and status probe");
MODULE_LICENSE("GPL");
