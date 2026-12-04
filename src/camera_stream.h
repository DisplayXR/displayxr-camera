// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera, through the runtime: XR_DXR_stereo_camera enumerate ->
 *         mode -> calibration -> NV12 stream over the sealed shared-memory
 *         ring -> per-stream wake pipe -> latest-wins acquire, plus the
 *         camera's controls and per-frame capture results.
 *
 * The app never opens a camera (CLAUDE.md rule 2). Everything here is the
 * extension's public API. Frames are a side-by-side NV12 image (left lens
 * left), BT.601 full range, on one of two paths:
 *
 *  - RAW (spec v8 runtime, calibrated camera): the stream's mode is chosen
 *    (camera_modes.h, 1920x1440 per eye on the tablet's rear pair), frames
 *    come untouched from the plug-in with the RAW calibration of that mode,
 *    and the app rectifies them on the GPU (stereo_rectify.h,
 *    raw_pair_source.h). Each frame carries the rectification it needs.
 *  - RECTIFIED (a v7 runtime, an uncalibrated / natively rectified camera, a
 *    RAW calibration the app's rectifier rejects, or `debug.dxrcam.path
 *    rectified`): the runtime's own rectified stream at its default size,
 *    exactly as before v8 (nv12_pair_source.h).
 *
 * Threading: one worker thread owns the stream (every stream handle, the
 * mapping, the wake pipe): it opens, acquires, and handles the stream's events.
 * Other threads only post to it (gates, flip, card taps, events from
 * xrPollEvent) and read snapshots (latest(), stats()). The decisions (when to
 * open, close, retry; which card) are camera_controller.h's.
 *
 * POSIX transport only (Android, Linux): the ring is an fd to mmap, the wake a
 * non-blocking pipe.
 *
 * GPU-buffer delivery (spec v9, §5.10): a RAW stream asks for hardware buffers
 * when the camera lists them (gpu_frames.h TransportPolicy decides; the
 * runtime may still start it on shared memory, and says why). A granted
 * stream's frames are one AHardwareBuffer per eye, HELD until released:
 * latest_gpu() hands the newest to the render thread (GpuPairSource), whose
 * last reference sends it to the release scheduler; the worker makes every
 * xrReleaseStereoCameraFrameDXR, on the stream the frame came from, never more
 * than maxHeldFrames held. latest() then carries the frame's metadata only
 * (CpuStereoFrame::gpu, no pixels): stills come from the still API, recording
 * runs on shared memory (set_cpu_frames_needed).
 */

#pragma once

#include "camera_controller.h"
#include "connection_gate.h"
#include "gpu_frames.h"
#include "stereo_source.h"
#include "still_logic.h"
#include "screen_layout.h"
#include "view_math.h"

#include <openxr/openxr.h>
#include <openxr/XR_DXR_stereo_camera.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dxrcam {

//! One frame copied out of the ring (immutable once published).
/*!
 * A frame's bytes, never initialised or destroyed one by one. A
 * std::vector<uint8_t> value-initialises on resize and destroys element by
 * element, and in a Debug build (-O0) that is a call per byte: sizing a
 * 4096x3072-per-eye still (38 MB) took ~350 ms on the tablet, and freeing it
 * as long again. new[] / delete[] of uint8_t do neither in any build type.
 */
class FrameBytes
{
public:
	uint8_t *
	data() noexcept
	{
		return p_.get();
	}
	const uint8_t *
	data() const noexcept
	{
		return p_.get();
	}
	size_t
	size() const noexcept
	{
		return n_;
	}
	//! Exactly @p n bytes, contents unspecified (kept when the size does not change).
	void
	resize_uninit(size_t n)
	{
		if (n != n_) {
			p_.reset(n != 0 ? new uint8_t[n] : nullptr);
			n_ = n;
		}
	}

private:
	std::unique_ptr<uint8_t[]> p_;
	size_t n_ = 0;
};

struct CpuStereoFrame
{
	FrameBytes data; //!< Y plane, then the CbCr plane at uv_offset
	uint32_t width = 0;        //!< full side-by-side width
	uint32_t height = 0;
	uint32_t y_pitch = 0, uv_pitch = 0;
	size_t uv_offset = 0;
	bool rectified = true; //!< what the runtime says this frame is
	uint32_t calib_generation = 0;
	uint64_t stream_generation = 0; //!< the stream it came from (CameraStats::stream_generation)
	StreamIdentity id;              //!< generation + facing + orientation of that stream
	RectifiedCalibration calib;     //!< that stream's rectified calibration (rectified frames)
	StereoTimestamps time;
	CaptureResult result;   //!< spec v8; empty on v7
	//! RAW frames: the rectification the app applies to exactly these pixels
	//! (null for a frame that is already rectified).
	std::shared_ptr<const Rectification> rect;
	//! A hardware-buffer frame (spec v9): its pixels are on the GPU only
	//! (CameraStream::latest_gpu), data is empty, width / height are the
	//! stream mode's (the published eye may be s x larger, same aspect).
	bool gpu = false;
};

/*!
 * A hardware-buffer frame (spec v9 §5.10.2), HELD from the runtime while any
 * reference to this object lives. Its destructor closes the acquire fences
 * nobody took and hands the frame to the release scheduler with the number of
 * the last GPU submission that read it (note_use). Buffers: this object's own
 * references (AHardwareBuffer_acquire), valid as long as it lives.
 */
struct GpuStereoFrame
{
	GpuStereoFrame() = default;
	GpuStereoFrame(const GpuStereoFrame &) = delete;
	GpuStereoFrame &
	operator=(const GpuStereoFrame &) = delete;
	~GpuStereoFrame();

	void *buffer[2] = {nullptr, nullptr}; //!< AHardwareBuffer*, acquired by this object
	uint32_t buf_w[2] = {0, 0}, buf_h[2] = {0, 0};
	uint64_t buffer_set = 0;
	uint32_t buffer_index[2] = {0, 0};
	EyeBufferMap map[2]; //!< published eye -> buffer UV (eyeRect + eyeRotation)
	uint32_t xr_model = 0, xr_range = 0; //!< XrStereoCameraYcbcrModelDXR / RangeDXR (0 = UNKNOWN)
	uint64_t frame_index = 0;
	uint64_t serial = 0; //!< the CameraStream's stream serial: released on that stream only
	std::shared_ptr<const CpuStereoFrame> meta; //!< time, capture result, calibration, rectification

	//! The consumer takes eye @p e's acquire fence (sync_file, -1 = complete) and owns it then.
	int
	take_acquire_fd(uint32_t e) const
	{
		return acquire_fd[e].exchange(-1);
	}
	//! Submission @p seq reads it (render thread; the last one counts).
	void
	note_use(uint64_t seq) const
	{
		uint64_t cur = last_use.load();
		while (seq > cur && !last_use.compare_exchange_weak(cur, seq)) {
		}
	}

	mutable std::atomic<int> acquire_fd[2] = {{-1}, {-1}};
	mutable std::atomic<uint64_t> last_use{0};
	std::shared_ptr<ReleaseScheduler> sched;
};

//! What the app wants the camera's controls to be (spec v8 §5.6). Fields
//! without their flag are left as they are.
struct ControlWish
{
	bool focus = false;
	float focus_d = 0;   //!< MANUAL distance, dioptres (0 = infinity)
	bool ev = false;
	float ev_value = 0;
	bool metering = false;
	float mx = 0.5f, my = 0.5f; //!< normalised in the stream's LEFT eye
};

/*!
 * One full-resolution still (spec v8 §5.7), copied out of its section. The
 * pixels are the source's (RAW on the RAW path: the capture stage rectifies
 * them with the same rectification as the viewfinder, capture_geometry.h).
 */
struct StillResult
{
	bool ok = false;
	std::string error;                    //!< why there is no still (the caller falls back)
	std::shared_ptr<CpuStereoFrame> frame; //!< NV12, side by side; frame->rect is null
	bool raw = false;                     //!< RAW pixels (else the runtime rectified them)
	RawCalibration raw_cal;               //!< RAW: the calibration of exactly these pixels
	RefinementReport refinement;          //!< the vertical refinement chained to it (for the record)
	RectifiedCalibration rect_cal;        //!< RECTIFIED: the pinhole of these pixels
	uint32_t source_flags = 0;            //!< XR_STEREO_CAMERA_STILL_SOURCE_*_BIT_DXR
	CaptureResult result;
	float latency_ms = 0;                 //!< request -> acquired and copied
	uint64_t stream_generation = 0;       //!< the stream it was asked of (CameraStats::stream_generation)
};

class CameraStream
{
public:
	CameraStream();
	~CameraStream();

	//! Resolve the entry points. @p spec_version = the extension version the
	//! runtime advertised (v7 gives RECTIFIABLE and the frame orientation).
	//! Without the extension, call it with instance XR_NULL_HANDLE: the
	//! camera reports "no 3D camera source".
	bool
	init(XrInstance instance, XrSystemId system, uint32_t spec_version);

	void
	start(Facing facing);

	/*!
	 * Stop the worker, waiting at most @p max_wait_ms. A worker stuck in a call
	 * the runtime blocks (the consent dialog) is detached instead: it makes no
	 * further OpenXR call once that call returns, but it still uses this
	 * object, so when this returns false the owner must NOT destroy it (the
	 * app leaks the run's state in that one case; see main.cpp tear_down).
	 */
	bool
	stop(int max_wait_ms);

	//! Flip / choose the camera the user wants (camera_controller.h).
	void
	flip();
	void
	set_wanted(Facing facing);
	//! The runtime lists a camera of @p facing (true until the first listing).
	//! Requests from outside the flip button check it (camera_controller.h has_facing).
	bool
	lists_facing(Facing facing) const;

	//! The camera card's button was tapped: what the host must do now.
	CardAction
	card_action();

	/*!
	 * The video / viewfinder size the user chose (Pro panel, any thread). When
	 * it changes the open stream's mode, the stream is reopened in the new
	 * one (the panel is not shown while recording).
	 */
	void
	set_stream_size(StreamSize size);

	//! Frames are only asked for once the app holds CAMERA and its session is visible.
	void
	set_gate(bool permission_granted, bool permission_permanently_denied, bool session_visible);

	//! The gate the render thread uses (must outlive the stream).
	void
	set_connection_gate(ConnectionGate *gate)
	{
		conn_gate_ = gate;
	}

	//! The render loop's presented-frame counter: before a call that may block,
	//! the worker waits (briefly) for a frame showing the waiting card.
	void
	set_frame_counter(const std::atomic<uint64_t> *frames)
	{
		frame_counter_ = frames;
	}

	//! Feed every XrEventDataBuffer from xrPollEvent (any thread): camera events
	//! are queued for the worker, which owns the stream handles.
	void
	on_event(const XrEventDataBuffer &ev);

	//! The newest frame of the CURRENT stream; null while not streaming. On a
	//! GPU-buffer stream: metadata only (CpuStereoFrame::gpu), never pinning a buffer.
	std::shared_ptr<const CpuStereoFrame>
	latest() const;

	/*!
	 * The last frame of the stream that was just closed to open another one
	 * (the user's flip, another video size), while that other one is on its
	 * way: something to keep on screen instead of black. Null as soon as the
	 * new stream delivers, when the camera needs the user (any card with a
	 * sentence), and kHeldMaxS after the close whatever happens. It is NOT a
	 * camera frame to measure, focus on, photograph or record: only latest() is.
	 */
	std::shared_ptr<const CpuStereoFrame>
	held() const;
	static constexpr double kHeldMaxS = 6.0;

	/*!
	 * Where the app keeps what it learned across runs (its private files
	 * directory; before start()). Today one fact: the runtime allowed a start
	 * for this app, so the next run's first start shows "starting", not
	 * "waiting for permission", and does not wait for that card to be
	 * presented (camera_controller.h set_consent_known()).
	 */
	void
	set_state_dir(const std::string &dir);

	// ---- GPU-buffer delivery (spec v9, §5.10) ----

	//! The newest hardware-buffer frame (render thread); null on a shared-memory stream.
	std::shared_ptr<const GpuStereoFrame>
	latest_gpu() const;
	//! The app's GPU can import hardware buffers (set before start()).
	void
	set_gpu_import(bool ok)
	{
		gpu_import_ok_ = ok;
	}
	//! The app needs CPU frames now (Video mode): GPU streams move to shared memory.
	void
	set_cpu_frames_needed(bool needed)
	{
		if (cpu_needed_.exchange(needed) != needed) {
			wake_worker();
		}
	}
	//! Render thread: submission @p seq was made; @p fd its release fence (taken), -1 = none.
	void
	gpu_submitted(uint64_t seq, int fd)
	{
		sched_->submitted(seq, fd);
	}
	//! Render thread: every submission up to @p seq completed.
	void
	gpu_completed(uint64_t seq)
	{
		sched_->completed(seq);
	}
	/*!
	 * Render thread: the frames of stream @p serial cannot be shown (@p why);
	 * @p permanent = never ask for GPU buffers again this run. The worker
	 * re-creates the stream on shared memory.
	 */
	void
	gpu_unusable(uint64_t serial, const char *why, bool permanent);
	/*!
	 * Render thread: the GPU stream whose frame on screen the worker wants
	 * copied before it closes the stream for a reopen (KeepBeforeClose,
	 * gpu_frames.h), 0 = none. Answer with gpu_kept() once the copy completed
	 * on the GPU (or cannot be made); held() then carries that stream's last
	 * frame (CpuStereoFrame::gpu) and the copy stands in for it.
	 */
	uint64_t
	gpu_keep_asked() const
	{
		std::lock_guard<std::mutex> lk(mutex_);
		return keep_.asked();
	}
	void
	gpu_kept(uint64_t serial, bool ok)
	{
		{
			std::lock_guard<std::mutex> lk(mutex_);
			keep_.kept(serial, ok);
		}
		wake_worker();
	}
	//! The current stream delivers hardware buffers.
	bool
	gpu_active() const
	{
		return gpu_active_;
	}
	//! The newest GPU frame's stream serial (0 = none): gpu_unusable()'s argument.
	uint64_t
	gpu_serial() const
	{
		auto g = latest_gpu();
		return g ? g->serial : 0;
	}
	//! After stop(): close every release fence still kept (nothing more will be released).
	void
	gpu_discard_releases()
	{
		sched_->clear();
	}

	CameraStats
	stats() const;

	/*!
	 * Update what the app wants of the camera's controls (any thread). The
	 * worker sends the fields that changed, re-applies them after the camera
	 * comes back from SUSPENDED (the runtime drops a client's controls while its
	 * frames are withheld, spec §5.6), and stops sending while another app holds
	 * them (XR_ERROR_STEREO_CAMERA_CONTROL_HELD_DXR) until @ref retry_controls,
	 * a state change of the camera or a new stream.
	 */
	void
	set_controls(const ControlWish &w);
	//! The user acted (a tap, a mode change): try again even if they were held.
	void
	retry_controls();

	/*!
	 * Ask the runtime for a full-resolution still of the open stream (any
	 * thread; the worker makes the call). Returns a ticket, or 0 when a still
	 * cannot be asked for now (@p why: a runtime before v8, no stream, another
	 * still in flight).
	 */
	uint64_t
	request_still(std::string *why);
	//! The still of @p ticket once it is there (ok or failed); false meanwhile.
	bool
	take_still(uint64_t ticket, StillResult *out);
	//! Give up on @p ticket (a timeout): the runtime's copy is released.
	void
	cancel_still(uint64_t ticket);

private:
	struct PendingEvent
	{
		enum Kind
		{
			Ended,
			State,
			StillReady,
			StillFailed,
		} kind;
		XrStereoCameraStreamDXR stream;
		uint64_t camera_id; //!< State: the camera; Still*: the runtime's request id
		int32_t value; //!< end reason, state, or the still's failure XrResult
	};
	struct PoolEntry
	{
		CpuStereoFrame frame;
		std::atomic<bool> busy{false}; //!< published and still referenced
	};

	void
	run();
	OpenResult
	open_stream(Facing facing, double now);
	void
	close_stream(double now);
	void
	set_status(const std::string &s);
	void
	wait_ms(int ms);
	void
	handle_events(double now);
	//! Around a consent-point call (connection_gate.h). @p what names it for the
	//! frame loop's log; @p may_prompt = the runtime's dialog may come (also shows
	//! the waiting card first).
	bool
	blocking_call_begin(const char *what, bool may_prompt);
	void
	blocking_call_end();
	bool
	query_calibration(uint64_t camera_id, RectifiedCalibration *out);
	void
	publish_card_locked();
	bool
	query_raw_calibration(uint64_t camera_id, const ModeDesc *mode, RawCalibration *out);
	void
	apply_new_calibration(const RawCalibration &rcal, uint32_t generation);
	void
	apply_controls(bool reapply_all);
	void
	service_still();
	void
	still_ready(uint64_t request_id, XrStereoCameraStreamDXR stream);
	void
	still_done(StillResult r);
	void
	wake_worker();
	//! Make the releases the scheduler has ready (worker): on their own stream, else just close the fd.
	void
	drain_releases();
	//! The transport inputs of the open camera.
	TransportEnv
	transport_env() const;
	//! A frame of a GPU stream (worker): the hardware-buffer struct of a successful acquire.
	void
	take_gpu_frame(const XrStereoCameraFrameDXR &fr,
	               const XrStereoCameraFrameHardwareBuffersDXR &hb,
	               const CaptureResult &result,
	               int64_t cap_ns);
	//! Release a frame the worker never published (a rejected one), closing its fences.
	void
	release_now(uint64_t frame_index, const XrStereoCameraFrameHardwareBuffersDXR &hb);

	XrInstance instance_ = XR_NULL_HANDLE;
	XrSystemId system_ = XR_NULL_SYSTEM_ID;
	uint32_t spec_ = 0;
	PFN_xrEnumerateStereoCamerasDXR enumerate_ = nullptr;
	PFN_xrGetStereoCameraCalibrationDXR calib_ = nullptr;
	PFN_xrCreateStereoCameraStreamDXR create_ = nullptr;
	PFN_xrDestroyStereoCameraStreamDXR destroy_ = nullptr;
	PFN_xrStartStereoCameraStreamDXR start_ = nullptr;
	PFN_xrStopStereoCameraStreamDXR stop_ = nullptr;
	PFN_xrGetStereoCameraStreamInfoDXR info_ = nullptr;
	PFN_xrAcquireStereoCameraFrameDXR acquire_ = nullptr;
	PFN_xrGetStereoCameraStreamStatsDXR stream_stats_ = nullptr;
	PFN_xrVoidFunction time_to_timespec_ = nullptr; //!< xrConvertTimeToTimespecTimeKHR, optional
	// Spec v8 (all or none).
	bool v8_ = false;
	PFN_xrEnumerateStereoCameraModesDXR modes_ = nullptr;
	PFN_xrSetStereoCameraControlsDXR set_controls_ = nullptr;
	PFN_xrReleaseStereoCameraControlsDXR release_controls_ = nullptr;
	PFN_xrRequestStereoCameraStillDXR request_still_ = nullptr;
	PFN_xrAcquireStereoCameraStillDXR acquire_still_ = nullptr;
	PFN_xrReleaseStereoCameraStillDXR release_still_ = nullptr;
	bool stills_ = false; //!< the three still entry points exist
	// Spec v9: GPU-buffer delivery.
	bool v9_ = false;
	PFN_xrReleaseStereoCameraFrameDXR release_frame_ = nullptr;

	std::thread thread_;
	std::atomic<bool> quit_{false};
	std::atomic<bool> finished_{false};
	std::mutex wake_mutex_;
	std::condition_variable wake_cv_;
	ConnectionGate *conn_gate_ = nullptr;
	const std::atomic<uint64_t> *frame_counter_ = nullptr;

	// Stream state: the worker thread only.
	XrStereoCameraStreamDXR stream_ = XR_NULL_HANDLE;
	XrStereoCameraStreamDXR ended_stream_ = XR_NULL_HANDLE; //!< closed on STREAM_ENDED, its reason not yet known
	uint64_t camera_id_ = 0;
	void *map_ = nullptr;
	uint64_t map_size_ = 0;
	uint64_t slot_stride_ = 0;
	uint32_t slot_count_ = 0;
	int section_fd_ = -1;
	int wake_fd_ = -1;
	//! The worker's own wake (a non-blocking pipe): a still request or a still
	//! event must not wait for the next frame's wake_fd_ (or its 100 ms poll).
	int self_wake_[2] = {-1, -1};
	uint32_t calib_generation_ = 0;
	bool raw_ = false;          //!< this stream is RAW (the app rectifies)
	ModeDesc mode_;
	bool mode_chained_ = false;
	StreamSize stream_size_ = StreamSize::Full; //!< the user's (mutex_)
	ModeDesc mode_full_, mode_smooth_;          //!< what each size asks for on the open camera (w == 0: none)
	bool size_reopen_logged_ = false;
	StreamSize open_size_ = StreamSize::Full;   //!< the size the open stream was opened for
	ModeDesc still_mode_;                       //!< the Full photo size of the open stream (w == 0: none; mutex_)
	std::shared_ptr<const Rectification> rect_;
	int64_t start_ns_ = 0;      //!< the start call returned (first-frame latency)
	int32_t cam_state_ = 0;     //!< last XrStereoCameraStateDXR seen
	ControlWish sent_;          //!< what the camera has (valid per field)
	bool sent_any_ = false;
	bool controls_blocked_ = false; //!< held by another app: no retry until a reason
	bool reapply_controls_ = false; //!< the camera came back AVAILABLE: send everything again
	std::string last_control_log_;
	XrResult last_calib_result_ = XR_SUCCESS;
	//! Modes a camera refused (BUSY at start, or SOURCE_BUSY mid-stream) since
	//! the user last chose a camera: not asked for again until then.
	std::vector<std::pair<uint64_t, ModeDesc>> refused_modes_;
	//! Cameras neither the app nor the runtime can rectify (or that delivered
	//! RAW frames without a rectification): not offered again this run.
	std::vector<uint64_t> unusable_ids_;
	Facing last_facing_ = Facing::Rear;
	bool calib_gen_seen_ = false;
	RawCalibration raw_cal_;         //!< the RAW calibration rect_ was built from
	RefinementReport refinement_;    //!< the latest one read (query_raw_calibration)
	RefinementMemory refinement_memory_; //!< the last VALID one per camera, for a paused refinement (worker thread)
	std::string last_refinement_log_;
	CorrectionRamp ramp_;            //!< eases a new vertical correction in
	bool listed_ = false; //!< an enumeration said which facings exist (guarded by mutex_)
	bool listed_front_ = false, listed_rear_ = false;
	Rectification ramp_base_;        //!< the pinhole + service rotations the ramp keeps
	bool refinement_chain_ok_ = true; //!< false: this runtime refused the chained struct //!< the first frame's calibrationGeneration is the baseline
	uint32_t raw_drops_ = 0;      //!< RAW frames without a rectification, dropped
	std::string last_mode_list_;
	double ring_copy_sum_ms_ = 0;
	uint32_t ring_copy_n_ = 0;
	bool summary_logged_ = false;
	std::vector<std::unique_ptr<PoolEntry>> pool_;
	std::string last_camera_list_;
	std::string last_start_failure_;
	std::string last_reject_;
	// GPU-buffer delivery (worker).
	TransportPolicy policy_;
	HeldFrames gpu_held_;
	KeepBeforeClose keep_; //!< the frame on screen copied before a GPU stream closes (mutex_)
	//! Worker: may the GPU stream close now for a reopen (its frame on screen kept)?
	//! False = wait (on the wake) and ask again.
	bool
	keep_ready_to_close(double now);
	bool gpu_ = false;              //!< the open stream delivers hardware buffers
	bool ended_gpu_ = false;        //!< ended_stream_ was a GPU stream
	uint64_t serial_ = 0;           //!< bumps at every open: a release names its stream
	bool cam_offers_gpu_ = false;   //!< the open camera lists AHARDWAREBUFFER
	bool cam_gpu_raw_ = false;      //!< ... for RAW outputs
	std::string transport_log_;     //!< the last transport line logged (once per change)
	uint64_t gpu_frames_n_ = 0, gpu_released_n_ = 0, gpu_release_fenced_n_ = 0, gpu_rejected_n_ = 0;
	uint64_t gpu_release_fail_n_ = 0, gpu_replaced_n_ = 0;
	std::atomic<bool> gpu_import_ok_{false};
	std::atomic<bool> cpu_needed_{false};
	std::atomic<bool> gpu_active_{false};
	std::atomic<uint64_t> gpu_failed_serial_{0}; //!< gpu_unusable() for this serial (0 = none)
	std::atomic<bool> gpu_failed_permanent_{false};
	uint64_t gpu_failed_seen_ = 0; //!< the last gpu_unusable() serial the worker acted on
	bool app_gpu_enabled_ = true;  //!< debug.dxrcam.gpu_frames != 0, read at each open
	std::shared_ptr<ReleaseScheduler> sched_;

	// Shared (mutex_).
	mutable std::mutex mutex_;
	CameraController ctl_;
	std::deque<PendingEvent> events_;
	std::shared_ptr<const CpuStereoFrame> latest_;
	std::shared_ptr<const CpuStereoFrame> held_; //!< held(): the closed stream's last frame
	double held_since_ = 0;
	std::string consent_marker_;                 //!< set_state_dir(): the file that says "allowed before"
	bool consent_marker_written_ = false;
	std::shared_ptr<const GpuStereoFrame> latest_gpu_; //!< the newest held frame not yet replaced
	CameraStats stats_;
	std::string last_logged_;
	ControlWish wish_;          //!< what the app wants (set_controls)
	uint64_t wish_seq_ = 0, wish_applied_seq_ = 0;
	bool retry_controls_ = false;
	// Stills (mutex_): one in flight at a time.
	uint64_t still_next_ticket_ = 1;
	uint64_t still_ticket_ = 0;        //!< the ticket being served (0 = none)
	bool still_asked_ = false;         //!< the worker made the request
	StillRequests still_req_;          //!< the runtime's request: id + the stream handle it was made on
	std::vector<std::pair<uint64_t, uint64_t>> still_releases_; //!< (id, stream) released by the worker, once each
	int64_t still_t0_ = 0;
	uint64_t still_gen_ = 0;           //!< the stream generation at the request
	StillResult still_result_;
	bool still_have_result_ = false;
};

/*!
 * The cameras the runtime lists (facing, eye size, frame orientation), for the
 * swapchain's size before any stream opens (screen_layout.h). No consent, no
 * stream: only xrEnumerateStereoCamerasDXR. Empty without the extension.
 */
std::vector<ListedCamera>
list_cameras_for_layout(XrInstance instance, XrSystemId system);

} // namespace dxrcam
