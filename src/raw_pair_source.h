// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  StereoPairSource over RAW frames (spec v8): the newest CPU frame from
 *         CameraStream is uploaded (Y + CbCr textures, the whole side-by-side
 *         pair) and rectified on the GPU in ONE pass into an RGBA intermediate
 *         pair at stream resolution (shaders/rectify.frag, the frame's own
 *         Rectification). Everything downstream (preview, later the encoder)
 *         samples the intermediate pair, exactly like the runtime's rectified
 *         stream before.
 *
 * Per new frame, recorded into the frame's command buffer before the picture
 * pass: staging copy (CPU) -> buffer-to-image copies. The pair goes out as
 * PixelKind::Nv12Raw with its rectification map: the preview rectifies as it
 * samples (one resample from lens pixels to screen, no 8-bit intermediate).
 * The intermediate RGBA pass runs only for a pixel consumer (the debug dump
 * today; the encoder stage should rectify straight into its own input with
 * shaders/rectify_map.glsl).
 *
 * The convergence measurement's luma does NOT come back from the GPU: reading
 * device-written memory on the tablet ran at ~50 MB/s (a 1.5 MB read-back cost
 * 29 ms of the render thread per camera frame and held the viewfinder at
 * 9 fps). It is computed on the convergence worker from the RAW Y plane through
 * a LUT of the same Rectification (stereo_rectify.h LumaRemap, 640 per eye).
 *
 * Costs are measured: the CPU staging copy per frame, GPU timestamps around
 * the upload (and the intermediate pass on a dump frame), the worker's luma
 * remap (INFO every 2 s; one WARN summary after 300 frames). The preview's
 * own rectifying sample shows in the frame loop's timings.
 */

#pragma once

#include "camera_stream.h"
#include "gpu_pair_source.h"
#include "stereo_source.h"
#include "vk_util.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dxrcam {

class RawPairSource : public StereoPairSource
{
public:
	bool
	init(const VkCtx &ctx, CameraStream *camera, uint32_t slots);
	void
	destroy();

	bool
	prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out) override;

	//! The newest RAW frame's rectified luma (640 per eye), computed on the
	//! calling thread (the convergence worker) and cached per frame.
	LumaPair
	latest_luma() override;
	//! The last computed luma, never computing (any thread: the debug dump).
	LumaPair
	cached_luma() override;

	//! Write the next rectified pair (RGBA PNG, 2W x H) and its RAW luma to
	//! @p dir: rectified_pair.png, raw_pair_luma.png (encoded off the render thread).
	void
	request_dump(const std::string &dir);

private:
	static constexpr uint32_t kMaxSlots = 4;
	static constexpr uint32_t kLumaEyeW = 640; //!< convergence luma width per eye

	bool
	create_pipeline();
	bool
	ensure_images(uint32_t w, uint32_t h);
	void
	harvest(uint32_t slot);
	LumaPair
	cached_locked() const;

	VkCtx ctx_;
	CameraStream *camera_ = nullptr;
	uint32_t slots_ = 0;
	VkBufferMem staging_[kMaxSlots];
	VkBufferMem ubo_[kMaxSlots];
	VkImageMem y_, uv_;
	VkImageMem out_; //!< RGBA8, 2W x H, the rectified pair
	VkFramebuffer fb_ = VK_NULL_HANDLE;
	VkRenderPass pass_ = VK_NULL_HANDLE;
	VkSampler sampler_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
	VkPipelineLayout pl_ = VK_NULL_HANDLE;
	VkPipeline pipe_ = VK_NULL_HANDLE;
	VkDescriptorPool pool_ = VK_NULL_HANDLE;
	VkDescriptorSet sets_[kMaxSlots] = {};
	VkQueryPool queries_ = VK_NULL_HANDLE;
	float ts_period_ns_ = 0; //!< 0 = no timestamps on this queue
	bool timed_[kMaxSlots] = {};

	uint64_t uploaded_index_ = 0;
	uint64_t uploaded_gen_ = 0; //!< the stream of uploaded_index_ (indices restart with every stream)
	bool have_ = false;
	RectifiedStereoPair pair_;

	// Convergence luma. remap_ / remap_rect_: the worker's own (latest_luma);
	// luma_mutex_ guards only the published result (held for a pointer swap).
	std::mutex luma_mutex_;
	std::shared_ptr<const Rectification> remap_rect_; //!< what remap_ was built from
	LumaRemap remap_;
	std::shared_ptr<const std::vector<uint8_t>> luma_;
	uint64_t luma_index_ = 0, luma_generation_ = 0;
	uint32_t luma_w_ = 0, luma_h_ = 0;
	std::atomic<uint64_t> remap_ns_sum_{0}, remap_n_{0};

	// Costs (render thread).
	double cpu_copy_ms_ = 0, gpu_upload_ms_ = 0;
	uint32_t cost_n_ = 0, gpu_n_ = 0;
	uint64_t rectified_ = 0;
	int64_t cost_t0_ = 0;
	bool summary_logged_ = false;
	uint32_t logged_w_ = 0, logged_h_ = 0;

	// Debug dump (request_dump).
	std::mutex dump_mutex_;
	std::string dump_request_; //!< dump_mutex_
	VkBufferMem dump_buf_;
	int dump_slot_ = -1;
	uint32_t dump_w_ = 0, dump_h_ = 0;
	std::string dump_dir_;
	std::shared_ptr<const CpuStereoFrame> dump_raw_;
	std::atomic<int> dump_workers_{0};
};

