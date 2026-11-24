// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Taking a still: a full-resolution pair from the runtime (spec v8
 *         still request), rectified on the GPU with the viewfinder's
 *         rectification (vertical refinement included, capture_geometry.h),
 *         read back, two JPEGs, one .jpg written by libs/dxrmedia (MPF second
 *         view, EXIF, XMP dxr:), in app-private storage, then handed to the
 *         host to publish. No still request (a v7 runtime), a refused or
 *         failed one, or none within 2.5 s: the stream frame that was on
 *         screen at the shutter is stored instead, and dxr:PixelSource says
 *         "stream".
 *
 * Threads. shoot / record / slot_done: the render thread (the GPU work goes
 * into the frame's own command buffer: the queue is shared with the runtime).
 * Everything else (waiting for the runtime, the uploads' CPU copies, JPEG
 * encoding, the file) runs on this object's worker.
 */

#pragma once

#include "camera_stream.h"
#include "capture_host.h"
#include "capture_pass.h"
#include "vk_util.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace dxrcam {

class StillCapture
{
public:
	bool
	init(const VkCtx &ctx, CameraStream *camera, const CaptureHost *host, uint32_t slots);
	//! Render thread, the device idle for this object's work. Waits for the worker (bounded).
	void
	destroy();

	//! A still is being taken (the shutter ignores a second press meanwhile).
	bool
	busy() const
	{
		return busy_.load();
	}

	//! The shutter (render thread).
	void
	shoot(const ShotContext &ctx);

	//! Record this frame's share of the GPU work, if any (render thread, outside
	//! a render pass, after the viewfinder's source was prepared).
	void
	record(VkCommandBuffer cmd, uint32_t slot);

	//! The frame slot @p slot finished on the GPU (render thread, after begin_frame).
	void
	slot_done(uint32_t slot);

private:
	enum class Gpu
	{
		Idle,
		Ready,    //!< the worker prepared a job: record it
		InFlight, //!< recorded into slot gpu_slot_
		Done,     //!< finished: the worker reads it back
		Free,     //!< the worker is done with the read-back: free the GPU objects
	};

	void
	run();
	void
	take(const ShotContext &ctx);
	bool
	prepare_gpu(const CpuStereoFrame &f, const Rectification &rect, bool turn180, std::string *why);
	void
	free_gpu_locked();

	VkCtx ctx_;
	CameraStream *camera_ = nullptr;
	const CaptureHost *host_ = nullptr;
	CapturePass pass_;
	bool pass_ok_ = false;
	uint32_t max_dim_ = 0;

	std::thread thread_;
	std::atomic<bool> quit_{false};
	std::atomic<bool> busy_{false};
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	bool have_shot_ = false;
	ShotContext shot_;

	// GPU job (mutex_).
	Gpu gpu_ = Gpu::Idle;
	uint32_t gpu_slot_ = 0;
	VkBufferMem staging_;
	VkBufferMem readback_;
	VkImageMem y_, uv_;
	VkImage target_ = VK_NULL_HANDLE;
	VkDeviceMemory target_mem_ = VK_NULL_HANDLE;
	VkImageView target_view_ = VK_NULL_HANDLE;
	CapturePass::Draw draw_;
	size_t uv_off_ = 0;
	uint32_t y_row_ = 0, uv_row_ = 0; //!< staging row lengths, texels
	int64_t gpu_t0_ = 0, gpu_ms_ = 0;
};

} // namespace dxrcam
