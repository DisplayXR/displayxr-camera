// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The GPU pass that draws what the capture stage stores: both eyes of
 *         the rectified, unconverged pair side by side into a colour target
 *         (an RGBA image read back for a still's JPEGs, or an image of the
 *         video encoder's input surface), shaders/capture.frag. The sources
 *         are the NV12 side-by-side planes the viewfinder already uploads
 *         (or a still's own) plus the rectification of exactly those pixels.
 *
 * Recorded into the caller's command buffer (outside a render pass), on the
 * render thread: the app's queue is shared with the runtime and is only
 * touched from there (OpenXR external synchronisation).
 */

#pragma once

#include "capture_geometry.h"
#include "stereo_rectify.h"
#include "vk_util.h"

#include <mutex>
#include <unordered_map>

namespace dxrcam {

class CapturePass
{
public:
	/*!
	 * @param target_format  the colour target's format
	 * @param final_layout   the target's layout after the pass
	 *                       (PRESENT_SRC_KHR for the encoder, TRANSFER_SRC for a read-back)
	 * @param slots          frames in flight (one uniform buffer + set each)
	 */
	bool
	init(const VkCtx &ctx, VkFormat target_format, VkImageLayout final_layout, uint32_t slots);
	void
	destroy(); //!< the device must be idle for everything it recorded

	struct Draw
	{
		VkImageView y = VK_NULL_HANDLE;  //!< R8, 2W x H: the side-by-side luma
		VkImageView uv = VK_NULL_HANDLE; //!< R8G8, W x H/2: the side-by-side CbCr
		RectifyUniforms rect = {};       //!< the rectification of those pixels (rectify_uniforms)
		VkImage target_image = VK_NULL_HANDLE;
		VkImageView target = VK_NULL_HANDLE;
		uint32_t target_w = 0, target_h = 0;
		uint32_t eye_w = 0, eye_h = 0;   //!< stored eye size (eye e at x = e * eye_w)
		EyeMap map[2];                   //!< per stored eye (stored_eye_map)
	};

	//! Record the pass into @p cmd (slot @p slot's uniform buffer is rewritten:
	//! the caller guarantees that slot's previous submission finished).
	bool
	record(VkCommandBuffer cmd, uint32_t slot, const Draw &d);

	//! The view is about to be destroyed: drop its framebuffer (any thread).
	void
	forget(VkImageView view);

private:
	static constexpr uint32_t kMaxSlots = 4;
	VkCtx ctx_;
	uint32_t slots_ = 0;
	VkRenderPass pass_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout pl_ = VK_NULL_HANDLE;
	VkPipeline pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool pool_ = VK_NULL_HANDLE;
	VkDescriptorSet sets_[kMaxSlots] = {};
	VkBufferMem ubo_[kMaxSlots];
	struct Fb
	{
		VkFramebuffer fb = VK_NULL_HANDLE;
		uint32_t w = 0, h = 0;
	};
	std::mutex fb_mutex_; //!< record (render thread) vs forget (a still's worker)
	std::unordered_map<VkImageView, Fb> fbs_;
};

} // namespace dxrcam
