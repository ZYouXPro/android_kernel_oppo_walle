/* SPDX-License-Identifier: GPL-2.0-only */

#include <drm/display/drm_dsc.h>

static void martini_dsi_put_connector_caps(struct drm_device *dev, void *data)
{
	drm_property_blob_put(data);
}

static int martini_dsi_add_blob(struct drm_connector *connector,
				const char *name, const char *data, size_t len)
{
	struct drm_device *dev = connector->dev;
	struct drm_property_blob *blob;
	struct drm_property *property;
	int ret;

	blob = drm_property_create_blob(dev, len, data);
	if (IS_ERR(blob))
		return PTR_ERR(blob);

	ret = drmm_add_action_or_reset(dev, martini_dsi_put_connector_caps, blob);
	if (ret)
		return ret;

	property = drm_property_create(dev, DRM_MODE_PROP_BLOB |
					      DRM_MODE_PROP_IMMUTABLE, name, 0);
	if (!property)
		return -ENOMEM;

	drm_object_attach_property(&connector->base, property, blob->base.id);
	return 0;
}

/* The vendor HAL uses these blobs to select the primary panel and mode. */
static int martini_dsi_add_connector_caps(struct msm_dsi *dsi,
					 struct drm_connector *connector)
{
	struct drm_device *dev = connector->dev;
	struct drm_dsc_config *dsc;
	struct drm_display_mode mode = { };
	struct drm_property *property;
	char caps[1024];
	int len, ret;

	bool is_sm7325 = of_machine_is_compatible("qcom,sm7325");
	bool is_q3s = is_sm7325 && of_machine_is_compatible("realme,ice");

	if ((!of_machine_is_compatible("oneplus,martini") && !is_sm7325) ||
	    dsi->id != DSI_0 || connector->connector_type != DRM_MODE_CONNECTOR_DSI)
		return 0;

	if (is_sm7325) {
		len = scnprintf(caps, sizeof(caps),
				"display type=primary\ndisplay config=single display\n"
				"panel name=%s\n"
				"panel mode=%s\nqsync support=false\n"
				"dfps support=true\nmin_fps=30\nmax_fps=%u\n"
				"backlight type=wled\n",
				is_q3s ? "21643 ds ili7807s fhd tft lcd panel with dsc" :
					 "21075 ds ili7807s fhd tft lcd panel with dsc",
				msm_dsi_is_cmd_mode(dsi) ? "command" : "video",
				is_q3s ? 144 : 120);
	} else {
		len = scnprintf(caps, sizeof(caps),
				"display type=primary\ndisplay config=single display\n"
				"panel name=samsung ams662zs01 fhd cmd mode dsc dsi panel\n"
				"panel mode=%s\nqsync support=false\ndfps support=false\n",
				msm_dsi_is_cmd_mode(dsi) ? "command" : "video");
	}
	ret = martini_dsi_add_blob(connector, "capabilities", caps, len);
	if (ret)
		return ret;

	dsc = msm_dsi_get_dsc_config(dsi);
	if (is_sm7325 && dsc && dsc->pic_width == 1080 &&
	    dsc->pic_height == 2412) {
		unsigned int i, num_modes = 7;
		u32 switch_mask = (1u << num_modes) - 1;

		mode.hdisplay = dsc->pic_width;
		mode.vdisplay = dsc->pic_height;
		drm_mode_set_name(&mode);
		len = 0;
		for (i = 0; i < num_modes; i++) {
			len += scnprintf(caps + len, sizeof(caps) - len,
					 "mode_name=%s\nbit_clk_rate=%u\n"
					 "topology=sde_singlepipe_dsc\n"
					 "allowed_mode_switch=%u\n",
					 mode.name,
					 is_q3s ? 1328000000u : 1107000000u,
					 switch_mask);
		}
		ret = martini_dsi_add_blob(connector, "mode_properties", caps, len);
		if (ret)
			return ret;
	} else if (msm_dsi_is_cmd_mode(dsi) && dsc && dsc->pic_width == 1080 &&
		   dsc->pic_height == 2400 && dsc->slice_count == 2) {
		mode.hdisplay = dsc->pic_width;
		mode.vdisplay = dsc->pic_height;
		drm_mode_set_name(&mode);
		len = scnprintf(caps, sizeof(caps),
				"mode_name=%s\nbit_clk_rate=1100000000\n"
				"topology=sde_dualpipe_dscmerge\n"
				"mdp_transfer_time_us=12000\nallowed_mode_switch=0\n",
				mode.name);
		ret = martini_dsi_add_blob(connector, "mode_properties", caps, len);
		if (ret)
			return ret;
	}

	property = drm_property_create_range(dev, DRM_MODE_PROP_ATOMIC,
					     "RETIRE_FENCE", 0, U64_MAX);
	if (!property)
		return -ENOMEM;
	drm_object_attach_property(&connector->base, property, 0);
	return 0;
}
