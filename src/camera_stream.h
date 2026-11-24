// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera, through the runtime: XR_DXR_stereo_camera enumerate ->
 *         calibration -> RECTIFIED NV12 stream over the sealed shared-memory
 *         ring -> per-stream wake pipe -> latest-wins acquire.
 *
 * The app never opens a camera (CLAUDE.md rule 2). Everything here is the
 * extension's public API; frames arrive already rectified by the runtime, as a
 * side-by-side NV12 image (left lens left), BT.601 full range.
 *
 * Threading: one worker thread owns the stream (every stream handle, the
 * mapping, the wake pipe): it opens, acquires, and handles the stream's events.
 * Other threads only post to it (gates, flip, card taps, events from
 * xrPollEvent) and read snapshots (latest(), stats()). The decisions (when to
 * open, close, retry; which card) are camera_controller.h's.
 *
 * POSIX transport only (Android, Linux): the ring is an fd to mmap, the wake a
 * non-blocking pipe.
 */

#pragma once

#include "camera_controller.h"
#include "connection_gate.h"
#include "stereo_source.h"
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
struct CpuStereoFrame
{
	std::vector<uint8_t> data; //!< Y plane, then the CbCr plane at uv_offset
	uint32_t width = 0;        //!< full side-by-side width
	uint32_t height = 0;
	uint32_t y_pitch = 0, uv_pitch = 0;
	size_t uv_offset = 0;
	bool rectified = true; //!< what the runtime says this frame is
	uint32_t calib_generation = 0;
	uint64_t stream_generation = 0; //!< the stream it came from (CameraStats::stream_generation)
	StereoTimestamps time;
};

class CameraStream
{
public:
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

	//! The camera card's button was tapped: what the host must do now.
	CardAction
	card_action();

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

	//! The newest frame of the CURRENT stream; null while not streaming.
	std::shared_ptr<const CpuStereoFrame>
	latest() const;

	CameraStats
	stats() const;

private:
	struct PendingEvent
	{
		enum Kind
		{
			Ended,
			State
		} kind;
		XrStereoCameraStreamDXR stream;
		uint64_t camera_id;
		int32_t value; //!< end reason or state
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
	bool
	blocking_call_begin(bool show_card_first);
	void
	blocking_call_end();
	bool
	query_calibration(uint64_t camera_id, RectifiedCalibration *out);
	void
	publish_card_locked();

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
	uint32_t calib_generation_ = 0;
	std::vector<std::unique_ptr<PoolEntry>> pool_;
	std::string last_camera_list_;
	std::string last_start_failure_;
	std::string last_reject_;

	// Shared (mutex_).
	mutable std::mutex mutex_;
	CameraController ctl_;
	std::deque<PendingEvent> events_;
	std::shared_ptr<const CpuStereoFrame> latest_;
	CameraStats stats_;
	std::string last_logged_;
};

} // namespace dxrcam
