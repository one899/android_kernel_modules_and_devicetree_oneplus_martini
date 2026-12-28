/* SPDX-License-Identifier: GPL-2.0-only */
#include "vidc-opp.h"

static inline int vidc_power_domains_on(struct venus_hfi_device *device)
{
	static const char * const names[] = { "venus", "vcodec0", "mx", "mmcx" };
	static const struct dev_pm_domain_attach_data data = {
		.pd_names = names,
		.num_pd_names = ARRAY_SIZE(names),
		.pd_flags = PD_FLAG_NO_DEV_LINK,
	};
	struct device *dev = &device->res->pdev->dev;
	struct dev_pm_domain_list *domains = device->power_domains;
	int count, i, ret;

	/* genpd rejects detachment after its system-sleep prepare step.
	 * Keep the attachment for the device lifetime, and balance only
	 * the runtime references and OPP votes across firmware sleep.
	 */
	if (!domains) {
		count = devm_pm_domain_attach_list(dev, &data, &domains);
		if (count < 0)
			return count;
		if (count != ARRAY_SIZE(names))
			return -ENODEV;
		device->power_domains = domains;
	}
	for (i = 0; i < domains->num_pds; i++) {
		ret = pm_runtime_resume_and_get(domains->pd_devs[i]);
		if (ret < 0)
			goto unwind;
	}
	ret = martini_vidc_vote(device, 240000000);
	if (!ret)
		return 0;
	martini_vidc_vote(device, 0);

unwind:
	while (i--)
		pm_runtime_put_sync(domains->pd_devs[i]);
	return ret;
}

static inline void vidc_power_domains_off(struct venus_hfi_device *device)
{
	struct dev_pm_domain_list *domains = device->power_domains;
	int i;

	if (!domains)
		return;
	martini_vidc_vote(device, 0);
	for (i = domains->num_pds - 1; i >= 0; i--)
		pm_runtime_put_sync(domains->pd_devs[i]);
}
