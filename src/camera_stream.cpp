// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  XR_DXR_stereo_camera consumer, see camera_stream.h. Follows the
 *         runtime's test_apps/camera/camera_probe_android (re-typed).
 *
 * WHY ONE INSTANCE (and so one IPC connection) for session and camera. The
 * clean arrangement would be a second, CAMERA_CONSUMER-only XrInstance for the
 * camera (spec §2a: its own IPC connection, so a consent wait could never stall
 * the session). The runtime would allow it: a declared consumer always goes to
 * the service (runtime src/xrt/targets/openxr/target.c, the
 * XRT_CLIENT_CLASS_CAMERA_CONSUMER branch), the Android consent subject is the
 * peer uid's package + certificate (§7.1.2), and the front-camera rule looks at
 * EVERY connection of the same uid (uid_presenting() in
 * ipc_server_stereo_camera.c), so the session connection would satisfy it. What
 * forbids it is the Khronos loader: OpenXR-SDK release-1.1.63
 * src/loader/loader_core.cpp:240-246 returns XR_ERROR_LIMIT_REACHED ("Loader
 * does not support simultaneous XrInstances") for a second live instance in
 * the process. Hence ConnectionGate (connection_gate.h).
 */

#include <time.h>
#define XR_USE_TIMESPEC
#include "camera_stream.h"

#include <openxr/openxr_platform.h>

#include "frame_layout.h"
#include "log.h"

#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <chrono>
#include <cstring>

namespace dxrcam {

namespace {

template <typename T>
bool
get_fn(XrInstance inst, const char *name, T *out)
{
	return XR_SUCCEEDED(xrGetInstanceProcAddr(inst, name, reinterpret_cast<PFN_xrVoidFunction *>(out))) &&
	       *out != nullptr;
}

int64_t
mono_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

double
mono_s()
{
	return (double)mono_ns() / 1e9;
}

const char *
result_name(XrResult r)
{
	switch (r) {
	case XR_ERROR_STEREO_CAMERA_CONSENT_REFUSED_DXR: return "consent refused";
	case XR_ERROR_STEREO_CAMERA_DISABLED_DXR: return "camera sharing is off";
	case XR_ERROR_STEREO_CAMERA_BUSY_DXR: return "camera busy";
	case XR_ERROR_STEREO_CAMERA_STREAM_ENDED_DXR: return "stream ended";
	case XR_ERROR_PERMISSION_INSUFFICIENT: return "permission insufficient";
	case XR_ERROR_VALIDATION_FAILURE: return "validation failure";
	case XR_ERROR_FEATURE_UNSUPPORTED: return "unsupported";
	case XR_ERROR_LIMIT_REACHED: return "limit reached";
	case XR_ERROR_RUNTIME_FAILURE: return "runtime failure";
	case XR_ERROR_INSTANCE_LOST: return "instance lost";
	default: return "error";
	}
}

OpenResult
open_result_of(XrResult r)
{
	switch (r) {
	case XR_ERROR_STEREO_CAMERA_CONSENT_REFUSED_DXR: return OpenResult::ConsentRefused;
	case XR_ERROR_PERMISSION_INSUFFICIENT: return OpenResult::PermissionInsufficient;
	case XR_ERROR_STEREO_CAMERA_DISABLED_DXR: return OpenResult::Disabled;
	case XR_ERROR_STEREO_CAMERA_BUSY_DXR: return OpenResult::Busy;
	default: return OpenResult::Error;
	}
}

EndReason
end_reason_of(int32_t r)
{
	switch (r) {
	case XR_STEREO_CAMERA_STREAM_END_REASON_USER_STOPPED_DXR: return EndReason::UserStopped;
	case XR_STEREO_CAMERA_STREAM_END_REASON_DISABLED_DXR: return EndReason::Disabled;
	case XR_STEREO_CAMERA_STREAM_END_REASON_SOURCE_LOST_DXR: return EndReason::SourceLost;
	case XR_STEREO_CAMERA_STREAM_END_REASON_SOURCE_BUSY_DXR: return EndReason::SourceBusy;
	default: return EndReason::Other;
	}
}

const char *
phase_name(CameraPhase p)
{
	switch (p) {
	case CameraPhase::Starting: return "starting";
	case CameraPhase::WaitingForPermission: return "waiting for the CAMERA permission";
	case CameraPhase::WaitingForRuntime: return "waiting for the runtime (consent dialog)";
	case CameraPhase::Streaming: return "streaming";
	case CameraPhase::Suspended: return "open, no frames";
	case CameraPhase::Unavailable: return "unavailable (retrying)";
	case CameraPhase::Stopped: return "stopped by the user";
	case CameraPhase::Refused: return "refused (waits for the user)";
	case CameraPhase::NoSource: return "no 3D camera source";
	}
	return "?";
}

} // namespace

CameraStream::~CameraStream()
{
	stop(2000);
}

bool
CameraStream::init(XrInstance instance, XrSystemId system, uint32_t spec_version)
{
	instance_ = instance;
	system_ = system;
	spec_ = spec_version;
	bool ok = instance != XR_NULL_HANDLE && get_fn(instance, "xrEnumerateStereoCamerasDXR", &enumerate_) &&
	          get_fn(instance, "xrGetStereoCameraCalibrationDXR", &calib_) &&
	          get_fn(instance, "xrCreateStereoCameraStreamDXR", &create_) &&
	          get_fn(instance, "xrDestroyStereoCameraStreamDXR", &destroy_) &&
	          get_fn(instance, "xrStartStereoCameraStreamDXR", &start_) &&
	          get_fn(instance, "xrStopStereoCameraStreamDXR", &stop_) &&
	          get_fn(instance, "xrGetStereoCameraStreamInfoDXR", &info_) &&
	          get_fn(instance, "xrAcquireStereoCameraFrameDXR", &acquire_) &&
	          get_fn(instance, "xrGetStereoCameraStreamStatsDXR", &stream_stats_);
	if (ok) {
		get_fn(instance, "xrConvertTimeToTimespecTimeKHR", &time_to_timespec_);
	} else {
		LOGW("camera: no XR_DXR_stereo_camera on this runtime: no 3D camera source");
	}
	std::lock_guard<std::mutex> lk(mutex_);
	ctl_.set_extension_available(ok);
	publish_card_locked();
	return ok;
}

void
CameraStream::start(Facing facing)
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		ctl_.set_wanted(facing, mono_s());
		publish_card_locked();
	}
	if (thread_.joinable() || enumerate_ == nullptr) {
		return;
	}
	quit_ = false;
	finished_ = false;
	thread_ = std::thread([this] { run(); });
}

