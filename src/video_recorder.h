// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Recording a clip (docs/FORMAT.md §3): full side-by-side HEVC from an
 *         AMediaCodec input Surface that the app draws into with Vulkan
 *         (shaders/capture.frag: left then right, rectified, UNCONVERGED,
 *         upright), AAC from the microphone when RECORD_AUDIO is granted (a
 *         silent clip otherwise), the per-frame timed metadata track
 *         (application/x-displayxr-stereo, one 32-byte sample per video frame
 *         with its timestamp), AMediaMuxer MP4 in app-private storage, then
 *         dxrmedia mp4_finalize_fd once (st3d + the XMP box) and only then the
 *         hand-over to the host for MediaStore.
 *
 * Threads.
 *  - Render thread: start / stop / pause_resume, and per frame `frame()` (one
 *    encoder image per NEW camera frame, drawn into the frame's own command
 *    buffer; the frame's single submission waits on the image's acquire and
 *    signals its present, PreviewRenderer::add_submit_sync) and `present()`
 *    right after that submission. The swapchain is created and destroyed here.
 *    Never blocks: an encoder image that is not free now drops that frame.
 *  - Drain thread: the video encoder's output -> muxer (+ the metadata sample).
 *  - Audio thread: AAudio input -> AAC encoder -> muxer.
 *  - Finish thread: end of stream, muxer stop, finalisation, publish.
 *
 * Timestamps: with VK_GOOGLE_display_timing the encoder frame's time is the
 * camera frame's capture time minus the paused time (recording.h), which is
 * also how the audio is stamped: picture and sound line up. Without it Android
 * stamps a frame when it is queued (~ capture + the camera's latency); the
 * metadata is matched to it the same way; pause is then not offered.
 */

#pragma once

#include "capture_host.h"
#include "capture_pass.h"
#include "recording.h"
#include "stereo_source.h"
#include "vk_util.h"

#include "dxrmedia/video.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AMediaCodec;
struct AMediaMuxer;
struct AMediaFormat;
struct ANativeWindow;
struct AAudioStreamStruct;

namespace dxrcam {

struct VideoVulkanCaps
{
	VkInstance instance = VK_NULL_HANDLE;
	bool surface = false;        //!< VK_KHR_surface + VK_KHR_android_surface on the instance
	bool swapchain = false;      //!< VK_KHR_swapchain on the device
	bool display_timing = false; //!< VK_GOOGLE_display_timing on the device
};

class VideoRecorder
{
public:
	enum class State
	{
		Idle,
		Recording,
		Paused,
		Finishing, //!< stopped: the file is being completed (the UI is back to idle)
	};

	bool
	init(const VkCtx &ctx, const VideoVulkanCaps &caps, const CaptureHost *host, uint32_t slots);
	//! Render thread; the device idle for this object's work. Stops a recording (bounded wait).
	void
	destroy();

	bool
	available() const
	{
		return ok_;
	}
	State
	state() const
	{
		return state_.load();
	}
	bool
	can_pause() const
	{
		return caps_.display_timing;
	}
	double
	elapsed_s(int64_t now_ns) const;

	//! Render thread. @p eye_w / eye_h: the rectified pair's eye (the stream's
	//! mode); @p with_audio: RECORD_AUDIO is granted. False (logged) when it cannot start.
	bool
	start(const ShotContext &ctx, uint32_t eye_w, uint32_t eye_h, bool with_audio, std::string *why);
	void
	stop();
	void
	pause_resume(int64_t now_ns);

	/*!
	 * Render thread, every frame, after the pair was prepared into @p cmd and
	 * before the frame is submitted. Records an encoder frame when @p pair is a
	 * new camera frame of the recorded stream; then calls
	 * renderer.add_submit_sync() through @p add_sync.
	 */
	void
	frame(VkCommandBuffer cmd,
	      uint32_t slot,
	      const RectifiedStereoPair *pair,
	      const Rectification *rect,
	      const ConvergenceSnapshot &conv,
	      const CaptureResult &result,
	      VkSemaphore *wait,
	      VkSemaphore *signal);
	//! Render thread, right after the frame's submission (@p submitted: it went
	//! out with the semaphores from frame()).
	void
	present(bool submitted);
	//! Render thread: frame slot @p slot finished (begin_frame); counts frames for the tear-down.
	void
	slot_done(uint32_t slot);

private:
	bool
	create_swapchain(ANativeWindow *win, uint32_t w, uint32_t h, std::string *why);
	void
	destroy_swapchain();
	void
	drain_video();
	void
	audio_loop();
	void
	finish();
	void
	write_sample(int track, const uint8_t *data, size_t size, int64_t pts_us, uint32_t flags);
	bool
	maybe_start_muxer_locked();
	void
	reset_session();

	VkCtx ctx_;
	VideoVulkanCaps caps_;
	const CaptureHost *host_ = nullptr;
	CapturePass pass_;
	bool pass_ok_ = false;
	bool ok_ = false;
	uint32_t slots_ = 0;
	std::atomic<State> state_{State::Idle};

	// Session (render thread unless noted).
	ShotContext ctx0_;
	SbsLayout layout_;
	bool turn180_ = false;
	uint64_t generation_ = 0;     //!< the recorded stream
	Rectification rect0_;         //!< the rectification at the start (the XMP's calibration)
	bool rect0_app_ = false;      //!< the app rectifies (RAW path)
	std::string path_, name_;
	int fd_ = -1;
	AMediaCodec *venc_ = nullptr, *aenc_ = nullptr;
	AMediaMuxer *mux_ = nullptr;
	ANativeWindow *window_ = nullptr;
	AAudioStreamStruct *astream_ = nullptr;
	VkSurfaceKHR surface_ = VK_NULL_HANDLE;
	VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
	std::vector<VkImage> images_;
	std::vector<VkImageView> views_;
	std::vector<VkSemaphore> done_sems_;  //!< per swapchain image: rendered -> present
	VkSemaphore acquire_sems_[4] = {};    //!< per frame slot
	bool pending_present_ = false;
	uint32_t pending_index_ = 0;
	VkSemaphore pending_acquire_ = VK_NULL_HANDLE;
	int64_t pending_pts_ns_ = 0;
	dxrmedia::FrameMeta pending_meta_; //!< no display timing: queued at present time
	uint64_t last_frame_index_ = 0;
	uint32_t frames_since_stop_ = 0;
	bool swapchain_gone_ = true;  //!< (mutex_)

	RecordingTimeline timeline_; //!< (mutex_)
	FrameMetaQueue meta_;        //!< (mutex_)
	std::vector<float> conv_values_; //!< (mutex_) for the clip median

	// Muxer (mutex_).
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	AMediaFormat *vfmt_ = nullptr, *afmt_ = nullptr;
	bool want_audio_ = false;
	bool audio_failed_ = false;
	bool mux_started_ = false;
	int vtrack_ = -1, atrack_ = -1, mtrack_ = -1;
	int64_t vfmt_t_ = 0;
	struct Pending
	{
		int track; //!< 0 video, 1 audio
		std::vector<uint8_t> data;
		int64_t pts_us;
		uint32_t flags;
	};
	std::vector<Pending> pending_;
	bool video_eos_ = false, audio_eos_ = false;
	bool stop_requested_ = false;
	uint64_t frames_in_ = 0, frames_out_ = 0, frames_dropped_busy_ = 0, meta_unmatched_ = 0;
	uint64_t audio_frames_ = 0;
	int64_t encode_cpu_ns_ = 0;
	uint32_t encode_cpu_n_ = 0;

	std::thread drain_thread_, audio_thread_, finish_thread_;
	std::atomic<bool> quit_{false};
};

} // namespace dxrcam
