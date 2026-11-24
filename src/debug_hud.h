// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The debug HUD as an EyeOverlay: a text bitmap (laid out by the
 *         activity with the platform font) drawn at the same place in both
 *         eyes. It prints the UiInputs the UI module will get; it is replaced
 *         by camui behind the same hook, and can stay as a debug layer.
 */

#pragma once

#include "overlay.h"
#include "vk_util.h"

#include <mutex>
#include <vector>

namespace dxrcam {

class DebugHud : public EyeOverlay
{
public:
	bool
	init(const VkCtx &ctx, const OverlayTarget &target);
	void
	destroy();

	//! Any thread: new pixels (RGBA8, straight alpha), at most 1024 x 512.
	void
	set_pixels(const uint8_t *rgba, uint32_t w, uint32_t h);

	//! Render thread: where, in canvas UV (0..1, y down); x1 <= x0 hides it.
	//! @p canvas_w/h = the surface in pixels (one HUD texel per surface pixel).
	void
	set_placement(float x0, float y0, float canvas_w, float canvas_h)
	{
		x0_ = x0;
		y0_ = y0;
		cw_ = canvas_w;
		ch_ = canvas_h;
	}

	void
	prepare(VkCommandBuffer cmd, uint32_t slot) override;
	void
	draw_eye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, const VkRect2D &eye_rect) override;

private:
	static constexpr uint32_t kW = 1024, kH = 512, kMaxSlots = 4;
	VkCtx ctx_;
	OverlayTarget target_;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout layout_ = VK_NULL_HANDLE;
	VkPipelineLayout pl_ = VK_NULL_HANDLE;
	VkPipeline pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool pool_ = VK_NULL_HANDLE;
	VkDescriptorSet sets_[kMaxSlots] = {};
	VkImageMem img_;
	VkBufferMem staging_[kMaxSlots];
	std::mutex mutex_;
	std::vector<uint8_t> pending_;
	uint32_t pending_w_ = 0, pending_h_ = 0;
	bool dirty_ = false;
	uint32_t w_ = 0, h_ = 0; //!< uploaded size
	float x0_ = 0.02f, y0_ = 0.03f, cw_ = 1, ch_ = 1;
};

} // namespace dxrcam