bool
CameraStream::stop(int max_wait_ms)
{
	quit_ = true;
	wake_cv_.notify_all();
	if (!thread_.joinable()) {
		return true;
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_wait_ms);
	while (!finished_ && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	if (finished_) {
		thread_.join();
		return true;
	}
	LOGW("camera: the worker is inside a runtime call that blocks (consent dialog): detached");
	thread_.detach();
	return false;
}

void
CameraStream::flip()
{
	std::lock_guard<std::mutex> lk(mutex_);
	ctl_.flip(mono_s());
	LOGW("camera: the user wants the %s camera", ctl_.wanted() == Facing::Front ? "front" : "rear");
	publish_card_locked();
	wake_cv_.notify_all();
}

void
CameraStream::set_wanted(Facing facing)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (ctl_.wanted() != facing) {
		ctl_.set_wanted(facing, mono_s());
		LOGW("camera: the user wants the %s camera", facing == Facing::Front ? "front" : "rear");
		publish_card_locked();
		wake_cv_.notify_all();
	}
}

CardAction
CameraStream::card_action()
{
	std::lock_guard<std::mutex> lk(mutex_);
	const CardAction a = ctl_.card_action(mono_s());
	publish_card_locked();
	wake_cv_.notify_all();
	return a;
}

void
CameraStream::set_gate(bool permission_granted, bool permission_permanently_denied, bool session_visible)
{
	std::lock_guard<std::mutex> lk(mutex_);
	ctl_.set_gates(permission_granted, permission_permanently_denied, session_visible);
	publish_card_locked();
	wake_cv_.notify_all();
}

