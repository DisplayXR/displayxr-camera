// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  The camera, through the runtime: XR_DXR_stereo_camera enumerate ->
 *         calibration -> RECTIFIED NV12 stream over the sealed shared-memory
 *         ring -> per-stream eventfd wake -> latest-wins acquire.
 *
 * The app never opens a camera (CLAUDE.md rule 2). Everything here is the
 * extension's public API; frames arrive already rectified by the runtime, as a
 * side-by-side NV12 image (left lens left), BT.601 full range.
 *
 * Threading: one worker thread opens the stream (xrStartStereoCameraStreamDXR
 * may block for the runtime's consent dialog, up to 60 s), waits on the wake
 * eventfd and copies each new frame out of its pinned ring slot into a pooled
 * CPU buffer. latest() hands out the newest one (shared, immutable). Session
 * events reach it through on_event() from the thread that polls xrPollEvent.
 *
 * POSIX transport only (Android, Linux): the ring is an fd to mmap, the wake an
 * eventfd.
 */

#pragma once

#include "stereo_source.h"
#include "view_math.h"

#include <openxr/openxr.h>
#include <openxr/XR_DXR_stereo_camera.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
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
	StereoTimestamps time;
};

struct CameraInfo
{
	uint64_t id = 0;
	std::string name;
	uint64_t flags = 0;
	int32_t state = 0;
	uint32_t eye_w = 0, eye_h = 0;
	float max_rate = 0, baseline_mm = 0, hfov_deg = 0;
	int32_t orientation_deg = -1; //!< XrStereoCameraOrientationDXR, -1 = unknown
	bool
	front() const
	{
		return (flags & XR_STEREO_CAMERA_USER_FACING_BIT_DXR) != 0;
	}
};

struct CameraStats
{
	bool streaming = false;
	std::string status = "starting"; //!< one line for the HUD
	CameraInfo camera;
	Facing facing = Facing::Rear;
	float fps = 0;             //!< acquired by this app, last second
	float source_fps = 0;      //!< the service's stats
	float service_delivered_fps = 0;
	float mean_latency_ms = 0; //!< capture time -> acquire, last second
	uint64_t frames = 0;
	uint64_t index_gaps = 0;
	RectifiedCalibration calib;
	uint32_t extent_w = 0, extent_h = 0;
};

class CameraStream
{
public:
	~CameraStream();

	//! Resolve the entry points. @p spec_version = the extension version the
	//! runtime advertised (v7 gives RECTIFIABLE and the frame orientation).
	bool
	init(XrInstance instance, XrSystemId system, uint32_t spec_version);

	void
	start(Facing facing);

	void
	stop();

	//! Switch cameras (the stream is reopened).
	void
	set_facing(Facing facing);

	//! Frames are only asked for once the app holds CAMERA and its session is visible.
	void
	set_gate(bool permission_granted, bool session_visible);

	//! Feed every XrEventDataBuffer from xrPollEvent; camera events are taken here.
	void
	on_event(const XrEventDataBuffer &ev);

	std::shared_ptr<const CpuStereoFrame>
	latest() const;

	CameraStats
	stats() const;

private:
	void
	run();
	bool
	open_stream();
	void
	close_stream();
	void
	set_status(const std::string &s, bool warn);
	bool
	sleep_for_ms(int ms);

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
	std::mutex wake_mutex_;
	std::condition_variable wake_cv_;
	std::atomic<bool> permission_{false};
	std::atomic<bool> visible_{false};
	std::atomic<int> want_facing_{0};
	std::atomic<bool> ended_{false};

	// Stream state (worker thread only).
	XrStereoCameraStreamDXR stream_ = XR_NULL_HANDLE;
	void *map_ = nullptr;
	uint64_t map_size_ = 0;
	uint64_t slot_stride_ = 0;
	int section_fd_ = -1;
	int wake_fd_ = -1;
	Facing open_facing_ = Facing::Rear;
	std::vector<std::shared_ptr<CpuStereoFrame>> pool_;

	mutable std::mutex mutex_;
	std::shared_ptr<const CpuStereoFrame> latest_;
	CameraStats stats_;
	std::string last_status_;
};

} // namespace dxrcam
