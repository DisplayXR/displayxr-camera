// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The hook the renderer calls to draw controls over the stereo picture:
 *         "draw UI into this eye region", once per eye, same draw data, so the
 *         UI sits at the screen plane (zero disparity).
 *
 * Per frame, PreviewRenderer calls
 *   prepare(cmd, slot)               before any render pass (uploads)
 *   [picture pass: both eyes]
 *   draw_eye(cmd, slot, 0, left)     inside the overlay pass
 *   draw_eye(cmd, slot, 1, right)
 *
 * The overlay pass draws through a UNORM view of the swapchain image when the
 * swapchain is an _SRGB format created MUTABLE_FORMAT (blending in the
 * encoded space, as the UI's mock-ups were blended; camui README "Blending
 * happens in the target's encoding"). Otherwise it is the picture pass itself.
 * OverlayTarget says which; build pipelines against `render_pass`.
 *
 * camui::VkRenderer fits this one to one:
 *   init:     cfg.render_pass = target.render_pass, cfg.subpass = target.subpass,
 *             cfg.frames_in_flight = target.frames_in_flight
 *   prepare:  ui_vk.prepare(cmd, slot, ui.update(state, t), ui)
 *   draw_eye: ui_vk.draw(cmd, slot, eye_rect)
 */

#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace dxrcam {

struct OverlayTarget
{
	VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
	bool swapchain_srgb = false;    //!< the swapchain format encodes on store (_SRGB)
	bool unorm_view = false;        //!< the overlay pass writes through a UNORM view (no encode on store)
	VkFormat pass_format = VK_FORMAT_UNDEFINED; //!< the overlay pass's attachment format
	VkRenderPass render_pass = VK_NULL_HANDLE;
	uint32_t subpass = 0;
	uint32_t frames_in_flight = 0;
	//! What a shader writing display-referred colour must do: decode to linear
	//! first (true for an _SRGB attachment) or write as is.
	bool
	pass_encodes_srgb() const
	{
		return swapchain_srgb && !unorm_view;
	}
};

class EyeOverlay
{
public:
	virtual ~EyeOverlay() = default;

	//! Outside any render pass: uploads for this frame slot.
	virtual void
	prepare(VkCommandBuffer cmd, uint32_t slot) = 0;

	//! Inside the overlay pass: draw into @p eye_rect (pixels of the swapchain image).
	virtual void
	draw_eye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, const VkRect2D &eye_rect) = 0;
};

} // namespace dxrcam
