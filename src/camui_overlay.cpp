// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  camui behind the overlay hook, see camui_overlay.h.
 */

#include "camui_overlay.h"

#include "log.h"

namespace dxrcam {

bool
CamuiOverlay::init(const VkCtx &ctx, const OverlayTarget &target)
{
	camui::VkRenderer::Config cfg;
	cfg.physical_device = ctx.phys;
	cfg.device = ctx.device;
	cfg.render_pass = target.render_pass;
	cfg.subpass = target.subpass;
	cfg.color_attachment_count = 1;
	cfg.samples = VK_SAMPLE_COUNT_1_BIT;
	// The overlay pass draws through a UNORM view when it can (exact mock-up
	// blending); on the fallback it is the picture pass's _SRGB view.
	cfg.target_srgb = target.pass_encodes_srgb();
	cfg.frames_in_flight = target.frames_in_flight;
	ready_ = vk_.init(cfg);
	if (!ready_) {
		LOGW("camui: VkRenderer init failed: running without the UI");
	} else {
		LOGW("camui: ready (pass format %d, target_srgb %d, %u frame slots)", (int)target.pass_format,
		     (int)cfg.target_srgb, cfg.frames_in_flight);
	}
	return ready_;
}

void
CamuiOverlay::destroy()
{
	vk_.destroy();
	ready_ = false;
}

void
CamuiOverlay::set_layout(uint32_t tile_w, uint32_t tile_h, uint32_t surface_w, uint32_t surface_h)
{
	if (tile_w == tile_w_ && tile_h == tile_h_ && surface_w == surface_w_ && surface_h == surface_h_) {
		return;
	}
	tile_w_ = tile_w;
	tile_h_ = tile_h;
	surface_w_ = surface_w;
	surface_h_ = surface_h;
	// 1280 dp across the surface (camui's reference), drawn at the tile's pixels.
	const float density = (float)tile_w / 1280.0f;
	ui_.set_viewport((int)tile_w, (int)tile_h, density);
	LOGW("camui: layout %ux%u px (surface %ux%u), %.3f px/dp", tile_w, tile_h, surface_w, surface_h, density);
}

void
CamuiOverlay::touch(camui::TouchEvent e)
{
	if (surface_w_ == 0 || surface_h_ == 0) {
		return;
	}
	e.x *= (float)tile_w_ / (float)surface_w_;
	e.y *= (float)tile_h_ / (float)surface_h_;
	ui_.touch(e);
}

std::vector<camui::Intent>
CamuiOverlay::update(const camui::State &state, double t)
{
	if (tile_w_ == 0) {
		return {};
	}
	if (!settled_) {
		ui_.settle(); // the first frame shows the end state, no entrance animation
		settled_ = true;
	}
	dl_ = &ui_.update(state, t);
	return ui_.take_intents();
}

void
CamuiOverlay::picture_to_canvas(float nx, float ny, float *cx, float *cy) const
{
	const camui::Rect r = ui_.picture_rect();
	const float w = tile_w_ ? (float)tile_w_ : 1.0f, h = tile_h_ ? (float)tile_h_ : 1.0f;
	*cx = (r.x + nx * r.w) / w;
	*cy = (r.y + ny * r.h) / h;
}

void
CamuiOverlay::prepare(VkCommandBuffer cmd, uint32_t slot)
{
	if (slot < 8) {
		prepared_[slot] = false;
	}
	if (!ready_ || dl_ == nullptr || slot >= 8) {
		return;
	}
	prepared_[slot] = vk_.prepare(cmd, slot, *dl_, ui_);
	if (!prepared_[slot] && !warned_) {
		warned_ = true;
		LOGW("camui: prepare failed (frame slot %u)", slot);
	}
}

void
CamuiOverlay::draw_eye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, const VkRect2D &eye_rect)
{
	(void)eye;
	if (ready_ && slot < 8 && prepared_[slot]) {
		vk_.draw(cmd, slot, eye_rect); // the same draw data in each eye: zero disparity
	}
}

} // namespace dxrcam