//! Picks the source for the newest frame: hardware-buffer frames (spec v9)
//! through GpuPairSource, other RAW frames (they carry a Rectification)
//! through RawPairSource, rectified ones through Nv12PairSource. Downstream
//! sees one StereoPairSource.
class AutoPairSource : public StereoPairSource
{
public:
	void
	init(CameraStream *camera, StereoPairSource *rectified, StereoPairSource *raw, GpuPairSource *gpu = nullptr)
	{
		camera_ = camera;
		rectified_ = rectified;
		raw_ = raw;
		gpu_ = gpu;
	}
	bool
	prepare(VkCommandBuffer cmd, uint32_t slot, RectifiedStereoPair *out) override
	{
		auto f = camera_->latest();
		if (!f) {
			f = camera_->held(); // a camera switch in progress: the source that showed it keeps it
		}
		const bool gpu = f && f->gpu && gpu_ != nullptr;
		if (!gpu && gpu_ != nullptr) {
			gpu_->drop(cmd); // a GPU frame shown before goes back
		}
		using_raw_ = f && f->rect != nullptr;
		using_gpu_ = gpu;
		return pick(f.get())->prepare(cmd, slot, out);
	}
	LumaPair
	latest_luma() override
	{
		auto f = camera_->latest();
		return pick(f.get())->latest_luma();
	}
	LumaPair
	cached_luma() override
	{
		return (using_gpu_.load() ? gpu_ : using_raw_.load() ? raw_ : rectified_)->cached_luma();
	}
	bool
	using_raw() const
	{
		return using_raw_;
	}
	bool
	using_gpu() const
	{
		return using_gpu_;
	}

private:
	StereoPairSource *
	pick(const CpuStereoFrame *f) const
	{
		if (f != nullptr && f->gpu) {
			return gpu_ != nullptr ? (StereoPairSource *)gpu_ : (StereoPairSource *)&none_;
		}
		return f != nullptr && f->rect != nullptr ? raw_ : rectified_;
	}
	//! A GPU frame without a GPU source (cannot happen: the stream asks only when one exists).
	struct None : StereoPairSource
	{
		bool
		prepare(VkCommandBuffer, uint32_t, RectifiedStereoPair *) override
		{
			return false;
		}
		LumaPair
		latest_luma() override
		{
			return LumaPair();
		}
	};
	CameraStream *camera_ = nullptr;
	StereoPairSource *rectified_ = nullptr, *raw_ = nullptr;
	GpuPairSource *gpu_ = nullptr;
	mutable None none_;
	std::atomic<bool> using_raw_{false}, using_gpu_{false};
};

} // namespace dxrcam