void
CameraStream::on_event(const XrEventDataBuffer &ev)
{
	// Any thread: queue it. The worker owns the stream handles and decides.
	PendingEvent pe = {};
	if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STREAM_ENDED_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStreamEndedDXR *>(&ev);
		pe.kind = PendingEvent::Ended;
		pe.stream = e->stream;
		pe.value = (int32_t)e->reason;
	} else if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STATE_CHANGED_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStateChangedDXR *>(&ev);
		pe.kind = PendingEvent::State;
		pe.camera_id = e->cameraId;
		pe.value = (int32_t)e->state;
	} else {
		return;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	if (events_.size() < 64) {
		events_.push_back(pe);
	}
	wake_cv_.notify_all();
}

std::shared_ptr<const CpuStereoFrame>
CameraStream::latest() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return latest_;
}

CameraStats
CameraStream::stats() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return stats_;
}

void
CameraStream::publish_card_locked()
{
	const CameraCard c = ctl_.card();
	stats_.phase = c.phase;
	stats_.facing = ctl_.wanted();
	stats_.streaming_facing = ctl_.streaming_facing();
	stats_.open = ctl_.open();
	stats_.streaming = ctl_.streaming();
	stats_.card_message = c.visible ? c.message : std::string();
	stats_.card_action = c.visible ? c.action : std::string();
	stats_.card_on_action = (uint32_t)c.on_action;
	stats_.stream_generation = ctl_.stream_generation();
	if (c.phase != CameraPhase::Streaming) {
		latest_.reset(); // never a frozen picture under a card
	}
	// One WARN per state change, never per retry.
	const std::string line = std::string(phase_name(c.phase)) + (c.visible ? " | " + c.message : "");
	if (line != last_logged_) {
		last_logged_ = line;
		LOGW("camera: %s", line.c_str());
	}
	stats_.status = phase_name(c.phase);
}

void
CameraStream::set_status(const std::string &s)
{
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.status = s;
}

void
CameraStream::wait_ms(int ms)
{
	std::unique_lock<std::mutex> lk(wake_mutex_);
	wake_cv_.wait_for(lk, std::chrono::milliseconds(ms));
}

