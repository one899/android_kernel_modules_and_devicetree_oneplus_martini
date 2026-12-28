/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/firmware.h>
#include <linux/of_address.h>
#include <linux/soc/qcom/mdt_loader.h>
#include "vidc_power_618.h"

static void *vidc_load_firmware(struct platform_device *pdev)
{
	const struct firmware *fw;
	struct qcom_scm_pas_metadata metadata = {};
	struct device_node *node;
	struct resource region;
	void *mapping;
	ssize_t size;
	int ret;

	node = of_parse_phandle(pdev->dev.of_node, "memory-region", 0);
	if (!node)
		return ERR_PTR(-EINVAL);
	ret = of_address_to_resource(node, 0, &region);
	of_node_put(node);
	if (ret)
		return ERR_PTR(ret);
	ret = request_firmware(&fw, "qcom/oneplus/martini/vpu20_4v.mbn", &pdev->dev);
	if (ret)
		return ERR_PTR(ret);
	size = qcom_mdt_get_size(fw);
	if (size < 0 || size > resource_size(&region)) {
		ret = -EINVAL;
		goto release;
	}
	mapping = memremap(region.start, resource_size(&region), MEMREMAP_WC);
	if (!mapping) {
		ret = -ENOMEM;
		goto release;
	}
	ret = qcom_mdt_pas_init(&pdev->dev, fw, "qcom/oneplus/martini/vpu20_4v.mbn",
		9, region.start, &metadata);
	if (!ret)
		ret = qcom_mdt_load_no_init(&pdev->dev, fw,
			"qcom/oneplus/martini/vpu20_4v.mbn", mapping,
			region.start, resource_size(&region), NULL);
	memunmap(mapping);
	if (!ret)
		ret = qcom_scm_pas_auth_and_reset(9);
	qcom_scm_pas_metadata_release(&metadata);
	pr_info("VIDC_FW: load/auth rc=%d\n", ret);
release:
	release_firmware(fw);
	return ret ? ERR_PTR(ret) : (void *)9UL;
}

static void vidc_unload_firmware(void *cookie)
{
	int ret = qcom_scm_pas_shutdown((unsigned long)cookie);

	pr_info("VIDC_FW: shutdown rc=%d\n", ret);
}
