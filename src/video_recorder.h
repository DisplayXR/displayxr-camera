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
 *  - Render thread: start / stop / pause_resume / tick, and per frame
 *    `frame()` (one encoder image per NEW camera frame of the clip's stream,
 *    drawn into the frame's own command buffer; the frame's single submission
 *    waits on the image's acquire and signals its present) and `present()`
 *    right after that submission. Never blocks: an encoder image that is not
 *    free now drops that frame (EncoderBudget + a zero-timeout acquire).
 *  - Setup thread (at the Record tap): file, encoders, the Surface's
 *    swapchain, microphone, muxer. The clip's timer starts at its first
 *    recorded frame.
 *  - Drain thread: the video encoder's output -> muxer (+ the metadata sample).
 *  - Audio thread: AAudio input -> AAC encoder -> muxer.
 *  - Finish thread: end of stream, muxer stop, finalisation, publish.
 *  The swapchain is destroyed on the render thread (tick) a few frames after
 *  the last present, whatever state the recorder is in by then.
 *
 * A clip follows ONE camera stream with ONE rectification (the one in force
 * at its first frame; FORMAT.md §3.2): another stream, or no frames while the
 * camera stops, ends it at its last good frame (ClipGuard), and the reason is
 * shown to the user. An encoder error ends it and keeps what was recorded; a
 * microphone error stops the sound and keeps the picture.
 *
 * Timestamps: with VK_GOOGLE_display_timing the encoder frame's time is the
 * camera frame's capture time minus the paused time (recording.h); the audio
 * is stamped from one anchor by its sample count (AudioClock): picture and
 * sound line up, and nothing goes backwards. Without display timing Android
 * stamps a frame when it is queued; pause is then not offered.
 *
 * Crash safety: from the setup on, the clip has a sidecar `<clip>.xmp` (its
 * static XMP) so that the start-up sweep (capture_sweep.h) can complete a
 * finalisation a crash interrupted; a muxer that fails to stop leaves the file
 * for the sweep unless nothing was recorded.
 */

#pragma once

#include "capture_geometry.h"
#include "capture_host.h"
#include "capture_pass.h"
#include "clip_cadence.h"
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
		Starting,  //!< the setup thread prepares the encoders (the UI shows recording, 00:00)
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

	//! Render thread: begin (the setup runs on its own thread). @p eye_w / eye_h:
	//! the rectified pair's eye. False (with @p why) when it cannot even begin.
	bool
	start(const ShotContext &ctx, uint32_t eye_w, uint32_t eye_h, bool with_audio, std::string *why);
	//! True when it did something (a stop already under way, or nothing to
	//! stop, returns false: callers log / give feedback once, review 2 #6).
	bool
	stop(const char *reason);
	void
	pause_resume(int64_t now_ns);

	/*!
	 * Render thread, every frame, after the device's frame fence (begin_frame):
	 * the clip's guard (stream changed, camera stopped, encoder error: stop) and
	 * the swapchain's release after a clip. @p streaming: the camera delivers frames.
	 */
	void
	tick(bool streaming, int64_t now_ns);

	//! Why the last clip stopped by itself (empty: the user stopped it), once.
	std::string
	take_stop_notice();

	/*!
	 * Render thread, every frame, after the pair was prepared into @p cmd and
	 * before the frame is submitted. Records an encoder frame when @p pair is a
	 * new camera frame of the recorded stream; then the caller hands *wait /
	 * *signal to PreviewRenderer::add_submit_sync.
	 */
	void
	frame(VkCommandBuffer cmd,
	      uint32_t slot,
	      const RectifiedStereoPair *pair,
	      const ConvergenceSnapshot &conv,
	      const CaptureResult &result,
	      VkSemaphore *wait,
	      VkSemaphore *signal);
	//! Render thread, right after the frame's submission (@p submitted: it went
	//! out with the semaphores from frame()).
	void
	present(bool submitted);

private:
	bool
	create_swapchain(ANativeWindow *win, uint32_t w, uint32_t h, std::string *why);
	void
	destroy_swapchain();
	void
	setup();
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
	void
	mirror_locked();
	void
	spawn_finish_locked();
	void
	release_codecs();
	bool
	write_sidecar(const dxrmedia::StereoMeta &m);
	dxrmedia::StereoMeta
	clip_xmp(bool with_median);

	VkCtx ctx_;
	VideoVulkanCaps caps_;
	const CaptureHost *host_ = nullptr;
	CapturePass pass_;
	bool pass_ok_ = false;
	VkFormat pass_format_ = VK_FORMAT_UNDEFINED;
	bool ok_ = false;
	uint32_t slots_ = 0;
	std::atomic<State> state_{State::Idle}; //!< mirror of sm_ (lock-free reads)
	std::mutex sm_mutex_;                   //!< sm_, and who spawns the finish thread
	RecorderStateMachine sm_;
	std::atomic<bool> codec_error_{false};
	std::atomic<int64_t> av_start_ns_{0}; //!< the microphone's start: the clip's first frame is captured after it

	// The clip (fixed at start; render thread reads them once Recording).
	ShotContext ctx0_;               //!< its frame is released after the setup (no pool entry pinned)
	bool with_audio_ = false;
	uint32_t eye_w_ = 0, eye_h_ = 0; //!< the rectified pair's eye
	SbsLayout layout_;
	bool turn180_ = false;
	uint64_t generation_ = 0;        //!< the recorded stream
	bool app_rect_ = false;          //!< the app rectifies (RAW path)
	Rectification rect0_;            //!< THE rectification of every frame of the clip
	RectifyUniforms uniforms0_ = {};
	RectifiedCalibration cal0_;      //!< the runtime's pinhole (rectified path)
	RawCalibration raw0_;            //!< RAW extrinsics (when the camera's stats were the frame's stream's)
	StoredGeometry geo_;             //!< the stored pixels' geometry
	double disparity_k_ = 1.0;       //!< preview disparities -> stored ones (review #9)
	bool front_ = false;
	std::string camera_name_;
	uint32_t focus_calibration_ = 0;
	uint32_t calib_generation_ = 0;
	std::vector<uint8_t> thumb_;     //!< the clip's thumbnail, made at the setup
	uint32_t thumb_h_ = 0;
	std::string path_, name_;
	int fd_ = -1;
	int32_t bitrate_ = 0;
	AMediaCodec *venc_ = nullptr, *aenc_ = nullptr;
	AMediaMuxer *mux_ = nullptr;
	ANativeWindow *window_ = nullptr;
	AAudioStreamStruct *astream_ = nullptr;

	// Swapchain (render thread after the setup; destroyed by tick()).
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
	dxrmedia::FrameMeta pending_meta_;    //!< no display timing: queued at present time
	uint64_t last_frame_index_ = 0;
	uint32_t ticks_since_present_ = 0;
	bool first_frame_ = true;
	ClipCadence cadence_; //!< every second frame of a 59 / 60 fps stream; lost time made up (clip_cadence.h)
	uint64_t frames_not_taken_ = 0;
	ClipGuard guard_;
	SceneCutLatch cut_latch_;
	std::string stop_notice_;             //!< (mutex_)

	// Shared (mutex_).
	mutable std::mutex mutex_;
	std::condition_variable cv_;
	RecordingTimeline timeline_;
	FrameMetaQueue meta_;
	EncoderBudget budget_;
	std::vector<float> conv_values_;
	AMediaFormat *vfmt_ = nullptr, *afmt_ = nullptr;
	bool want_audio_ = false;
	bool audio_failed_ = false;
	bool mux_started_ = false;
	int vtrack_ = -1, atrack_ = -1, mtrack_ = -1;
	bool mux_failed_ = false;  //!< gave up starting it (once; no retry every drain tick)
	bool meta_dropped_ = false; //!< the muxer was rebuilt without the metadata track
	int64_t vfmt_t_ = 0;
	struct Pending
	{
		int track; //!< 0 video, 1 audio, 2 metadata
		std::vector<uint8_t> data;
		int64_t pts_us;
		uint32_t flags;
	};
	std::vector<Pending> pending_;
	bool video_eos_ = false, audio_eos_ = false;
	bool stop_requested_ = false;
	uint64_t frames_in_ = 0, frames_out_ = 0, frames_dropped_busy_ = 0, meta_unmatched_ = 0;
	uint64_t samples_written_ = 0;
	uint64_t audio_frames_ = 0;
	int64_t encode_cpu_ns_ = 0;
	uint32_t encode_cpu_n_ = 0;

	std::thread setup_thread_, drain_thread_, audio_thread_, finish_thread_;
	std::atomic<bool> quit_{false};
};

} // namespace dxrcam
