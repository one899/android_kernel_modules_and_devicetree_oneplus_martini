/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/of.h>
#include <linux/pm_domain.h>

/* The last two power-domain handles in vidc_power_618.h are MX and MMCX.
 * Read their required levels from the same DT OPP table used by Iris.
 */
static int martini_vidc_vote(struct venus_hfi_device *device, u32 hz)
{
	struct dev_pm_domain_list *domains = device->power_domains;
	struct device *dev = &device->res->pdev->dev;
	struct device_node *table, *opp, *required;
	u32 level[2] = { 0, 0 };
	u64 rate;
	int i, ret = -EINVAL;

	if (!domains || domains->num_pds != 4)
		return -ENODEV;
	if (hz) {
		table = of_get_child_by_name(dev->of_node, "opp-table");
		if (!table)
			return -ENOENT;
		for_each_available_child_of_node(table, opp) {
			if (of_property_read_u64(opp, "opp-hz", &rate) || rate != hz)
				continue;
			for (i = 0; i < ARRAY_SIZE(level); ++i) {
				required = of_parse_phandle(opp, "required-opps", i);
				if (!required) {
					ret = -ENOENT;
					break;
				}
				ret = of_property_read_u32(required, "opp-level", &level[i]);
				of_node_put(required);
				if (ret)
					break;
			}
			of_node_put(opp);
			break;
		}
		of_node_put(table);
		if (ret)
			return ret;
	}
	for (i = 0; i < ARRAY_SIZE(level); ++i) {
		ret = dev_pm_domain_set_performance_state(domains->pd_devs[2 + i], level[i]);
		if (ret)
			return ret;
	}
	dev_info_ratelimited(dev, "VIDC OPP %u Hz mx=%u mmcx=%u\n", hz, level[0], level[1]);
	return 0;
}
