// SPDX-License-Identifier: GPL-2.0-only
/* Standalone SM8350 ICE version and HWKM v1 resource checks. */
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#define ICE_VERSION_OFFSET 0x8

void martini_probe_note(unsigned int row, const char *stage, const char *name, int ret);

static int martini_ice_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	void __iomem *base;
	struct clk *clk;
	char name[24];
	u32 version;
	int ret;

	if (!res || res->start != 0x01d88000 || resource_size(res) != 0x8000 || !dev->pm_domain)
		return dev_err_probe(dev, -EINVAL, "Unexpected ICE resource or power domain\n");
	base = devm_ioremap_resource(dev, res);
	if (IS_ERR(base))
		return dev_err_probe(dev, PTR_ERR(base), "Cannot map ICE aperture\n");
	clk = devm_clk_get(dev, NULL);
	if (IS_ERR(clk))
		return dev_err_probe(dev, PTR_ERR(clk), "Cannot get ICE clock\n");
	ret = clk_prepare_enable(clk);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot enable ICE clock\n");
	version = readl(base + ICE_VERSION_OFFSET);
	clk_disable_unprepare(clk);

	if (version == 0 || version == U32_MAX) {
		martini_probe_note(16, "ICE version", "invalid", version);
		return dev_err_probe(dev, -ENODEV, "Invalid ICE version %#08x\n", version);
	}
	scnprintf(name, sizeof(name), "v%u.%u.%u", version >> 24,
		  (version >> 16) & 0xff, version & 0xffff);
	martini_probe_note(16, "ICE version", name, version);
	dev_info(dev, "ICE %s (%#08x), version only\n", name, version);
	return 0;
}

static const struct of_device_id martini_ice_match[] = {
	{ .compatible = "oneplus,martini-ice-version-probe" },
	{ }
};

static struct platform_driver martini_ice_driver = {
	.probe = martini_ice_probe,
	.driver = {
		.name = "martini-ice-probe",
		.of_match_table = martini_ice_match,
	},
};
builtin_platform_driver(martini_ice_driver);

static int martini_hwkm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *master, *slave;
	struct clk *clk;
	int ret;

	master = platform_get_resource_byname(pdev, IORESOURCE_MEM, "master");
	slave = platform_get_resource_byname(pdev, IORESOURCE_MEM, "slave");
	if (!master || master->start != 0x010c0000 || resource_size(master) != 0x9000 ||
	    !slave || slave->start != 0x01d90000 || resource_size(slave) != 0x9000)
		return dev_err_probe(dev, -EINVAL, "Unexpected HWKM v1 resources\n");

	clk = devm_clk_get(dev, NULL);
	if (IS_ERR(clk))
		return dev_err_probe(dev, PTR_ERR(clk), "Cannot get HWKM clock\n");
	ret = clk_set_rate(clk, 75000000);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot set HWKM clock rate\n");
	ret = clk_prepare_enable(clk);
	if (ret)
		return dev_err_probe(dev, ret, "Cannot enable HWKM clock\n");
	clk_disable_unprepare(clk);
	dev_info(dev, "MARTINI618_HWKM_V1 resources and clock ready\n");
	return 0;
}

static const struct of_device_id martini_hwkm_match[] = {
	{ .compatible = "oneplus,martini-hwkm-v1-probe" },
	{ }
};

static struct platform_driver martini_hwkm_driver = {
	.probe = martini_hwkm_probe,
	.driver = {
		.name = "martini-hwkm-probe",
		.of_match_table = martini_hwkm_match,
	},
};
builtin_platform_driver(martini_hwkm_driver);
