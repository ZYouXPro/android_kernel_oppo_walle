/* SPDX-License-Identifier: GPL-2.0-only */

static void martini_dpu_put_crtc_caps(struct drm_device *dev, void *data)
{
	drm_property_blob_put(data);
}

/* Advertise the controller limits in the format expected by ColorOS SDM. */
static int martini_dpu_add_crtc_caps(struct drm_crtc *crtc, struct dpu_kms *kms)
{
	const struct dpu_mdss_cfg *catalog = kms->catalog;
	const struct dpu_caps *caps = catalog->caps;
	const struct dpu_perf_cfg *perf = catalog->perf;
	struct drm_device *dev = crtc->dev;
	struct drm_property_blob *blob;
	struct drm_property *property;
	char data[768];
	int len, ret;

	if (!of_machine_is_compatible("oneplus,martini") &&
	    !of_machine_is_compatible("qcom,sm7325"))
		return 0;

	/* dpu_kms_hw_init() holds the runtime PM reference across CRTC init. */
	{
		bool is_sm7325 = of_machine_is_compatible("qcom,sm7325");
		u64 max_clk = kms->perf.max_core_clk_rate ?: (is_sm7325 ? 608000000ULL : 0);

		len = scnprintf(data, sizeof(data),
				"hw_version=%u\nmax_linewidth=%u\nmax_blendstages=%u\n"
				"qseed_type=qseed3lite\nhas_src_split=%u\n"
				"max_bandwidth_low=%llu\nmax_bandwidth_high=%llu\n"
				"min_core_ib=%llu\nmin_llcc_ib=%llu\nmin_dram_ib=%llu\n"
				"max_mdp_clk=%llu\nmin_prefill_lines=%u\n"
				"undersized_prefill_lines=%u\nxtra_prefill_lines=%u\n"
				"macrotile_prefill_lines=%u\nyuv_nv12_prefill_lines=%u\n"
				"linear_prefill_lines=%u\ndownscaling_prefill_lines=%u\n"
				"amortizable_threshold=%u\nnum_mnoc_ports=%u\naxi_bus_width=%u\n",
				readl_relaxed(kms->mmio), caps->max_mixer_width,
				caps->max_mixer_blendstages, caps->has_src_split,
				(u64)perf->max_bw_low * 1000, (u64)perf->max_bw_high * 1000,
				(u64)perf->min_core_ib * 1000, (u64)perf->min_llcc_ib * 1000,
				(u64)perf->min_dram_ib * 1000, max_clk,
				perf->min_prefill_lines,
				perf->undersized_prefill_lines ?: (is_sm7325 ? 2 : 0),
				perf->xtra_prefill_lines ?: (is_sm7325 ? 2 : 0),
				perf->macrotile_prefill_lines ?: (is_sm7325 ? 4 : 0),
				perf->yuv_nv12_prefill_lines ?: (is_sm7325 ? 8 : 0),
				perf->linear_prefill_lines ?: (is_sm7325 ? 1 : 0),
				perf->downscaling_prefill_lines ?: (is_sm7325 ? 1 : 0),
				is_sm7325 ? 25 : 0, is_sm7325 ? 2 : 0, is_sm7325 ? 32 : 0);
	}

	blob = drm_property_create_blob(dev, len, data);
	if (IS_ERR(blob))
		return PTR_ERR(blob);

	ret = drmm_add_action_or_reset(dev, martini_dpu_put_crtc_caps, blob);
	if (ret)
		return ret;

	property = drm_property_create(dev, DRM_MODE_PROP_BLOB |
				      DRM_MODE_PROP_IMMUTABLE, "capabilities", 0);
	if (!property)
		return -ENOMEM;

	drm_object_attach_property(&crtc->base, property, blob->base.id);

	property = drm_property_create_range(dev, DRM_MODE_PROP_ATOMIC,
					     "output_fence", 0, U64_MAX);
	if (!property)
		return -ENOMEM;
	drm_object_attach_property(&crtc->base, property, 0);
	return 0;
}
