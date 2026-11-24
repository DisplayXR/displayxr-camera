// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Taking a still: a full-resolution pair from the runtime (spec v8
 *         still request), rectified with the viewfinder's rectification
 *         (vertical refinement included, capture_geometry.h), two JPEGs, one
 *         .jpg written by libs/dxrmedia (MPF second view, EXIF, XMP dxr:), in
 *         app-private storage, then handed to the host to publish.
 *
 * A shutter that was pressed gives a correct file or a reported failure,
 * never a file from an unwritten buffer (review #1):
 *  - pixels: the full-resolution still; when there is none (a v7 runtime, a
 *    refused or failed request, none within 2.5 s, another stream) or it
 *    cannot be rectified, the stream frame that was on screen at the shutter
 *    (dxr:PixelSource="stream", the reason logged) (still_logic.h);
 *  - rectification: on the GPU, recorded into a frame's command buffer (the
 *    queue is the runtime's too: only the render thread submits), its
 *    completion seen through a VkEvent, so it does not depend on later frames;
 *    a frame that was not submitted records it again (GpuJobGate). When no
 *    frame takes it within 1.5 s (the app left the foreground, the tear-down)
 *    or the GPU objects cannot be had, the same map runs on the CPU
 *    (thumbnail.h rectify_to_rgba): slower, same pixels.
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

	//! The shutter (render thread). False when a still is already being taken.
	bool
	shoot(const ShotContext &ctx);

	//! Record this frame's share of the GPU work, if any (render thread, outside
	//! a render pass, after the viewfinder's source was prepared).
	void
	record(VkCommandBuffer cmd, uint32_t slot);
	//! The frame recorded above was submitted (or not: it is recorded again later).
	void
	submitted(bool ok);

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
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	bool have_shot_ = false;
	ShotContext shot_;

	// GPU job (mutex_ for the gate and draw_; the objects are the worker's).
	GpuJobGate gate_;
	bool recorded_now_ = false; //!< render thread: record() recorded it into this frame
	VkEvent done_event_ = VK_NULL_HANDLE;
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
