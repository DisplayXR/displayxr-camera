// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  camui behind the overlay hook, see camui_overlay.h.
 */

#include "camui_overlay.h"

#include "log.h"
#include "screen_layout.h"

#include <cstring>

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
	frames_in_flight_ = target.frames_in_flight;
	ctx_ = ctx;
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
	if (ctx_.device != VK_NULL_HANDLE) {
		for (Retired &r : retired_) {
			vk_destroy_image(ctx_, &r.img);
			vk_destroy_buffer(ctx_, &r.buf);
		}
		retired_.clear();
		vk_destroy_image(ctx_, &thumb_);
		vk_destroy_buffer(ctx_, &thumb_staging_);
	}
	std::lock_guard<std::mutex> lk(thumb_mutex_);
	thumb_bound_ = false;
	// A rebuilt pipeline (session loss) shows the same last capture again.
	thumb_px_ = thumb_last_;
	thumb_w_ = last_w_;
	thumb_h_ = last_h_;
	thumb_pending_ = !thumb_px_.empty();
}

void
CamuiOverlay::set_thumbnail(std::vector<uint8_t> rgba, uint32_t w, uint32_t h)
{
	if (w == 0 || h == 0 || rgba.size() < (size_t)w * h * 4) {
		return;
	}
	std::lock_guard<std::mutex> lk(thumb_mutex_);
	thumb_last_ = rgba;
	last_w_ = w;
	last_h_ = h;
	thumb_px_ = std::move(rgba);
	thumb_w_ = w;
	thumb_h_ = h;
	thumb_pending_ = true;
}

void
CamuiOverlay::clear_thumbnail()
{
	// The image stays bound until a new one comes; the UI stops drawing it
	// (thumbnail() false: the rail shows its empty frame).
	std::lock_guard<std::mutex> lk(thumb_mutex_);
	thumb_last_.clear();
	thumb_px_.clear();
	last_w_ = last_h_ = 0;
	thumb_pending_ = false;
	thumb_bound_ = false;
}

bool
CamuiOverlay::thumbnail(float *aspect) const
{
	std::lock_guard<std::mutex> lk(thumb_mutex_);
	*aspect = thumb_aspect_;
	return thumb_bound_;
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
	// 1280 dp along the surface's long side (camui's reference), drawn at the
	// tile's pixels: the same physical dp in portrait and landscape.
	const float density = ui_tile_px_per_dp(tile_w, tile_h, surface_w, surface_h);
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
	// Replaced thumbnails: freed once every slot was prepared again.
	for (size_t i = 0; i < retired_.size();) {
		if (retired_[i].frames_left-- == 0) {
			vk_destroy_image(ctx_, &retired_[i].img);
			vk_destroy_buffer(ctx_, &retired_[i].buf);
			retired_.erase(retired_.begin() + (long)i);
		} else {
			i++;
		}
	}
	{
		std::lock_guard<std::mutex> lk(thumb_mutex_);
		if (thumb_pending_) {
			thumb_pending_ = false;
			if (thumb_.image != VK_NULL_HANDLE) {
				retired_.push_back({thumb_, thumb_staging_, frames_in_flight_ + 1});
				thumb_ = VkImageMem();
				thumb_staging_ = VkBufferMem();
			}
			const VkDeviceSize n = (VkDeviceSize)thumb_w_ * thumb_h_ * 4;
			if (vk_create_host_buffer(ctx_, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &thumb_staging_) &&
			    vk_create_sampled_image(ctx_, thumb_w_, thumb_h_, VK_FORMAT_R8G8B8A8_SRGB, &thumb_)) {
				std::memcpy(thumb_staging_.mapped, thumb_px_.data(), (size_t)n);
				vk_record_upload(cmd, thumb_staging_.buffer, 0, thumb_w_, &thumb_);
				// sRGB-encoded pixels through an _SRGB view: camui re-encodes as needed.
				vk_.set_image(camui::kSlotThumbnail, thumb_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
				thumb_bound_ = true;
				thumb_aspect_ = (float)thumb_w_ / (float)thumb_h_;
			} else {
				LOGW("camui: thumbnail upload failed");
				vk_destroy_image(ctx_, &thumb_);
				vk_destroy_buffer(ctx_, &thumb_staging_);
			}
			thumb_px_.clear();
		}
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
