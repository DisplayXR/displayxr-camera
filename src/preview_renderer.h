// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The 3D viewfinder renderer: both eyes of a RectifiedStereoPair into
 *         their tiles of the OpenXR swapchain image (view_math.h decides what
 *         each eye samples), then the overlay hook (overlay.h) once per eye at
 *         the screen plane, and an optional read-back of the composed tiles
 *         (encoded to PNG on a worker thread, never on the render thread).
 *
 * Frames in flight: a small ring of command buffers + fences; one submit per
 * frame, never a wait on the frame just submitted (runtime INV-4.10).
 */

#pragma once

#include "overlay.h"
#include "stereo_source.h"
#include "view_math.h"
#include "deferred_release.h"
#include "vk_util.h"

#include <atomic>
#include <cstdint>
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

class PreviewRenderer
{
public:
	/*!
	 * @param mutable_format the swapchain was created with
	 *        XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT: an _SRGB swapchain then gets
	 *        a UNORM view for the overlay pass.
	 */
	bool
	init(const VkCtx &ctx, VkFormat target_format, bool mutable_format, uint32_t frames_in_flight);
	void
	destroy();

	//! What an overlay builds its pipelines against.
	const OverlayTarget &
	overlay_target() const
	{
		return overlay_target_;
	}

	//! The overlays drawn after the picture, in order (the UI, then any debug
	//! readout). Not owned.
	void
	set_overlays(std::vector<EyeOverlay *> o)
	{
		overlays_ = std::move(o);
	}

	//! Begin a frame: waits for this ring slot's previous use; returns its index.
	uint32_t
	begin_frame(VkCommandBuffer *out_cmd);

	/*!
	 * Record the eyes + the overlay into @p image (a swapchain image in
	 * COLOR_ATTACHMENT_OPTIMAL) and submit. @p pair may be null (black). With
	 * @p dump_path set, the composed tiles are read back; after the GPU is done
	 * a worker thread writes the PNG.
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
	                  const char *dump_path);

	void
	wait_idle();

	//! How bright the stereo picture is drawn from now on, 1 = as it is .. 0 =
	//! black (the overlays are not touched). The host animates it around a
	//! camera switch (main.cpp picture_gain_step).
	void
	set_picture_gain(float gain)
	{
		picture_gain_ = gain;
	}

	/*!
	 * For the NEXT render_and_submit only: also wait on @p wait (at @p stage) and
	 * signal @p signal (VK_NULL_HANDLE = none). The capture stage records into the
	 * frame's command buffer an image of the video encoder's surface: the one
	 * submission waits for that image's acquire and signals its present.
	 */
	void
	add_submit_sync(VkSemaphore wait, VkPipelineStageFlags stage, VkSemaphore signal)
	{
		add_wait(wait, stage);
		add_signal(signal);
	}
	//! For the NEXT render_and_submit only: one more wait (e.g. a camera frame's
	//! acquire fence imported as a semaphore) / one more signal (its release fence).
	void
	add_wait(VkSemaphore wait, VkPipelineStageFlags stage)
	{
		if (wait != VK_NULL_HANDLE) {
			waits_.push_back(wait);
			wait_stages_.push_back(stage);
		}
	}
	void
	add_signal(VkSemaphore signal)
	{
		if (signal != VK_NULL_HANDLE) {
			signals_.push_back(signal);
		}
	}

private:
	struct Target
	{
		VkImageView view = VK_NULL_HANDLE;
		VkFramebuffer fb = VK_NULL_HANDLE;
		VkImageView unorm_view = VK_NULL_HANDLE;
		VkFramebuffer unorm_fb = VK_NULL_HANDLE;
		uint32_t w = 0, h = 0;
	};
	const Target *
	target_for(VkImage image, uint32_t w, uint32_t h);
	bool
	create_pipelines();
	VkRenderPass
	make_pass(VkFormat format, bool clear);
	void
	collect_dump();

	VkCtx ctx_;
	VkFormat format_ = VK_FORMAT_UNDEFINED;
	VkFormat unorm_format_ = VK_FORMAT_UNDEFINED;
	bool srgb_ = false;
	uint32_t frames_ = 0;
	uint32_t next_ = 0;
	static constexpr uint32_t kMaxFrames = 4;

	VkCommandPool pool_ = VK_NULL_HANDLE;
	VkCommandBuffer cmds_[kMaxFrames] = {};
	VkFence fences_[kMaxFrames] = {};
	// Profile (the 2 s log line): GPU time of this renderer's command buffers
	// (a timestamp pair per slot) and the CPU cost of its parts.
	VkQueryPool queries_ = VK_NULL_HANDLE;
	float ts_period_ns_ = 0;
	bool ts_written_[kMaxFrames] = {};
	int64_t prof_gpu_ns_ = 0, prof_overlay_ns_ = 0, prof_queue_ns_ = 0;
	uint32_t prof_gpu_n_ = 0;

public:
	//! An External pair could not be drawn (no pipeline for its conversion): the
	//! caller goes back to the CPU path. Reading clears it.
	bool
	take_external_failure()
	{
		const bool f = ext_failed_;
		ext_failed_ = false;
		return f;
	}
	//! Per frame means since the last call, ms: GPU, overlay prepare (CPU), vkQueueSubmit (CPU).
	void
	take_profile(float *gpu_ms, float *overlay_ms, float *queue_ms, uint32_t frames);

private:

	VkRenderPass render_pass_ = VK_NULL_HANDLE;  //!< picture: clear + both eyes
	VkRenderPass overlay_pass_ = VK_NULL_HANDLE; //!< UNORM, load (only with a UNORM view)
	OverlayTarget overlay_target_;
	std::vector<EyeOverlay *> overlays_;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout eye_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout eye_pl_ = VK_NULL_HANDLE;
	VkPipeline eye_pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
	VkDescriptorSet eye_sets_[kMaxFrames][2] = {};
	// PixelKind::External (an imported hardware buffer): the same shader through
	// a layout whose image bindings carry the Y'CbCr sampler, immutable.
	uint64_t ext_gen_ = 0;
	bool ext_failed_ = false;
	DeferredRelease later_; //!< objects the frames in flight may still use
	VkDescriptorSetLayout ext_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout ext_pl_ = VK_NULL_HANDLE;
	VkPipeline ext_pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool ext_pool_ = VK_NULL_HANDLE;
	VkDescriptorSet ext_sets_[kMaxFrames][2] = {};
	VkPipeline
	build_eye_pipeline(VkPipelineLayout layout);
	bool
	ensure_external(VkSampler ycbcr, uint64_t gen);
	void
	destroy_external();
	VkBufferMem rect_ubo_[kMaxFrames]; //!< per slot: the RAW pair's rectification map

	// Debug dump: read back in the frame, collected when its fence signals.
	VkBufferMem dump_buf_;
	int dump_slot_ = -1;
	uint32_t dump_w_ = 0, dump_h_ = 0;
	std::string dump_path_;
	std::atomic<int> dump_workers_{0};
	std::unordered_map<VkImage, Target> targets_;
	std::vector<VkSemaphore> waits_, signals_;
	std::vector<VkPipelineStageFlags> wait_stages_;
	float picture_gain_ = 1.0f;
};

} // namespace dxrcam
