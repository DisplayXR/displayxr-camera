// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera UI (camui, src/ui) behind the renderer's overlay hook:
 *         one layout, one DrawList per frame, drawn into both eye tiles at the
 *         same place (zero disparity, on the glass). Render thread only.
 *
 * The UI is laid out at the TILE's pixel size (one glyph texel per drawn
 * pixel, src/ui/README.md "Both eyes, zero disparity"); touches arrive in
 * surface pixels and are scaled by tile / surface.
 */

#pragma once

#include "overlay.h"
#include "vk_util.h"

#include "camui/camui.h"
#include "camui/vk_renderer.h"

#include <mutex>
#include <vector>

namespace dxrcam {

class CamuiOverlay : public EyeOverlay
{
public:
	bool
	init(const VkCtx &ctx, const OverlayTarget &target);
	void
	destroy(); //!< the device must be idle

	//! Layout size: the eye tile (px) and the surface it stands for (px).
	void
	set_layout(uint32_t tile_w, uint32_t tile_h, uint32_t surface_w, uint32_t surface_h);

	//! A touch in surface pixels (the activity's coordinates).
	void
	touch(camui::TouchEvent e);

	//! Drop any gesture in progress (pause, focus loss).
	void
	reset_input()
	{
		ui_.reset_input();
	}

	//! One frame: lay out and paint @p state at @p t (seconds, monotonic, the
	//! touches' clock). Returns the intents the user produced since last time.
	std::vector<camui::Intent>
	update(const camui::State &state, double t);

	//! A picture tap's x, y (normalised to the UI's picture rect) -> canvas 0..1.
	void
	picture_to_canvas(float nx, float ny, float *cx, float *cy) const;

	void
	prepare(VkCommandBuffer cmd, uint32_t slot) override;
	void
	draw_eye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, const VkRect2D &eye_rect) override;

	bool
	ready() const
	{
		return ready_;
	}

	//! The last capture's thumbnail (RGBA8, sRGB-encoded; any thread). Uploaded
	//! and bound to camui's kSlotThumbnail at the next prepare().
	void
	set_thumbnail(std::vector<uint8_t> rgba, uint32_t w, uint32_t h);
	//! No last capture any more (Review deleted the only one): the empty frame.
	void
	clear_thumbnail();
	//! A thumbnail is bound; its width / height.
	bool
	thumbnail(float *aspect) const;

private:
	camui::Ui ui_;
	camui::VkRenderer vk_;
	const camui::DrawList *dl_ = nullptr;
	bool ready_ = false;
	bool prepared_[8] = {};
	uint32_t tile_w_ = 0, tile_h_ = 0, surface_w_ = 0, surface_h_ = 0;
	bool settled_ = false;
	bool warned_ = false;
	uint32_t frames_in_flight_ = 2;
	VkCtx ctx_;
	// Thumbnail: pending (any thread), bound, and replaced ones kept alive until
	// every frame slot was prepared again (camui's contract).
	mutable std::mutex thumb_mutex_;
	std::vector<uint8_t> thumb_px_;
	std::vector<uint8_t> thumb_last_; //!< kept: a rebuilt pipeline shows it again
	uint32_t last_w_ = 0, last_h_ = 0;
	uint32_t thumb_w_ = 0, thumb_h_ = 0;
	bool thumb_pending_ = false;
	bool thumb_bound_ = false;
	float thumb_aspect_ = 1.0f;
	VkImageMem thumb_;
	VkBufferMem thumb_staging_;
	struct Retired
	{
		VkImageMem img;
		VkBufferMem buf;
		uint32_t frames_left;
	};
	std::vector<Retired> retired_;
};

} // namespace dxrcam
