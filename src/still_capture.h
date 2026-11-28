// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Taking a still: a full-resolution pair from the runtime (spec v8
 *         still request), rectified with the viewfinder's rectification
 *         (vertical refinement included, capture_geometry.h), two JPEGs, one
 *         .jpg written by dxrmedia (DisplayXR/displayxr-media) (MPF second view, EXIF, XMP dxr:), in
 *         app-private storage, then handed to the host to publish.
 *
 * A shutter that was pressed gives a correct file or a reported failure,
 * never a file from an unwritten buffer (review #1):
 *  - pixels: the full-resolution still; when there is none (a v7 runtime, a
 *    refused or failed request, a stream that closed: the app left the
 *    foreground or the camera was switched, the tear-down, a runtime silent
 *    for 20 s, another stream; still_logic.h still_wait_verdict) or it
 *    cannot be rectified, the stream frame that was on screen at the shutter
 *    (dxr:PixelSource="stream", the reason logged) (still_logic.h);
 *  - rectification: on the GPU, in this object's OWN command buffer with its
 *    OWN fence, submitted by the render thread just before its frame (the
 *    queue is the runtime's too: only the render thread submits). A recording
 *    that fails submits nothing, so nothing is pending on the memory it frees
 *    (review 2 #2); the worker waits on the fence, which nothing else resets,
 *    before reading back and before freeing (spec-clean, review 2 #5), and it
 *    does not depend on later frames. When no frame takes the job within 1.5 s
 *    (the app left the foreground, the tear-down) or the GPU objects cannot be
 *    had, the same map runs on the CPU (thumbnail.h rectify_to_rgba).
 *
 * Threads. shoot / record / submitted: the render thread. Everything else
 * (the runtime wait, the copies, the CPU fallback, JPEG, the file) runs on
 * this object's worker. destroy() lets a still in progress finish (CPU path).
 */

#pragma once

#include "camera_stream.h"
#include "capture_host.h"
#include "capture_pass.h"
#include "still_logic.h"
#include "vk_util.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dxrcam {

class StillCapture
{
public:
	bool
	init(const VkCtx &ctx, CameraStream *camera, const CaptureHost *host, uint32_t slots);
	//! Render thread, after the device went idle. Waits for a still in progress.
	void
	destroy();

	bool
	busy() const
	{
		return busy_.load();
	}

	//! Show "Saving full resolution…" (any thread): the runtime's still is being
	//! waited for, for longer than still_logic.h kStillNoticeAfterNs.
	bool
	saving_full_resolution(int64_t now_ns) const
	{
		const int64_t t0 = wait_t0_ns_.load();
		return still_wait_notice(t0 != 0, now_ns - t0);
	}

	//! The shutter (render thread). False when a still is already being taken.
	bool
	shoot(const ShotContext &ctx);

	//! Render thread, once per frame, where it may use the queue (inside the
	//! frame, before its own submission): submit the still's GPU work, if any.
	void
	submit();

private:
	struct Rendered
	{
		const uint8_t *px = nullptr; //!< RGBA, both eyes side by side
		uint32_t stride = 0;
		bool gpu = false;
		std::vector<uint8_t> cpu;    //!< the CPU path's pixels
	};

	void
	run();
	void
	take(const ShotContext &ctx);
	bool
	render(const CpuStereoFrame &f, const Rectification &rect, bool turn180, Rendered *out, std::string *why);
	bool
	prepare_gpu(const CpuStereoFrame &f, const Rectification &rect, bool turn180, std::string *why);
	void
	free_gpu();

	VkCtx ctx_;
	CameraStream *camera_ = nullptr;
	const CaptureHost *host_ = nullptr;
	CapturePass pass_;
	bool pass_ok_ = false;
	uint32_t max_dim_ = 0;

	std::thread thread_;
	std::atomic<bool> quit_{false};
	std::atomic<bool> busy_{false};
	std::atomic<int64_t> wait_t0_ns_{0}; //!< CLOCK_MONOTONIC of the still request while waiting for it, else 0
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	bool have_shot_ = false;
	ShotContext shot_;

	// GPU job (mutex_ for the gate and draw_; the objects are the worker's).
	GpuJobGate gate_;
	VkCommandPool pool_ = VK_NULL_HANDLE;
	VkCommandBuffer cmd_ = VK_NULL_HANDLE;
	VkFence fence_ = VK_NULL_HANDLE;       //!< signalled when the still's submission completed
	bool gpu_broken_ = false;              //!< a submission never completed: the CPU from now on
	VkBufferMem staging_;
	VkBufferMem readback_;
	VkImageMem y_, uv_;
	VkImage target_ = VK_NULL_HANDLE;
	VkDeviceMemory target_mem_ = VK_NULL_HANDLE;
	VkImageView target_view_ = VK_NULL_HANDLE;
	CapturePass::Draw draw_;
	size_t uv_off_ = 0;
	uint32_t y_row_ = 0, uv_row_ = 0; //!< staging row lengths, texels
};

} // namespace dxrcam
