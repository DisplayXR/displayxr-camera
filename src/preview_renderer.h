// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The 3D viewfinder renderer: both eyes of a RectifiedStereoPair into
 *         their tiles of the OpenXR swapchain image (view_math.h decides what
 *         each eye samples), the debug HUD at the screen plane, and an optional
 *         read-back of the composed tiles for a debug dump.
 *
 * Frames in flight: a small ring of command buffers + fences; one submit per
 * frame, never a wait on the frame just submitted (runtime INV-4.10).
 */

#pragma once

#include "stereo_source.h"
#include "view_math.h"
#include "vk_util.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace dxrcam {

struct TileLayout
{
	uint32_t view_count = 2; //!< 1 = 2D mode: only the left eye, in tile 0
	uint32_t tile_w = 0, tile_h = 0;
	uint32_t cols = 2, rows = 1;
};

struct HudPlacement
{
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0; //!< canvas UV (0..1, y down); x1 <= x0 = hidden
};

class PreviewRenderer
{
public:
	bool
	init(const VkCtx &ctx, VkFormat target_format, uint32_t frames_in_flight);
	void
	destroy();

	uint32_t
	frames_in_flight() const
	{
		return frames_;
	}

	//! Begin a frame: waits for this ring slot's previous use; returns its index.
	uint32_t
	begin_frame(VkCommandBuffer *out_cmd);

	/*!
	 * Record the eyes + HUD into @p image (a swapchain image in
	 * COLOR_ATTACHMENT_OPTIMAL) and submit. @p pair may be null (black). With
	 * @p dump_path set, the composed tiles are read back and written as a PNG
	 * after the GPU finished (blocking: a debug path).
	 */
	bool
	render_and_submit(VkCommandBuffer cmd,
	                  uint32_t slot,
	                  VkImage image,
	                  uint32_t image_w,
	                  uint32_t image_h,
	                  const TileLayout &tiles,
	                  const RectifiedStereoPair *pair,
	                  const ViewMapping &mapping,
	                  const HudPlacement &hud,
	                  const char *dump_path);

	//! Any thread: the HUD's new pixels (RGBA8, straight alpha).
	void
	set_hud_pixels(const uint8_t *rgba, uint32_t w, uint32_t h);

	void
	wait_idle();

	//! Render thread: the size of the HUD pixels last uploaded (0 = none yet).
	void
	hud_size(uint32_t *w, uint32_t *h) const
	{
		*w = hud_w_;
		*h = hud_h_;
	}

private:
	struct Target
	{
		VkImageView view = VK_NULL_HANDLE;
		VkFramebuffer fb = VK_NULL_HANDLE;
		uint32_t w = 0, h = 0;
	};
	const Target *
	target_for(VkImage image, uint32_t w, uint32_t h);
	bool
	create_pipelines();
	bool
	write_dump(const char *path, uint32_t w, uint32_t h);

	VkCtx ctx_;
	VkFormat format_ = VK_FORMAT_UNDEFINED;
	bool srgb_ = false;
	uint32_t frames_ = 0;
	uint32_t next_ = 0;
	static constexpr uint32_t kMaxFrames = 4;

	VkCommandPool pool_ = VK_NULL_HANDLE;
	VkCommandBuffer cmds_[kMaxFrames] = {};
	VkFence fences_[kMaxFrames] = {};

	VkRenderPass render_pass_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout eye_layout_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout hud_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout eye_pl_ = VK_NULL_HANDLE;
	VkPipelineLayout hud_pl_ = VK_NULL_HANDLE;
	VkPipeline eye_pipe_ = VK_NULL_HANDLE;
	VkPipeline hud_pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
	VkDescriptorSet eye_sets_[kMaxFrames][2] = {};
	VkDescriptorSet hud_sets_[kMaxFrames] = {};

	// HUD texture (fixed capacity; the used part grows with the text).
	static constexpr uint32_t kHudW = 1024, kHudH = 512;
	VkImageMem hud_img_;
	VkBufferMem hud_staging_[kMaxFrames];
	std::mutex hud_mutex_;
	std::vector<uint8_t> hud_pending_;
	uint32_t hud_pending_w_ = 0, hud_pending_h_ = 0;
	bool hud_dirty_ = false;
	uint32_t hud_w_ = 0, hud_h_ = 0;

	VkBufferMem dump_buf_;
	std::unordered_map<VkImage, Target> targets_;
};

} // namespace dxrcam