bool
CameraStream::blocking_call_begin(bool show_card_first)
{
	// Before the call that may raise the consent dialog, let the render loop
	// present the "Waiting for camera permission" card: nothing can be drawn
	// once the gate is taken (connection_gate.h). Measured on the tablet: 2
	// frames (~100 ms) left the screen black under the dialog; the card fades
	// in over 160 ms and the compositor adds its own latency, so wait for 24
	// presented frames (~0.4 s at 60 Hz), at most 0.6 s.
	if (show_card_first && frame_counter_ != nullptr) {
		const uint64_t f0 = frame_counter_->load();
		for (int i = 0; i < 60 && frame_counter_->load() < f0 + 24 && !quit_; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
	}
	if (conn_gate_ != nullptr) {
		conn_gate_->begin_blocking_call();
	}
	return true;
}

void
CameraStream::blocking_call_end()
{
	if (conn_gate_ != nullptr) {
		conn_gate_->end_blocking_call();
	}
}

bool
CameraStream::query_calibration(uint64_t camera_id, RectifiedCalibration *rc)
{
	XrStereoCameraCalibrationDXR cal = {XR_TYPE_STEREO_CAMERA_CALIBRATION_DXR};
	cal.output = XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
	blocking_call_begin(false); // a consent point too (§7.1), decided by the start before it
	const XrResult r = calib_(instance_, camera_id, &cal);
	blocking_call_end();
	if (XR_FAILED(r)) {
		LOGW("camera: rectified calibration -> %s (%d)", result_name(r), (int)r);
		return false;
	}
	rc->valid = true;
	rc->eye_w = (uint32_t)cal.eye[0].imageExtent.width;
	rc->eye_h = (uint32_t)cal.eye[0].imageExtent.height;
	rc->fx = cal.eye[0].fx;
	rc->fy = cal.eye[0].fy;
	rc->cx_left = cal.eye[0].cx;
	rc->cx_right = cal.eye[1].cx;
	rc->cy = cal.eye[0].cy;
	rc->baseline_mm = cal.baselineMm;
	LOGW("camera: rectified calibration %ux%u f=%.1f/%.1f cx=%.1f/%.1f cy=%.1f baseline %.2f mm", rc->eye_w,
	     rc->eye_h, rc->fx, rc->fy, rc->cx_left, rc->cx_right, rc->cy, rc->baseline_mm);
	return true;
}

OpenResult
CameraStream::open_stream(Facing want, double now)
{
	(void)now;
	uint32_t n = 0;
	XrResult r = enumerate_(instance_, system_, 0, &n, nullptr);
	if (XR_FAILED(r)) {
		return r == XR_ERROR_STEREO_CAMERA_DISABLED_DXR ? OpenResult::Disabled : OpenResult::Error;
	}
	if (n == 0) {
		return OpenResult::NoSource; // §2: also what "sharing off" looks like
	}
	std::vector<XrStereoCameraPropertiesDXR> props(n);
	std::vector<XrStereoCameraOrientationDXR> orient(n);
	for (uint32_t i = 0; i < n; i++) {
		props[i] = {XR_TYPE_STEREO_CAMERA_PROPERTIES_DXR};
		orient[i] = {XR_TYPE_STEREO_CAMERA_ORIENTATION_DXR};
		// Pre-set UNKNOWN: an older runtime leaves the chained struct untouched (§3).
		orient[i].frameOrientationDegrees = XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR;
		props[i].next = &orient[i];
	}
	r = enumerate_(instance_, system_, n, &n, props.data());
	if (XR_FAILED(r)) {
		return OpenResult::Error;
	}
	int pick = -1;
	std::string list;
	for (uint32_t i = 0; i < n; i++) {
		const auto &p = props[i];
		const int32_t o = orient[i].frameOrientationDegrees == XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR
		                      ? -1
		                      : (int32_t)orient[i].frameOrientationDegrees;
		char line[512];
		std::snprintf(line, sizeof(line),
		              "camera [%u] id=%llu \"%s\" flags=0x%llx eye=%dx%d baseline=%.1f mm hfov=%.1f orientation=%d "
		              "fmts=0x%llx transports=0x%llx\n",
		              i, (unsigned long long)p.cameraId, p.displayName, (unsigned long long)p.flags,
		              p.eyeExtent.width, p.eyeExtent.height, p.baselineMm, p.horizontalFovDeg, (int)o,
		              (unsigned long long)p.supportedFormats, (unsigned long long)p.supportedTransports);
		list += line;
		const bool front = (p.flags & XR_STEREO_CAMERA_USER_FACING_BIT_DXR) != 0;
		// A rectified-only consumer lists only cameras the runtime can rectify
		// (v7 RECTIFIABLE); before v7, natively rectified or calibrated.
		const bool rectifiable = spec_ >= 7 ? (p.flags & XR_STEREO_CAMERA_RECTIFIABLE_BIT_DXR) != 0
		                                    : (p.flags & (XR_STEREO_CAMERA_NATIVELY_RECTIFIED_BIT_DXR |
		                                                  XR_STEREO_CAMERA_CALIBRATED_BIT_DXR)) != 0;
		const bool nv12 = (p.supportedFormats & XR_STEREO_CAMERA_FORMAT_NV12_BIT_DXR) != 0;
		if (pick < 0 && front == (want == Facing::Front) && rectifiable && nv12 &&
		    p.state != XR_STEREO_CAMERA_STATE_UNAVAILABLE_DXR) {
			pick = (int)i;
		}
	}
	if (list != last_camera_list_) { // the list, once per change
		last_camera_list_ = list;
		LOGW("camera: the runtime lists %u camera(s):\n%s", n, list.c_str());
	}
	if (pick < 0) {
		return OpenResult::NoCameraOfFacing;
	}
	const auto &cam = props[pick];
	CameraInfo info;
	info.id = cam.cameraId;
	info.name = cam.displayName;
	info.flags = cam.flags;
	info.state = (int32_t)cam.state;
	info.eye_w = (uint32_t)cam.eyeExtent.width;
	info.eye_h = (uint32_t)cam.eyeExtent.height;
	info.max_rate = cam.maxFrameRate;
	info.baseline_mm = cam.baselineMm;
	info.hfov_deg = cam.horizontalFovDeg;
	info.orientation_deg = orient[pick].frameOrientationDegrees == XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR
	                           ? -1
	                           : (int32_t)orient[pick].frameOrientationDegrees;

	XrStereoCameraStreamCreateInfoDXR ci = {XR_TYPE_STEREO_CAMERA_STREAM_CREATE_INFO_DXR};
	ci.cameraId = cam.cameraId;
	ci.output = XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
	ci.format = XR_STEREO_CAMERA_FORMAT_NV12_DXR;
	ci.transport = XR_STEREO_CAMERA_TRANSPORT_SHARED_MEMORY_DXR;
	ci.maxFrameRate = 30.0f;
	XrStereoCameraStreamDXR stream = XR_NULL_HANDLE;
	r = create_(instance_, &ci, &stream);
	if (XR_FAILED(r)) {
		return open_result_of(r);
	}
	{
		std::lock_guard<std::mutex> lk(mutex_);
		ctl_.on_opening(mono_s());
		publish_card_locked();
	}
	const int64_t t0 = mono_ns();
	// May block for the consent dialog: the render thread stays off the shared
	// connection meanwhile (connection_gate.h).
	bool consent_known;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		consent_known = ctl_.consent_known();
	}
	blocking_call_begin(!consent_known); // show the waiting card first only when a dialog may come
	r = start_(stream);
	blocking_call_end();
	if (quit_) {
		return OpenResult::Error; // shutting down: no further OpenXR call (stop() may have detached us)
	}
	if (XR_FAILED(r)) {
		// Once per distinct failure, not per retry (the card's state change is logged too).
		const std::string why = std::string(cam.displayName) + ": " + result_name(r);
		if (why != last_start_failure_) {
			last_start_failure_ = why;
			LOGW("camera: start on \"%s\" -> %s (%d)", cam.displayName, result_name(r), (int)r);
		}
		destroy_(stream);
		return open_result_of(r);
	}
	last_start_failure_.clear();
	LOGW("camera: stream started on \"%s\" (%s) in %.0f ms", cam.displayName, want == Facing::Front ? "front" : "rear",
	     (mono_ns() - t0) / 1e6);

	RectifiedCalibration rc;
	query_calibration(cam.cameraId, &rc);

	XrStereoCameraStreamTransportDXR tr = {XR_TYPE_STEREO_CAMERA_STREAM_TRANSPORT_DXR};
	XrStereoCameraStreamInfoDXR si = {XR_TYPE_STEREO_CAMERA_STREAM_INFO_DXR};
	si.next = &tr;
	r = info_(stream, &si);
	if (XR_FAILED(r) || (int)tr.sectionHandle < 0 || tr.sectionSize == 0 || tr.slotCount == 0) {
		LOGW("camera: stream info -> %s", result_name(r));
		if (XR_SUCCEEDED(r)) {
			if ((int)tr.sectionHandle >= 0) {
				close((int)tr.sectionHandle);
			}
			if ((int)tr.wakeHandle >= 0) {
				close((int)tr.wakeHandle);
			}
		}
		stop_(stream);
		destroy_(stream);
		return OpenResult::Error;
	}
	void *map = mmap(nullptr, tr.sectionSize, PROT_READ, MAP_SHARED, (int)tr.sectionHandle, 0);
	if (map == MAP_FAILED) {
		LOGW("camera: cannot map the frame ring");
		close((int)tr.sectionHandle);
		if ((int)tr.wakeHandle >= 0) {
			close((int)tr.wakeHandle);
		}
		stop_(stream);
		destroy_(stream);
		return OpenResult::Error;
	}
	stream_ = stream;
	ended_stream_ = XR_NULL_HANDLE;
	camera_id_ = cam.cameraId;
	map_ = map;
	map_size_ = tr.sectionSize;
	slot_stride_ = tr.slotStride;
	slot_count_ = tr.slotCount;
	section_fd_ = (int)tr.sectionHandle;
	wake_fd_ = (int)tr.wakeHandle;
	calib_generation_ = 0;
	LOGW("camera: stream %dx%d fmt=%d output=%d rate cap %.1f; ring %u x %llu B", si.extent.width, si.extent.height,
	     (int)si.format, (int)si.output, si.maxFrameRate, tr.slotCount, (unsigned long long)tr.slotStride);
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.camera = info;
	stats_.calib = rc;
	stats_.extent_w = (uint32_t)si.extent.width;
	stats_.extent_h = (uint32_t)si.extent.height;
	stats_.frames = 0;
	stats_.index_gaps = 0;
	return OpenResult::Ok;
}

