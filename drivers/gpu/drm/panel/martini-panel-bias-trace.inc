/* SPDX-License-Identifier: GPL-2.0-only */

static void ams662zs01_trace_bias(struct ams662zs01 *ctx, const char *stage)
{
	struct device_node *node;
	struct spmi_device *pmic;
	struct regmap *map;
	unsigned int ibb_status2 = 0, ibb_status5 = 0;
	int status2_ret = -EPROBE_DEFER, status5_ret = -EPROBE_DEFER;

	node = of_parse_phandle(ctx->dsi->dev.of_node, "oneplus,oled-bias-pmic", 0);
	if (!node) {
		status2_ret = status5_ret = -ENOENT;
		goto trace;
	}

	pmic = spmi_find_device_by_of_node(node);
	of_node_put(node);
	if (!pmic)
		goto trace;

	map = dev_get_regmap(&pmic->dev, NULL);
	if (map) {
		/* PM8350B IBB soft-start completion and SWIRE state. */
		status2_ret = regmap_read(map, 0xf809, &ibb_status2);
		status5_ret = regmap_read(map, 0xf80c, &ibb_status5);
	}
	spmi_device_put(pmic);

trace:
	pr_info("martini_panel_rails stage=%s vddio_uv=%d vddio_enabled=%d vdd_uv=%d vdd_enabled=%d reset=%d vout=%d\n",
		     stage, regulator_get_voltage(ctx->supplies[0].consumer),
		     regulator_is_enabled(ctx->supplies[0].consumer),
		     regulator_get_voltage(ctx->supplies[1].consumer),
		     regulator_is_enabled(ctx->supplies[1].consumer),
		     gpiod_get_value_cansleep(ctx->reset),
		     gpiod_get_value_cansleep(ctx->vout));
	pr_info("martini_panel_bias stage=%s ibb_status2=%#x ret2=%d ibb_status5=%#x ret5=%d\n",
		     stage, ibb_status2, status2_ret, ibb_status5, status5_ret);
}
