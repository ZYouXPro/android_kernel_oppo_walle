/* SPDX-License-Identifier: GPL-2.0-only */

bool ams662zs01_frame_pending(struct drm_panel *panel);
void ams662zs01_frame_done(struct drm_panel *panel);

bool ams662zs01_frame_pending(struct drm_panel *panel)
{
	struct ams662zs01 *ctx = to_ams662zs01(panel);

	guard(mutex)(&ctx->lock);
	return ctx->enabled && !ctx->frame_ready;
}
EXPORT_SYMBOL_GPL(ams662zs01_frame_pending);

void ams662zs01_frame_done(struct drm_panel *panel)
{
	struct ams662zs01 *ctx = to_ams662zs01(panel);

	scoped_guard(mutex, &ctx->lock) {
		if (!ctx->enabled || ctx->frame_ready)
			return;
		ctx->frame_ready = true;
	}

	backlight_update_status(panel->backlight);
}
EXPORT_SYMBOL_GPL(ams662zs01_frame_done);