void
CameraStream::close_stream(double now)
{
	if (map_ != nullptr) {
		munmap(map_, map_size_);
		map_ = nullptr;
	}
	if (section_fd_ >= 0) {
		close(section_fd_);
		section_fd_ = -1;
	}
	if (wake_fd_ >= 0) {
		close(wake_fd_);
		wake_fd_ = -1;
	}
	if (stream_ != XR_NULL_HANDLE) {
		stop_(stream_);
		destroy_(stream_);
		stream_ = XR_NULL_HANDLE;
		LOGW("camera: stream closed");
	}
	camera_id_ = 0;
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.fps = 0;
	stats_.source_fps = stats_.service_delivered_fps = 0;
	ctl_.on_closed(now);
	latest_.reset();
	publish_card_locked();
}

void
CameraStream::handle_events(double now)
{
	std::deque<PendingEvent> evs;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		evs.swap(events_);
	}
	for (const PendingEvent &e : evs) {
		if (e.kind == PendingEvent::Ended) {
			const bool current = stream_ != XR_NULL_HANDLE && e.stream == stream_;
			const bool just_ended = stream_ == XR_NULL_HANDLE && ended_stream_ != XR_NULL_HANDLE &&
			                        e.stream == ended_stream_;
			if (!current && !just_ended) {
				continue; // a late event for an older stream: not this one's
			}
			LOGW("camera: the runtime ended the stream (reason %d)", (int)e.value);
			ended_stream_ = XR_NULL_HANDLE;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				ctl_.on_stream_ended(end_reason_of(e.value), now);
			}
			if (current) {
				close_stream(now);
			} else {
				std::lock_guard<std::mutex> lk(mutex_);
				publish_card_locked();
			}
		} else if (e.kind == PendingEvent::State) {
			if (stream_ == XR_NULL_HANDLE || e.camera_id != camera_id_) {
				continue;
			}
			std::lock_guard<std::mutex> lk(mutex_);
			stats_.camera.state = e.value;
			ctl_.on_camera_state(e.value);
			publish_card_locked();
		}
	}
}

void
CameraStream::run()
{
	uint64_t last_index = 0;
	int64_t window_t0 = 0;
	uint64_t window_frames = 0;
	double window_lat = 0;
	while (!quit_) {
		const double now = mono_s();
		handle_events(now);

		bool close_now = false, open_now = false;
		Facing want;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			close_now = stream_ != XR_NULL_HANDLE && ctl_.should_close();
			open_now = stream_ == XR_NULL_HANDLE && ctl_.should_open(now);
			want = ctl_.wanted();
		}
		if (close_now) {
			close_stream(now);
			continue;
		}
		if (stream_ == XR_NULL_HANDLE) {
			if (open_now) {
				const OpenResult res = open_stream(want, now);
				if (quit_) {
					break;
				}
				std::lock_guard<std::mutex> lk(mutex_);
				ctl_.on_open_result(res, want, mono_s());
				publish_card_locked();
				last_index = 0;
				window_t0 = mono_ns();
				window_frames = 0;
				window_lat = 0;
			} else {
				wait_ms(100);
			}
			continue;
		}

		if (wake_fd_ >= 0) {
			struct pollfd pfd = {wake_fd_, POLLIN, 0};
			if (poll(&pfd, 1, 100) > 0) {
				// POSIX wake = the read end of a non-blocking pipe, one byte per
				// published frame: drain it all, then acquire the newest.
				uint8_t buf[64];
				while (read(wake_fd_, buf, sizeof(buf)) > 0) {
				}
			}
		} else {
			wait_ms(5);
		}

		XrStereoCameraFrameDXR fr = {XR_TYPE_STEREO_CAMERA_FRAME_DXR};
		const XrResult r = acquire_(stream_, &fr);
		if (r == XR_ERROR_STEREO_CAMERA_STREAM_ENDED_DXR) {
			// The ENDED event carrying the reason (the user's Stop, ...) reaches us
			// through xrPollEvent on the render thread, often AFTER this. Do not
			// decide here: remember the handle and wait for its reason.
			ended_stream_ = stream_;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				ctl_.on_stream_ended_reason_pending(mono_s());
			}
			close_stream(mono_s());
			continue;
		}
		if (XR_FAILED(r)) {
			LOGW("camera: acquire -> %s", result_name(r));
			{
				std::lock_guard<std::mutex> lk(mutex_);
				ctl_.on_stream_ended(EndReason::Other, mono_s());
			}
			close_stream(mono_s());
			continue;
		}
		const int64_t tnow = mono_ns();
		if (r == XR_SUCCESS && fr.format == XR_STEREO_CAMERA_FORMAT_NV12_DXR) {
			FrameLayout lay;
			lay.section_size = map_size_;
			lay.slot_count = slot_count_;
			lay.slot_stride = slot_stride_;
			lay.slot = fr.slot;
			lay.width = (uint32_t)fr.extent.width;
			lay.height = (uint32_t)fr.extent.height;
			lay.pitch[0] = fr.rowPitch[0];
			lay.pitch[1] = fr.rowPitch[1];
			lay.offset[0] = fr.planeOffset[0];
			lay.offset[1] = fr.planeOffset[1];
			std::string why;
			if (!validate_nv12_layout(lay, &why)) {
				if (why != last_reject_) {
					last_reject_ = why;
					LOGW("camera: frame %llu rejected: %s", (unsigned long long)fr.frameIndex, why.c_str());
				}
				continue;
			}
			if (fr.calibrationGeneration != calib_generation_) {
				// The runtime's rectification changed: re-read its numbers.
				RectifiedCalibration rc;
				if (calib_generation_ != 0 && query_calibration(camera_id_, &rc)) {
					std::lock_guard<std::mutex> lk(mutex_);
					stats_.calib = rc;
				}
				calib_generation_ = fr.calibrationGeneration;
			}
			// A free pool entry (explicitly not referenced by anyone).
			PoolEntry *entry = nullptr;
			for (auto &p : pool_) {
				if (!p->busy.load()) {
					entry = p.get();
					break;
				}
			}
			if (entry == nullptr) {
				if (pool_.size() >= 6) {
					continue; // every buffer is still being read: skip this frame
				}
				pool_.push_back(std::make_unique<PoolEntry>());
				entry = pool_.back().get();
			}
			CpuStereoFrame &f = entry->frame;
			const uint8_t *slot = (const uint8_t *)map_ + (size_t)fr.slot * slot_stride_;
			const size_t ysz = (size_t)nv12_plane_bytes(lay, 0);
			const size_t uvsz = (size_t)nv12_plane_bytes(lay, 1);
			f.data.resize(ysz + uvsz);
			std::memcpy(f.data.data(), slot + fr.planeOffset[0], ysz);
			std::memcpy(f.data.data() + ysz, slot + fr.planeOffset[1], uvsz);
			f.width = lay.width;
			f.height = lay.height;
			f.y_pitch = fr.rowPitch[0];
			f.uv_pitch = fr.rowPitch[1];
			f.uv_offset = ysz;
			f.rectified = fr.output == XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
			f.calib_generation = fr.calibrationGeneration;
			f.time.frame_index = fr.frameIndex;
			f.time.exposure_time = fr.captureTimeIsExposure == XR_TRUE;
			int64_t cap_ns = 0;
			if (time_to_timespec_ != nullptr) {
				struct timespec ts = {};
				auto fn = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(time_to_timespec_);
				if (XR_SUCCEEDED(fn(instance_, fr.captureTime, &ts))) {
					cap_ns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
				}
			}
			// One stamp per pair in this transport: both lenses get it.
			f.time.left_ns = f.time.right_ns = cap_ns;
			if (cap_ns > 0) {
				window_lat += (double)(tnow - cap_ns) / 1e6;
			}

			std::lock_guard<std::mutex> lk(mutex_);
			const bool first = !ctl_.streaming();
			ctl_.on_first_frame();
			f.stream_generation = ctl_.stream_generation();
			if (first) {
				LOGW("camera: first frame %ux%u pitch %u/%u output=%s exposure-time=%d", f.width, f.height, f.y_pitch,
				     f.uv_pitch, f.rectified ? "RECTIFIED" : "RAW", (int)f.time.exposure_time);
			}
			if (last_index != 0 && fr.frameIndex > last_index + 1) {
				stats_.index_gaps += fr.frameIndex - last_index - 1;
			}
			last_index = fr.frameIndex;
			stats_.frames++;
			window_frames++;
			// Published with its own control block: the entry is free again when
			// the last reader lets go.
			entry->busy = true;
			latest_ = std::shared_ptr<const CpuStereoFrame>(&entry->frame, [entry](const CpuStereoFrame *) {
				entry->busy = false;
			});
			publish_card_locked();
		}
		if (tnow - window_t0 >= 1000000000LL) {
			XrStereoCameraStreamStatsDXR st = {XR_TYPE_STEREO_CAMERA_STREAM_STATS_DXR};
			const bool have = XR_SUCCEEDED(stream_stats_(stream_, &st));
			std::lock_guard<std::mutex> lk(mutex_);
			const double secs = (double)(tnow - window_t0) / 1e9;
			stats_.fps = (float)(window_frames / secs);
			stats_.mean_latency_ms = window_frames ? (float)(window_lat / window_frames) : 0.0f;
			if (have) {
				stats_.source_fps = st.sourceFrameRate;
				stats_.service_delivered_fps = st.deliveredFrameRate;
			}
			LOGI("camera: %.1f fps acquired (service: source %.1f, delivered %.1f), latency %.1f ms, gaps %llu",
			     stats_.fps, stats_.source_fps, stats_.service_delivered_fps, stats_.mean_latency_ms,
			     (unsigned long long)stats_.index_gaps);
			window_t0 = tnow;
			window_frames = 0;
			window_lat = 0;
		}
	}
	if (!quit_ || stream_ != XR_NULL_HANDLE) {
		close_stream(mono_s());
	}
	finished_ = true;
}

} // namespace dxrcam
