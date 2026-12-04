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

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <sys/system_properties.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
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

//! A debug switch: `adb shell setprop <name> <value>` (Android only).
bool
sysprop_is(const char *name, const char *value)
{
#ifdef __ANDROID__
	char v[PROP_VALUE_MAX] = {0};
	__system_property_get(name, v);
	return std::strcmp(v, value) == 0;
#else
	(void)name;
	(void)value;
	return false;
#endif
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
	case XR_ERROR_STEREO_CAMERA_CONTROL_HELD_DXR: return "controls held by another app";
	case XR_SUCCESS: return "ok";
	case XR_ERROR_CALL_ORDER_INVALID: return "call order invalid";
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
	case XR_STEREO_CAMERA_STREAM_END_REASON_TRANSPORT_LOST_DXR: return EndReason::TransportLost;
	default: return EndReason::Other;
	}
}

//! @p consent_known: a start of this run was allowed, so the runtime answers
//! from that decision and no dialog comes (XR_DXR_stereo_camera §7.1 rows 7 / 8).
const char *
phase_name(CameraPhase p, bool consent_known)
{
	switch (p) {
	case CameraPhase::Starting: return "starting";
	case CameraPhase::WaitingForPermission: return "waiting for the CAMERA permission";
	case CameraPhase::WaitingForRuntime:
		return consent_known ? "opening (consent already given)" : "waiting for the runtime (consent dialog)";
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

std::vector<ListedCamera>
list_cameras_for_layout(XrInstance instance, XrSystemId system)
{
	std::vector<ListedCamera> out;
	PFN_xrEnumerateStereoCamerasDXR enumerate = nullptr;
	if (instance == XR_NULL_HANDLE || !get_fn(instance, "xrEnumerateStereoCamerasDXR", &enumerate)) {
		return out;
	}
	uint32_t n = 0;
	if (XR_FAILED(enumerate(instance, system, 0, &n, nullptr)) || n == 0) {
		return out;
	}
	std::vector<XrStereoCameraPropertiesDXR> props(n);
	std::vector<XrStereoCameraOrientationDXR> orient(n);
	for (uint32_t i = 0; i < n; i++) {
		props[i] = {XR_TYPE_STEREO_CAMERA_PROPERTIES_DXR};
		orient[i] = {XR_TYPE_STEREO_CAMERA_ORIENTATION_DXR};
		orient[i].frameOrientationDegrees = XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR; // see open_stream
		props[i].next = &orient[i];
	}
	if (XR_FAILED(enumerate(instance, system, n, &n, props.data()))) {
		return out;
	}
	for (uint32_t i = 0; i < n; i++) {
		if (props[i].state == XR_STEREO_CAMERA_STATE_UNAVAILABLE_DXR) {
			continue;
		}
		ListedCamera c;
		c.facing = (props[i].flags & XR_STEREO_CAMERA_USER_FACING_BIT_DXR) != 0 ? Facing::Front : Facing::Rear;
		c.eye_w = (uint32_t)props[i].eyeExtent.width;
		c.eye_h = (uint32_t)props[i].eyeExtent.height;
		c.orientation_deg = orient[i].frameOrientationDegrees == XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR
		                        ? -1
		                        : (int32_t)orient[i].frameOrientationDegrees;
		out.push_back(c);
	}
	return out;
}

GpuStereoFrame::~GpuStereoFrame()
{
	for (uint32_t e = 0; e < 2; e++) {
		const int fd = acquire_fd[e].exchange(-1);
		if (fd >= 0) {
			close(fd); // nobody waited on it: ours to close
		}
	}
	if (sched) {
		sched->retire(serial, frame_index, last_use.load());
	}
#ifdef __ANDROID__
	for (void *b : buffer) {
		if (b != nullptr) {
			AHardwareBuffer_release((AHardwareBuffer *)b);
		}
	}
#endif
}

CameraStream::CameraStream()
{
	sched_ = std::make_shared<ReleaseScheduler>([](int fd) { return fcntl(fd, F_DUPFD_CLOEXEC, 0); },
	                                            [](int fd) { close(fd); }, [this] { wake_worker(); });
}

CameraStream::~CameraStream()
{
	sched_->set_on_ready(nullptr); // frames still referenced elsewhere may retire after this object
	stop(2000);
	for (int &fd : self_wake_) {
		if (fd >= 0) {
			close(fd);
			fd = -1;
		}
	}
}

void
CameraStream::wake_worker()
{
	wake_cv_.notify_all();
	if (self_wake_[1] >= 0) {
		const uint8_t b = 1;
		(void)!write(self_wake_[1], &b, 1); // full pipe: a wake is pending anyway
	}
}

bool
CameraStream::init(XrInstance instance, XrSystemId system, uint32_t spec_version)
{
	instance_ = instance;
	system_ = system;
	spec_ = spec_version;
	if (self_wake_[0] < 0 && pipe2(self_wake_, O_NONBLOCK | O_CLOEXEC) != 0) {
		self_wake_[0] = self_wake_[1] = -1; // the worker then wakes with its frames only
	}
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
		// Spec v8: modes + controls (+ stills, the capture stage's). A v7 runtime
		// has none of them: today's runtime-rectified path then.
		v8_ = spec_version >= 8 && get_fn(instance, "xrEnumerateStereoCameraModesDXR", &modes_) &&
		      get_fn(instance, "xrSetStereoCameraControlsDXR", &set_controls_) &&
		      get_fn(instance, "xrReleaseStereoCameraControlsDXR", &release_controls_);
		stills_ = v8_ && get_fn(instance, "xrRequestStereoCameraStillDXR", &request_still_) &&
		          get_fn(instance, "xrAcquireStereoCameraStillDXR", &acquire_still_) &&
		          get_fn(instance, "xrReleaseStereoCameraStillDXR", &release_still_);
		// Spec v9: GPU-buffer delivery (§5.10). Knowing the structs promises
		// nothing: each camera says whether it offers them (open_stream).
		v9_ = v8_ && spec_version >= 9 && get_fn(instance, "xrReleaseStereoCameraFrameDXR", &release_frame_);
		LOGW("camera: GPU-buffer frames %s", v9_ ? "known to the runtime (spec v9): asked for where a camera offers them"
		                                         : "not known to the runtime: shared memory only");
		LOGW("camera: stills %s", stills_ ? "offered (spec v8 still request)" : "not offered: a still is a stream frame");
		LOGW("camera: XR_DXR_stereo_camera spec %u: %s", spec_version,
		     v8_ ? "v8 (modes, controls, capture results): RAW frames rectified by the app"
		         : "before v8: the runtime's rectified stream");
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
	{
		std::lock_guard<std::mutex> lk(mutex_);
		ctl_.flip(mono_s());
		LOGW("camera: the user wants the %s camera", ctl_.wanted() == Facing::Front ? "front" : "rear");
		publish_card_locked();
	}
	wake_worker(); // now, not at the next frame's wake
}

void
CameraStream::set_wanted(Facing facing)
{
	bool changed = false;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (ctl_.wanted() != facing) {
			ctl_.set_wanted(facing, mono_s());
			LOGW("camera: the user wants the %s camera", facing == Facing::Front ? "front" : "rear");
			publish_card_locked();
			changed = true;
		}
	}
	if (changed) {
		wake_worker(); // now, not at the next frame's wake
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
CameraStream::set_stream_size(StreamSize size)
{
	std::lock_guard<std::mutex> lk(mutex_);
	stream_size_ = size;
	wake_cv_.notify_all();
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
	} else if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STILL_READY_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStillReadyDXR *>(&ev);
		pe.kind = PendingEvent::StillReady;
		pe.stream = e->stream;
		pe.camera_id = e->requestId;
	} else if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STILL_FAILED_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStillFailedDXR *>(&ev);
		pe.kind = PendingEvent::StillFailed;
		pe.stream = e->stream;
		pe.camera_id = e->requestId;
		pe.value = (int32_t)e->result;
	} else {
		return;
	}
	std::lock_guard<std::mutex> lk(mutex_);
	if (events_.size() < 64) {
		events_.push_back(pe);
	}
	wake_worker();
}

std::shared_ptr<const CpuStereoFrame>
CameraStream::held() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (held_ != nullptr && mono_s() - held_since_ > kHeldMaxS) {
		return nullptr; // whatever keeps the next stream away, not a still picture for ever
	}
	return held_;
}

void
CameraStream::set_state_dir(const std::string &dir)
{
	std::lock_guard<std::mutex> lk(mutex_);
	consent_marker_ = dir.empty() ? std::string() : dir + "/camera_allowed";
	if (!consent_marker_.empty() && access(consent_marker_.c_str(), F_OK) == 0) {
		consent_marker_written_ = true;
		ctl_.set_consent_known(true);
		LOGW("camera: a start was allowed in an earlier run: the first start shows \"starting\", not the permission card");
	}
}

std::shared_ptr<const CpuStereoFrame>
CameraStream::latest() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return latest_;
}

std::shared_ptr<const GpuStereoFrame>
CameraStream::latest_gpu() const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return latest_gpu_;
}

void
CameraStream::gpu_unusable(uint64_t serial, const char *why, bool permanent)
{
	if (serial == 0 || gpu_failed_serial_.exchange(serial) == serial) {
		return; // once per stream
	}
	gpu_failed_permanent_ = permanent;
	LOGW("camera: GPU-buffer frames of stream #%llu cannot be shown: %s; back to shared memory%s",
	     (unsigned long long)serial, why, permanent ? " for this run" : "");
	wake_worker();
}

TransportEnv
CameraStream::transport_env() const
{
	TransportEnv env;
	env.runtime_v9 = v9_;
	env.camera_offers = cam_offers_gpu_;
	env.raw_output = raw_ && cam_gpu_raw_;
	env.app_can_import = gpu_import_ok_.load();
	env.app_enabled = app_gpu_enabled_;
	env.cpu_frames_needed = cpu_needed_.load();
	return env;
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
	stats_.consent_dialog_possible = c.phase == CameraPhase::WaitingForRuntime && !ctl_.consent_known();
	stats_.busy = c.visible && c.busy;
	if (!stats_.busy) {
		held_.reset(); // streaming again, or the camera needs the user: nothing held under either
	}
	// What the next run starts from (set_state_dir): written once a start was
	// allowed, removed when the runtime refuses.
	if (!consent_marker_.empty() && ctl_.consent_known() != consent_marker_written_) {
		consent_marker_written_ = ctl_.consent_known();
		if (consent_marker_written_) {
			const int fd = ::open(consent_marker_.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
			if (fd >= 0) {
				close(fd);
			}
		} else {
			unlink(consent_marker_.c_str());
		}
	}
	stats_.can_flip = ctl_.can_flip();
	stats_.has_front = ctl_.has_facing(Facing::Front);
	if (c.phase != CameraPhase::Streaming) {
		latest_.reset(); // never a frozen picture under a card
	}
	// One WARN per state change, never per retry.
	const char *pname = phase_name(c.phase, ctl_.consent_known());
	const std::string line = std::string(pname) + (c.visible ? " | " + c.message : "");
	if (line != last_logged_) {
		last_logged_ = line;
		LOGW("camera: %s", line.c_str());
	}
	stats_.status = pname;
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
CameraStream::blocking_call_begin(const char *what, bool may_prompt)
{
	// Before a call that may raise the consent dialog, let the render loop
	// present the "Waiting for camera permission" card: nothing can be drawn
	// once the gate is taken (connection_gate.h). Measured on the tablet: 2
	// frames (~100 ms) left the screen black under the dialog; the card fades
	// in over 160 ms and the compositor adds its own latency, so wait for 24
	// presented frames (~0.4 s at 60 Hz), at most 0.6 s. A call that cannot
	// prompt (consent already given in this run) goes straight on: the frame
	// loop waits it out as a round trip.
	if (may_prompt && frame_counter_ != nullptr) {
		const uint64_t f0 = frame_counter_->load();
		for (int i = 0; i < 60 && frame_counter_->load() < f0 + 24 && !quit_; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
	}
	if (conn_gate_ != nullptr) {
		conn_gate_->begin_blocking_call(what, may_prompt);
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
	// A consent point too (§7.1), but only ever called after a start of this
	// stream was allowed: answered from that decision, no dialog.
	blocking_call_begin("xrGetStereoCameraCalibrationDXR", false);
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
	rc->source = (uint32_t)cal.source; // spec v8; a v7 runtime leaves the 0 (UNKNOWN) we set
	LOGW("camera: rectified calibration %ux%u f=%.1f/%.1f cx=%.1f/%.1f cy=%.1f baseline %.2f mm", rc->eye_w,
	     rc->eye_h, rc->fx, rc->fy, rc->cx_left, rc->cx_right, rc->cy, rc->baseline_mm);
	return true;
}

bool
CameraStream::query_raw_calibration(uint64_t camera_id, const ModeDesc *mode, RawCalibration *out)
{
	XrStereoCameraStreamModeInfoDXR mi = {XR_TYPE_STEREO_CAMERA_STREAM_MODE_INFO_DXR};
	XrStereoCameraCalibrationDXR cal = {XR_TYPE_STEREO_CAMERA_CALIBRATION_DXR};
	cal.output = XR_STEREO_CAMERA_OUTPUT_RAW_DXR;
	if (mode != nullptr && mode->w > 0) {
		// The numbers of frames of exactly this mode (spec §5.5).
		mi.eyeExtent = {(int32_t)mode->w, (int32_t)mode->h};
		cal.next = &mi;
	}
	// The service's online vertical refinement (spec §5.9), read with it. A
	// runtime before it leaves the struct untouched: flags 0 = none.
	XrStereoCameraVerticalRefinementDXR ref = {XR_TYPE_STEREO_CAMERA_VERTICAL_REFINEMENT_DXR};
	if (refinement_chain_ok_) {
		ref.next = const_cast<void *>(cal.next);
		cal.next = &ref;
	}
	bool consent_known;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		consent_known = ctl_.consent_known();
	}
	// A consent point (§7.1): the dialog may come here before the first allowed
	// start; a re-read on a generation bump is answered from the stored decision.
	blocking_call_begin("xrGetStereoCameraCalibrationDXR (RAW)", !consent_known);
	last_calib_result_ = calib_(instance_, camera_id, &cal);
	if (last_calib_result_ == XR_ERROR_VALIDATION_FAILURE && refinement_chain_ok_) {
		// A runtime that refuses the unknown chained struct: ask without it.
		LOGW("camera: the runtime refused the chained vertical refinement: reading the calibration without it");
		refinement_chain_ok_ = false;
		cal.next = ref.next;
		ref.flags = 0;
		last_calib_result_ = calib_(instance_, camera_id, &cal);
	}
	blocking_call_end();
	if (XR_FAILED(last_calib_result_)) {
		LOGW("camera: RAW calibration -> %s (%d)", result_name(last_calib_result_), (int)last_calib_result_);
		return false;
	}
	RawCalibration &c = *out;
	c = RawCalibration();
	c.valid = true;
	c.source = (uint32_t)cal.source; // spec v8; 0 (UNKNOWN) from a v7 runtime
	c.width = (uint32_t)cal.eye[0].imageExtent.width;
	c.height = (uint32_t)cal.eye[0].imageExtent.height;
	for (int e = 0; e < 2; e++) {
		const XrStereoCameraIntrinsicsDXR &k = cal.eye[e];
		c.eye[e].fx = k.fx;
		c.eye[e].fy = k.fy;
		c.eye[e].cx = k.cx;
		c.eye[e].cy = k.cy;
		c.eye[e].model = (LensModel)(uint32_t)k.model;
		for (int i = 0; i < 8; i++) {
			c.eye[e].k[i] = k.coefficients[i];
		}
		if ((uint32_t)k.imageExtent.width != c.width || (uint32_t)k.imageExtent.height != c.height) {
			// Both eyes are given at one size by contract; carry the right one over if not.
			c.eye[e] = lens_rescaled(c.eye[e], (uint32_t)k.imageExtent.width, (uint32_t)k.imageExtent.height,
			                         c.width, c.height);
		}
	}
	const float q[4] = {cal.rightFromLeft.orientation.x, cal.rightFromLeft.orientation.y,
	                    cal.rightFromLeft.orientation.z, cal.rightFromLeft.orientation.w};
	const float p[3] = {cal.rightFromLeft.position.x, cal.rightFromLeft.position.y, cal.rightFromLeft.position.z};
	extrinsics_from_right_pose(q, p, c.R, c.T_mm);
	// The refinement, and whether to apply it (refinement.h).
	RefinementReport &rr = refinement_;
	rr = RefinementReport();
	rr.present = refinement_chain_ok_ && (ref.flags != 0 || ref.windowCount != 0 || ref.matchCount != 0 ||
	                                      ref.rectifyingRotation[0].w != 0.0f);
	rr.valid = (ref.flags & XR_STEREO_CAMERA_VERTICAL_REFINEMENT_VALID_BIT_DXR) != 0;
	rr.A = ref.verticalOffset;
	rr.B = ref.verticalSlope;
	for (int e = 0; e < 2; e++) {
		rr.rot[e][0] = ref.rectifyingRotation[e].x;
		rr.rot[e][1] = ref.rectifyingRotation[e].y;
		rr.rot[e][2] = ref.rectifyingRotation[e].z;
		rr.rot[e][3] = ref.rectifyingRotation[e].w;
	}
	rr.measured_w = (uint32_t)ref.measuredEyeExtent.width;
	rr.measured_h = (uint32_t)ref.measuredEyeExtent.height;
	rr.measured_f = ref.measuredFocalLength;
	rr.residual_px = ref.residualPx;
	rr.matches = ref.matchCount;
	rr.windows = ref.windowCount;
	rr.updates = ref.updateCount;
	rr.paused = (ref.flags & XR_STEREO_CAMERA_VERTICAL_REFINEMENT_PAUSED_BIT_DXR) != 0;
	rr = refinement_memory_.choose(camera_id, rr); // paused: the last fit read for this camera, if any
	std::string rwhy;
	RefinementPolicy policy;
#ifdef __ANDROID__
	{
		// Debug: `setprop debug.dxrcam.refine_min_matches N` (device checks in a dark room).
		char v[PROP_VALUE_MAX] = {0};
		__system_property_get("debug.dxrcam.refine_min_matches", v);
		if (v[0] != 0) {
			policy.min_matches = (uint32_t)std::atoi(v);
		}
	}
#endif
	if (refinement_accepted(rr, policy, &rwhy)) {
		c.vc.valid = true;
		c.vc.A = rr.A;
		c.vc.B = rr.B;
		for (int e = 0; e < 2; e++) {
			rotation_from_quat(rr.rot[e], c.vc.rot[e]);
		}
	}
	const std::string rl = describe(rr) + " -> " + rwhy;
	if (rl != last_refinement_log_) { // once per change
		last_refinement_log_ = rl;
		LOGW("camera: vertical refinement: %s", rl.c_str());
	}
	LOGW("camera: RAW calibration %ux%u model %d/%d; L f=%.2f/%.2f c=%.2f/%.2f k=[%.5f %.5f %.5f %.5f %.5f %.5f %.5f "
	     "%.5f]; R f=%.2f/%.2f c=%.2f/%.2f k=[%.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f]; right camera in the left frame "
	     "q=(%.6f %.6f %.6f %.6f) p=(%.3f %.3f %.3f) mm; baseline %.3f mm",
	     c.width, c.height, (int)cal.eye[0].model, (int)cal.eye[1].model, c.eye[0].fx, c.eye[0].fy, c.eye[0].cx,
	     c.eye[0].cy, c.eye[0].k[0], c.eye[0].k[1], c.eye[0].k[2], c.eye[0].k[3], c.eye[0].k[4], c.eye[0].k[5],
	     c.eye[0].k[6], c.eye[0].k[7], c.eye[1].fx, c.eye[1].fy, c.eye[1].cx, c.eye[1].cy, c.eye[1].k[0],
	     c.eye[1].k[1], c.eye[1].k[2], c.eye[1].k[3], c.eye[1].k[4], c.eye[1].k[5], c.eye[1].k[6], c.eye[1].k[7], q[0],
	     q[1], q[2], q[3], p[0] * 1000, p[1] * 1000, p[2] * 1000, cal.baselineMm);
	return true;
}

namespace {

RectifiedCalibration
rectified_from(const Rectification &r)
{
	RectifiedCalibration c;
	c.valid = r.valid;
	c.eye_w = r.width;
	c.eye_h = r.height;
	c.fx = c.fy = (float)r.f;
	c.cx_left = c.cx_right = (float)r.cx;
	c.cy = (float)r.cy;
	c.baseline_mm = (float)r.baseline_mm;
	c.generation = r.generation;
	return c;
}

} // namespace

namespace {

bool
same_raw_geometry(const RawCalibration &a, const RawCalibration &b)
{
	if (a.width != b.width || a.height != b.height) {
		return false;
	}
	for (int e = 0; e < 2; e++) {
		const Lens &x = a.eye[e], &y = b.eye[e];
		if (x.fx != y.fx || x.fy != y.fy || x.cx != y.cx || x.cy != y.cy || x.model != y.model) {
			return false;
		}
		for (int i = 0; i < 8; i++) {
			if (x.k[i] != y.k[i]) {
				return false;
			}
		}
	}
	for (int i = 0; i < 9; i++) {
		if (a.R[i] != b.R[i]) {
			return false;
		}
	}
	return a.T_mm[0] == b.T_mm[0] && a.T_mm[1] == b.T_mm[1] && a.T_mm[2] == b.T_mm[2];
}

} // namespace

void
CameraStream::apply_new_calibration(const RawCalibration &rcal, uint32_t generation)
{
	// Only the vertical correction moved: keep the pinhole (no zoom) and ease
	// the rows from where they are to the new estimate. Anything else (new
	// intrinsics or extrinsics, or a border the kept pinhole would break):
	// rebuild the rectification and switch at once.
	if (rect_ && rect_->valid && same_raw_geometry(rcal, raw_cal_) && !rcal.vc.valid && !rect_->corrected) {
		// Nothing the app applies changed (e.g. an estimate it does not trust yet).
		raw_cal_ = rcal;
		std::lock_guard<std::mutex> lk(mutex_);
		stats_.refinement = refinement_;
		stats_.refinement_applied = false;
		return;
	}
	if (rect_ && rect_->valid && same_raw_geometry(rcal, raw_cal_)) {
		Rectification base = *rect_;
		if (rcal.vc.valid) {
			if (!rect_->corrected) {
				base.rot_deviation_rad = std::max(rotation_angle_between(rcal.vc.rot[0], base.rot[0]),
				                                  rotation_angle_between(rcal.vc.rot[1], base.rot[1]));
			}
			std::memcpy(base.rot, rcal.vc.rot, sizeof(base.rot)); // the correction's own frame
		}
		const float ta = rcal.vc.valid ? (float)rcal.vc.A : 0.0f, tb = rcal.vc.valid ? (float)rcal.vc.B : 0.0f;
		const float fa = (float)rect_->v_offset, fb = (float)rect_->v_slope;
		Rectification end, mid;
		if (rectification_with_correction(base, ta, tb, &end) &&
		    rectification_with_correction(base, 0.5f * (fa + ta), 0.5f * (fb + tb), &mid)) {
			base.generation = generation;
			ramp_base_ = base;
			ramp_.start(fa, fb, ta, tb);
			raw_cal_ = rcal;
			LOGW("camera: calibration generation %u: vertical refinement %+.2f px -> %+.2f px (eased in)", generation,
			     fa * base.f, ta * base.f);
			std::lock_guard<std::mutex> lk(mutex_);
			stats_.raw_calib = rcal;
			stats_.refinement = refinement_;
			stats_.refinement_applied = rcal.vc.valid;
			return;
		}
	}
	Rectification rect;
	std::string why;
	if (!compute_rectification(rcal, mode_.w, mode_.h, RectifyOptions(), &rect, &why)) {
		LOGW("camera: calibration generation %u: cannot rebuild the rectification (%s); keeping the previous one",
		     generation, why.c_str());
		return;
	}
	rect.generation = generation;
	ramp_ = CorrectionRamp();
	rect_ = std::make_shared<const Rectification>(rect);
	raw_cal_ = rcal;
	LOGW("camera: calibration generation %u: %s", generation, describe(rect).c_str());
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.raw_calib = rcal;
	stats_.rect = rect;
	stats_.calib = rectified_from(rect);
	stats_.refinement = refinement_;
	stats_.refinement_applied = rcal.vc.valid;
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
	std::vector<XrStereoCameraControlCapabilitiesDXR> caps(n);
	std::vector<XrStereoCameraHardwareBufferCapabilitiesDXR> hbc(n);
	for (uint32_t i = 0; i < n; i++) {
		hbc[i] = {XR_TYPE_STEREO_CAMERA_HARDWARE_BUFFER_CAPABILITIES_DXR}; // zeroed: no GPU buffers
		props[i] = {XR_TYPE_STEREO_CAMERA_PROPERTIES_DXR};
		orient[i] = {XR_TYPE_STEREO_CAMERA_ORIENTATION_DXR};
		caps[i] = {XR_TYPE_STEREO_CAMERA_CONTROL_CAPABILITIES_DXR};
		// Pre-set UNKNOWN: an older runtime leaves the chained struct untouched (§3).
		orient[i].frameOrientationDegrees = XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR;
		// 0 would read "fixed at infinity" (§5.6).
		caps[i].defaultFocusDistanceDiopters = XR_STEREO_CAMERA_FOCUS_DISTANCE_UNKNOWN_DXR;
		props[i].next = &orient[i];
		orient[i].next = v8_ ? &caps[i] : nullptr;
		caps[i].next = v9_ ? &hbc[i] : nullptr;
	}
	r = enumerate_(instance_, system_, n, &n, props.data());
	if (XR_FAILED(r)) {
		return OpenResult::Error;
	}
	const bool force_rectified = sysprop_is("debug.dxrcam.path", "rectified");
	if (want != last_facing_) {
		// The user chose a camera: modes refused before may be fine now.
		refused_modes_.clear();
		last_facing_ = want;
	}
	std::vector<int> cands;
	std::vector<PathFacts> cand_facts(n);
	bool listed_front = false, listed_rear = false;
	std::string list;
	for (uint32_t i = 0; i < n; i++) {
		const auto &p = props[i];
		const int32_t o = orient[i].frameOrientationDegrees == XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR
		                      ? -1
		                      : (int32_t)orient[i].frameOrientationDegrees;
		char line[768];
		int len = std::snprintf(line, sizeof(line),
		                        "camera [%u] id=%llu \"%s\" flags=0x%llx eye=%dx%d rate=%.2f baseline=%.1f mm hfov=%.1f "
		                        "orientation=%d fmts=0x%llx transports=0x%llx",
		                        i, (unsigned long long)p.cameraId, p.displayName, (unsigned long long)p.flags,
		                        p.eyeExtent.width, p.eyeExtent.height, p.maxFrameRate, p.baselineMm,
		                        p.horizontalFovDeg, (int)o, (unsigned long long)p.supportedFormats,
		                        (unsigned long long)p.supportedTransports);
		if (v8_ && len > 0 && len < (int)sizeof(line)) {
			const auto &k = caps[i];
			len += std::snprintf(line + len, sizeof(line) - len,
			                     " controls=0x%llx focus-modes=0x%llx nearest=%.2f D calibration=%d EV %+.2f..%+.2f "
			                     "step %.3f default-focus=%.3f D",
			                     (unsigned long long)k.supportedControls, (unsigned long long)k.supportedFocusModes,
			                     k.minFocusDistanceDiopters, (int)k.focusDistanceCalibration,
			                     k.exposureCompensationMinEv, k.exposureCompensationMaxEv,
			                     k.exposureCompensationStepEv, k.defaultFocusDistanceDiopters);
		}
		if (v9_ && len > 0 && len < (int)sizeof(line)) {
			len += std::snprintf(line + len, sizeof(line) - len, " gpu-buffers=%s outputs=0x%llx max-held=%u",
			                     (p.supportedTransports & XR_STEREO_CAMERA_TRANSPORT_AHARDWAREBUFFER_BIT_DXR) ? "yes" : "no",
			                     (unsigned long long)hbc[i].supportedOutputs, hbc[i].maxHeldFrames);
		}
		list += line;
		list += '\n';
		const bool front = (p.flags & XR_STEREO_CAMERA_USER_FACING_BIT_DXR) != 0;
		// A rectified-only consumer lists only cameras the runtime can rectify
		// (v7 RECTIFIABLE); before v7, natively rectified or calibrated.
		const bool rectifiable = spec_ >= 7 ? (p.flags & XR_STEREO_CAMERA_RECTIFIABLE_BIT_DXR) != 0
		                                    : (p.flags & (XR_STEREO_CAMERA_NATIVELY_RECTIFIED_BIT_DXR |
		                                                  XR_STEREO_CAMERA_CALIBRATED_BIT_DXR)) != 0;
		// v8: a calibrated camera the app may rectify itself, from its RAW frames
		// (usable only if the app's rectifier accepts its calibration: below).
		PathFacts &pf = cand_facts[i];
		pf.v8 = v8_;
		pf.force_rectified = force_rectified;
		pf.calibrated = (p.flags & XR_STEREO_CAMERA_CALIBRATED_BIT_DXR) != 0;
		pf.natively_rectified = (p.flags & XR_STEREO_CAMERA_NATIVELY_RECTIFIED_BIT_DXR) != 0;
		pf.rectifiable = rectifiable;
		const bool nv12 = (p.supportedFormats & XR_STEREO_CAMERA_FORMAT_NV12_BIT_DXR) != 0;
		const bool known_unusable =
		    std::find(unusable_ids_.begin(), unusable_ids_.end(), p.cameraId) != unusable_ids_.end();
		const bool usable = (rectifiable || raw_path_possible(pf)) && nv12 && !known_unusable &&
		                    p.state != XR_STEREO_CAMERA_STATE_UNAVAILABLE_DXR;
		if (usable) {
			(front ? listed_front : listed_rear) = true;
		}
		if (usable && front == (want == Facing::Front)) {
			cands.push_back((int)i);
		}
	}
	if (list != last_camera_list_) { // the list, once per change
		last_camera_list_ = list;
		LOGW("camera: the runtime lists %u camera(s):\n%s", n, list.c_str());
	}
	{
		// Which facings exist decides the flip button and, on a device with one
		// facing, the camera that opens (camera_controller.h).
		std::lock_guard<std::mutex> lk(mutex_);
		listed_ = true;
		listed_front_ = listed_front;
		listed_rear_ = listed_rear;
	}
	if (cands.empty()) {
		return OpenResult::NoCameraOfFacing;
	}
	for (int pick : cands) {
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
		ControlCaps cc;
		if (v8_) {
			const auto &k = caps[pick];
			cc.controls = k.supportedControls;
			cc.focus_modes = k.supportedFocusModes;
			cc.nearest_d = k.minFocusDistanceDiopters;
			cc.focus_calibration = (uint32_t)k.focusDistanceCalibration;
			cc.ev_min = k.exposureCompensationMinEv;
			cc.ev_max = k.exposureCompensationMaxEv;
			cc.ev_step = k.exposureCompensationStepEv;
			cc.default_d = k.defaultFocusDistanceDiopters;
		}

		// The stream's mode (spec v8 §5.5): the largest STREAM mode, always, whatever
		// rate it measured (camera_modes.h). The default is what a v7 runtime streams.
		ModeDesc def;
		def.w = info.eye_w;
		def.h = info.eye_h;
		def.max_rate = cam.maxFrameRate;
		def.is_default = def.stream = true;
		std::vector<ModeDesc> ms;
		if (v8_) {
			uint32_t mc = 0;
			if (XR_SUCCEEDED(modes_(instance_, cam.cameraId, 0, &mc, nullptr)) && mc > 0) {
				std::vector<XrStereoCameraModeDXR> xm(mc, {XR_TYPE_STEREO_CAMERA_MODE_DXR});
				if (XR_SUCCEEDED(modes_(instance_, cam.cameraId, mc, &mc, xm.data()))) {
					for (uint32_t i = 0; i < mc; i++) {
						ModeDesc m;
						m.w = (uint32_t)xm[i].eyeExtent.width;
						m.h = (uint32_t)xm[i].eyeExtent.height;
						m.max_rate = xm[i].maxFrameRate; // 0 = not known yet
						m.is_default = (xm[i].flags & XR_STEREO_CAMERA_MODE_DEFAULT_BIT_DXR) != 0;
						m.stream = (xm[i].flags & XR_STEREO_CAMERA_MODE_STREAM_BIT_DXR) != 0;
						m.still = (xm[i].flags & XR_STEREO_CAMERA_MODE_STILL_BIT_DXR) != 0;
						ms.push_back(m);
					}
				}
			}
			std::string ml;
			for (const ModeDesc &m : ms) {
				ml += "  " + describe(m) + "\n";
			}
			if (ml != last_mode_list_) {
				last_mode_list_ = ml;
				LOGW("camera: \"%s\" lists %zu mode(s):\n%s-> %s", cam.displayName, ms.size(), ml.c_str(),
				     choose_stream_mode(ms).why.c_str());
			}
		}
		// Modes to try, best first, ending with the default; minus what this
		// camera refused (BUSY / SOURCE_BUSY, spec §5.5) since the user last
		// chose a camera.
		std::vector<ModeDesc> refused;
		for (const auto &rm : refused_modes_) {
			if (rm.first == cam.cameraId) {
				refused.push_back(rm.second);
			}
		}
		StreamSize size;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			size = stream_size_;
		}
		const std::vector<ModeDesc> ranked = rank_stream_modes(ms, refused, def, size);
		ModeDesc want_full, want_smooth;
		{
			std::vector<ModeDesc> all = ms;
			if (all.empty()) {
				all.push_back(def);
			}
			const ModeChoice f = choose_stream_mode(all), sm = choose_smooth_mode(all);
			want_full = f.found ? f.mode : def;
			want_smooth = sm.found ? sm.mode : ModeDesc();
		}
		const PathFacts &facts = cand_facts[pick];

		size_t mode_i = 0;
		bool raw = false, chain = false, skip_camera = false;
		ModeDesc mode = def;
		RawCalibration rcal;
		Rectification rect;
		std::string why;
		XrStereoCameraStreamDXR stream = XR_NULL_HANDLE;
		int64_t t0 = 0;
		bool asked_gpu = false;
		const char *ask_why = "";
		for (;;) {
			// RAW + the app's rectification, when the runtime and the camera allow
			// it and the app's rectifier accepts the RAW calibration of the mode
			// (read first, the probe's order).
			raw = false;
			if (raw_path_possible(facts)) {
				{
					std::lock_guard<std::mutex> lk(mutex_);
					ctl_.on_opening(mono_s());
					publish_card_locked();
				}
				for (; mode_i < ranked.size() && !raw; mode_i += raw ? 0 : 1) {
					const ModeDesc &mm = ranked[mode_i];
					if (query_raw_calibration(cam.cameraId, &mm, &rcal)) {
						if (quit_) {
							return OpenResult::Error;
						}
						std::string rwhy;
						const int64_t c0 = mono_ns();
						if (compute_rectification(rcal, mm.w, mm.h, RectifyOptions(), &rect, &rwhy)) {
							raw = true;
							mode = mm;
							chain = !mm.is_default;
							why = "RAW + the app's GPU rectification";
							LOGW("camera: rectification (%.1f ms): %s", (mono_ns() - c0) / 1e6, describe(rect).c_str());
							break;
						}
						why = "the app's rectifier refused the RAW calibration of " + describe(mm) + " (" + rwhy + ")";
						if (mode_i + 1 < ranked.size()) {
							LOGW("camera: \"%s\": %s: trying the next mode", cam.displayName, why.c_str());
						}
					} else {
						if (quit_) {
							return OpenResult::Error;
						}
						const XrResult cr = last_calib_result_;
						if (cr == XR_ERROR_STEREO_CAMERA_CONSENT_REFUSED_DXR || cr == XR_ERROR_PERMISSION_INSUFFICIENT ||
						    cr == XR_ERROR_STEREO_CAMERA_DISABLED_DXR) {
							return open_result_of(cr);
						}
						why = std::string("no RAW calibration (") + result_name(cr) + ")";
					}
				}
			} else {
				why = !v8_ ? "runtime older than spec v8"
				           : facts.force_rectified ? "debug.dxrcam.path=rectified"
				                                   : "not calibrated for RAW, or natively rectified";
			}
			const CameraPath path = choose_camera_path(facts, raw);
			if (path == CameraPath::Unusable) {
				// Neither the app nor the runtime can rectify it: never shown (its
				// frames would be RAW).
				LOGW("camera: \"%s\" is not usable: %s, and the runtime cannot rectify it (not RECTIFIABLE)",
				     cam.displayName, why.c_str());
				skip_camera = true;
				break;
			}
			if (path == CameraPath::Rectified) {
				// The runtime's rectified stream: exactly the pre-v8 path (default mode).
				why += ": the runtime's RECTIFIED stream";
				mode = def;
				chain = false;
				mode_i = ranked.size();
			}
			LOGW("camera: \"%s\": %s, %ux%u per eye%s", cam.displayName, why.c_str(), mode.w, mode.h,
			     chain ? " (mode asked for)" : " (default mode)");

			XrStereoCameraStreamModeInfoDXR mi = {XR_TYPE_STEREO_CAMERA_STREAM_MODE_INFO_DXR};
			mi.eyeExtent = {(int32_t)mode.w, (int32_t)mode.h};
			XrStereoCameraStreamCreateInfoDXR ci = {XR_TYPE_STEREO_CAMERA_STREAM_CREATE_INFO_DXR};
			ci.next = chain ? &mi : nullptr; // absent = the default mode
			ci.cameraId = cam.cameraId;
			ci.output = raw ? XR_STEREO_CAMERA_OUTPUT_RAW_DXR : XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
			ci.format = XR_STEREO_CAMERA_FORMAT_NV12_DXR;
			// Spec v9: GPU buffers when this camera offers them for this RAW stream
			// and the app can use them now (gpu_frames.h TransportPolicy).
			cam_offers_gpu_ = (cam.supportedTransports & XR_STEREO_CAMERA_TRANSPORT_AHARDWAREBUFFER_BIT_DXR) != 0;
			cam_gpu_raw_ = (hbc[pick].supportedOutputs & XR_STEREO_CAMERA_OUTPUT_RAW_BIT_DXR) != 0;
			asked_gpu = false;
			app_gpu_enabled_ = !sysprop_is("debug.dxrcam.gpu_frames", "0");
			{
				TransportEnv env = transport_env();
				env.raw_output = raw && cam_gpu_raw_; // this stream's output (raw_ is the open stream's)
				const TransportPolicy::Decision d = policy_.at_create(env, mono_s());
				asked_gpu = d.gpu;
				ask_why = d.why;
			}
			ci.transport = asked_gpu ? XR_STEREO_CAMERA_TRANSPORT_AHARDWAREBUFFER_DXR
			                         : XR_STEREO_CAMERA_TRANSPORT_SHARED_MEMORY_DXR;
			// The viewfinder takes every frame the camera makes: the source's own
			// rate (59 or 60 a second on the tablet), not 30. A clip still takes
			// every second one (clip_cadence.h).
			ci.maxFrameRate = 0.0f;
			{
				// `setprop debug.dxrcam.rate <Hz>` asks another rate; 30 is the rate before this default.
				char v[PROP_VALUE_MAX] = {0};
				if (__system_property_get("debug.dxrcam.rate", v) > 0) {
					ci.maxFrameRate = (float)std::atof(v);
					LOGW("camera: stream rate asked: %.1f Hz (debug.dxrcam.rate)", ci.maxFrameRate);
				}
			}
			stream = XR_NULL_HANDLE;
			r = create_(instance_, &ci, &stream);
			if (XR_SUCCEEDED(r)) {
				{
					std::lock_guard<std::mutex> lk(mutex_);
					ctl_.on_opening(mono_s());
					publish_card_locked();
				}
				t0 = mono_ns();
				// May block for the consent dialog: the render thread stays off the
				// shared connection meanwhile (connection_gate.h).
				bool consent_known;
				{
					std::lock_guard<std::mutex> lk(mutex_);
					consent_known = ctl_.consent_known() || raw; // the RAW calibration call already asked
				}
				blocking_call_begin("xrStartStereoCameraStreamDXR", !consent_known); // the waiting card first only when a dialog may come
				r = start_(stream);
				blocking_call_end();
				if (quit_) {
					return OpenResult::Error; // shutting down: no further OpenXR call (stop() may have detached us)
				}
				if (XR_FAILED(r)) {
					destroy_(stream);
					stream = XR_NULL_HANDLE;
				}
			}
			if (XR_SUCCEEDED(r)) {
				break;
			}
			if (r == XR_ERROR_STEREO_CAMERA_BUSY_DXR && chain) {
				// The source cannot run this mode now (another client's aspect, a
				// tracking-shared source): remember it and go down the list.
				LOGW("camera: \"%s\" refused %s (busy): trying the next mode", cam.displayName, describe(mode).c_str());
				refused_modes_.push_back({cam.cameraId, mode});
				mode_i++;
				continue;
			}
			if (chain && (r == XR_ERROR_VALIDATION_FAILURE || r == XR_ERROR_FEATURE_UNSUPPORTED ||
			              r == XR_ERROR_LIMIT_REACHED)) {
				// This mode cannot be opened at all: the next (smaller) one, said once.
				LOGW("camera: \"%s\" could not open %s (%s): trying the next mode", cam.displayName,
				     describe(mode).c_str(), result_name(r));
				refused_modes_.push_back({cam.cameraId, mode});
				mode_i++;
				continue;
			}
			// Once per distinct failure, not per retry (the card's state change is logged too).
			const std::string fwhy = std::string(cam.displayName) + ": " + result_name(r);
			if (fwhy != last_start_failure_) {
				last_start_failure_ = fwhy;
				LOGW("camera: open (%s %ux%u) on \"%s\" -> %s (%d)", raw ? "RAW" : "RECTIFIED", mode.w, mode.h,
				     cam.displayName, result_name(r), (int)r);
			}
			return open_result_of(r);
		}
		if (skip_camera) {
			unusable_ids_.push_back(cam.cameraId);
			continue;
		}
		last_start_failure_.clear();
		start_ns_ = mono_ns();
		// Never crop (camera_modes.h): every option is the full field of view.
		// Only the default can be another (it is what a stream gets when no
		// mode can be asked for); say so.
		if (!same_field_of_view(mode, want_full)) {
			LOGW("camera: \"%s\": %s is NOT the full field of view of %s (the default: no other mode could be opened)",
			     cam.displayName, describe(mode).c_str(), describe(want_full).c_str());
		}
		ModeDesc still_mode;
		if (v8_) {
			const ModeChoice sc = choose_still_mode(ms, mode);
			still_mode = sc.found ? sc.mode : ModeDesc();
			LOGW("camera: \"%s\": %s; video %s: Full %ux%u, Smooth %s", cam.displayName, sc.why.c_str(),
			     size == StreamSize::Smooth ? "Smooth" : "Full", want_full.w, want_full.h,
			     want_smooth.w > 0 ? describe(want_smooth).c_str() : "none");
		}
		LOGW("camera: stream started on \"%s\" (%s, %s %ux%u per eye) in %.0f ms", cam.displayName,
		     want == Facing::Front ? "front" : "rear", raw ? "RAW" : "RECTIFIED", mode.w, mode.h, (start_ns_ - t0) / 1e6);

		RectifiedCalibration rc;
		if (raw) {
			rc = rectified_from(rect);
		} else {
			query_calibration(cam.cameraId, &rc);
		}

		XrStereoCameraStreamTransportDXR tr = {XR_TYPE_STEREO_CAMERA_STREAM_TRANSPORT_DXR};
		XrStereoCameraStreamHardwareBufferInfoDXR hbi = {XR_TYPE_STEREO_CAMERA_STREAM_HARDWARE_BUFFER_INFO_DXR};
		XrStereoCameraStreamInfoDXR si = {XR_TYPE_STEREO_CAMERA_STREAM_INFO_DXR};
		si.next = &tr;
		tr.next = v9_ ? &hbi : nullptr;
		r = info_(stream, &si);
		// The transport the stream REALLY has (spec §5.10.1 rule 3): start never
		// fails because of it; a request it cannot serve runs on shared memory.
		const bool granted = XR_SUCCEEDED(r) && asked_gpu && si.transport == XR_STEREO_CAMERA_TRANSPORT_AHARDWAREBUFFER_DXR;
		if (XR_SUCCEEDED(r) && granted) {
			// A granted stream has no ring (sectionHandle -1), only its wake.
			if ((int)tr.sectionHandle >= 0) {
				close((int)tr.sectionHandle);
				tr.sectionHandle = (uint64_t)(int64_t)-1;
			}
			if ((int)tr.wakeHandle < 0) {
				LOGW("camera: GPU-buffer stream without a wake handle: closed");
				stop_(stream);
				destroy_(stream);
				return OpenResult::Error;
			}
		} else if (XR_FAILED(r) || (int)tr.sectionHandle < 0 || tr.sectionSize == 0 || tr.slotCount == 0) {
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
		void *map = granted ? nullptr : mmap(nullptr, tr.sectionSize, PROT_READ, MAP_SHARED, (int)tr.sectionHandle, 0);
		if (!granted && map == MAP_FAILED) {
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
		map_size_ = granted ? 0 : tr.sectionSize;
		slot_stride_ = granted ? 0 : tr.slotStride;
		slot_count_ = granted ? 0 : tr.slotCount;
		section_fd_ = granted ? -1 : (int)tr.sectionHandle;
		// The transport: what was asked, what was granted, why (one line per change).
		serial_++;
		gpu_ = granted;
		gpu_active_ = granted;
		policy_.started(asked_gpu, granted, v9_ ? (uint32_t)hbi.fallbackReason : 0, mono_s());
		gpu_held_.reset(granted ? hbi.maxHeldFrames : 0);
		gpu_frames_n_ = gpu_released_n_ = gpu_release_fenced_n_ = gpu_rejected_n_ = 0;
		gpu_release_fail_n_ = gpu_replaced_n_ = 0;
		{
			char tl[384];
			if (granted) {
				std::snprintf(tl, sizeof(tl),
				              "camera: transport GPU buffers GRANTED on \"%s\" (stream #%llu, maxHeldFrames %u)",
				              cam.displayName, (unsigned long long)serial_, hbi.maxHeldFrames);
			} else if (asked_gpu) {
				std::snprintf(tl, sizeof(tl),
				              "camera: transport GPU buffers asked for, FALLBACK to shared memory on \"%s\": reason %s "
				              "(stream #%llu)",
				              cam.displayName, fallback_reason_name(v9_ ? (uint32_t)hbi.fallbackReason : 0),
				              (unsigned long long)serial_);
			} else {
				std::snprintf(tl, sizeof(tl), "camera: transport shared memory on \"%s\": %s (stream #%llu)",
				              cam.displayName, ask_why, (unsigned long long)serial_);
			}
			// Once per distinct line (the serial aside): a camera reopened the same way says nothing new.
			std::string key(tl);
			key = key.substr(0, key.rfind("(stream #"));
			if (key != transport_log_) {
				transport_log_ = key;
				LOGW("%s", tl);
			}
		}
		if (granted && hbi.maxHeldFrames < 2) {
			// One frame on screen + one arriving is the least the viewfinder needs
			// without stalling: a grant of 1 is not usable here (spec default 2).
			LOGW("camera: GPU buffers granted with maxHeldFrames %u (< 2): not usable by the viewfinder; back to "
			     "shared memory for this run",
			     hbi.maxHeldFrames);
			policy_.unusable(mono_s(), true);
		}
		wake_fd_ = (int)tr.wakeHandle;
		calib_generation_ = 0;
		calib_gen_seen_ = false;
		raw_drops_ = 0;
		raw_ = raw;
		mode_ = mode;
		mode_chained_ = chain;
		mode_full_ = want_full;
		mode_smooth_ = want_smooth;
		open_size_ = size;
		rect_ = raw ? std::make_shared<const Rectification>(rect) : nullptr;
		raw_cal_ = rcal;
		ramp_ = CorrectionRamp();
		cam_state_ = (int32_t)cam.state;
		sent_ = ControlWish();
		sent_any_ = false;
		controls_blocked_ = false;
		ring_copy_sum_ms_ = 0;
		ring_copy_n_ = 0;
		summary_logged_ = false;
		LOGW("camera: stream %dx%d fmt=%d output=%d rate cap %.1f; %s %u x %llu B", si.extent.width, si.extent.height,
		     (int)si.format, (int)si.output, si.maxFrameRate, granted ? "GPU buffers, no ring" : "ring",
		     granted ? 0u : tr.slotCount, granted ? 0ull : (unsigned long long)tr.slotStride);
		std::lock_guard<std::mutex> lk(mutex_);
		stats_.camera = info;
		stats_.calib = rc;
		stats_.extent_w = (uint32_t)si.extent.width;
		stats_.extent_h = (uint32_t)si.extent.height;
		stats_.frames = 0;
		stats_.index_gaps = 0;
		stats_.v8 = v8_;
		stats_.raw_path = raw;
		stats_.path_why = why;
		stats_.mode = mode;
		stats_.mode_chained = chain;
		stats_.full_mode = want_full;
		stats_.smooth_mode = want_smooth;
		stats_.still_mode = still_mode;
		still_mode_ = still_mode;
		stats_.raw_calib = raw ? rcal : RawCalibration();
		stats_.rect = raw ? rect : Rectification();
		stats_.refinement = raw ? refinement_ : RefinementReport();
		stats_.refinement_applied = raw && rcal.vc.valid;
		stats_.caps = cc;
		stats_.controls = ControlState::None;
		stats_.result = CaptureResult();
		stats_.first_frame_ms = 0;
		stats_.ring_copy_ms = 0;
		stats_.gpu_frames = granted;
		stats_.transport = granted ? "GPU buffers" : asked_gpu ? std::string("shared memory (GPU fallback: ") +
		                                                             fallback_reason_name((uint32_t)hbi.fallbackReason) + ")"
		                                                       : std::string("shared memory (") + ask_why + ")";
		// A new stream starts from the camera's defaults: the app says again what
		// it wants (main.cpp focus_step on the new stream generation); an older
		// wish (the last camera's focus distance) is not replayed on its own.
		wish_applied_seq_ = wish_seq_;
		return OpenResult::Ok;
	}
	return OpenResult::NoCameraOfFacing;
}

void
CameraStream::close_stream(double now)
{
	size_reopen_logged_ = false;
	if (stream_ != XR_NULL_HANDLE && gpu_) {
		// Give back what can go before the stream does: the newest frame (not
		// shown yet, or shown and its GPU work known), then whatever the
		// scheduler has ready. Frames the render thread still draws are reclaimed
		// by the destroy (spec §5.10.3 "Reclaim"); their later releases go nowhere.
		std::shared_ptr<const GpuStereoFrame> last;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			last.swap(latest_gpu_);
		}
		last.reset();
		drain_releases();
		LOGW("camera: GPU stream #%llu closing: %llu frames, %llu released (%llu with a release fence), %u still "
		     "held (reclaimed by the runtime), %llu acquires refused at the limit, %llu not ready, %llu rejected",
		     (unsigned long long)serial_, (unsigned long long)gpu_frames_n_, (unsigned long long)gpu_released_n_,
		     (unsigned long long)gpu_release_fenced_n_, gpu_held_.held(), (unsigned long long)gpu_held_.limit_refusals(),
		     (unsigned long long)gpu_held_.not_ready_count(), (unsigned long long)gpu_rejected_n_);
	}
	gpu_ = false;
	gpu_active_ = false;
	gpu_held_.reset(0);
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
		// A still outstanding on this stream dies with it (and is never released again).
		bool lost = false;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			if (still_req_.outstanding() && still_req_.stream() == (uint64_t)stream_) {
				still_req_.done();
				lost = true;
			}
			still_releases_.clear();
		}
		if (lost) {
			StillResult r;
			r.error = "the stream closed while the still was being taken";
			still_done(std::move(r));
		}
		stop_(stream_);
		destroy_(stream_);
		stream_ = XR_NULL_HANDLE;
		LOGW("camera: stream closed");
	}
	camera_id_ = 0;
	raw_ = false;
	rect_.reset();
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.fps = 0;
	stats_.source_fps = stats_.service_delivered_fps = 0;
	// Replaced by another stream right away (the user's flip, another size,
	// shared memory for Video): its last frame stays for the screen until the
	// new one delivers (held()). A GPU stream's frames go back with it (spec v9
	// §5.10.3 "Reclaim"): it is held only if the render thread copied the frame
	// on screen into its own texture first (keep_ready_to_close).
	if (latest_ != nullptr && (!latest_->gpu || keep_.have_copy(serial_)) && ctl_.will_reopen() &&
	    !quit_) {
		held_ = latest_;
		held_since_ = now;
	}
	ctl_.on_closed(now);
	latest_.reset();
	latest_gpu_.reset();
	publish_card_locked();
}

bool
CameraStream::keep_ready_to_close(double now)
{
	if (!gpu_ || stream_ == XR_NULL_HANDLE) {
		return true;
	}
	bool ready;
	double left;
	uint64_t serial;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (latest_ == nullptr || !latest_->gpu || !ctl_.will_reopen() || quit_) {
			return true; // nothing on screen to keep, or nothing will replace the stream
		}
		serial = serial_; // the GpuStereoFrame::serial the render thread knows
		const uint32_t timeouts = keep_.timeouts();
		ready = keep_.may_close(serial, now);
		left = keep_.wait_left(now);
		if (ready) {
			LOGW("camera: GPU stream #%llu closing for a reopen: its frame on screen %s",
			     (unsigned long long)serial,
			     keep_.have_copy(serial)       ? "copied into the app's texture, kept on screen meanwhile"
			     : keep_.timeouts() != timeouts ? "NOT kept (the render loop did not copy it in time)"
			                                    : "NOT kept (the copy could not be made)");
		}
	}
	if (!ready) {
		// The render thread answers with gpu_kept(), which wakes this wait; the
		// wait never outlasts KeepBeforeClose::kMaxWaitS.
		wait_ms(std::max(1, (int)(left * 1000.0) + 1));
	}
	return ready;
}

void
CameraStream::drain_releases()
{
	for (const ReleaseAction &a : sched_->take()) {
		if (stream_ == XR_NULL_HANDLE || !gpu_ || a.stream_generation != serial_) {
			// Its stream is gone: the runtime reclaimed the frame; the fence is ours.
			if (a.fd >= 0) {
				close(a.fd);
			}
			continue;
		}
		XrStereoCameraFrameReleaseInfoDXR ri = {XR_TYPE_STEREO_CAMERA_FRAME_RELEASE_INFO_DXR};
		ri.frameIndex = a.frame_index;
		ri.releaseFenceFd = a.fd;
		const XrResult r = release_frame_(stream_, &ri);
		if (XR_FAILED(r)) {
			if (a.fd >= 0) {
				close(a.fd); // not taken: still ours (spec §5.10.3 "Release")
			}
			if (gpu_release_fail_n_++ == 0) {
				LOGW("camera: release of frame %llu -> %s", (unsigned long long)a.frame_index, result_name(r));
			}
		} else {
			gpu_released_n_++;
			gpu_release_fenced_n_ += a.fd >= 0 ? 1 : 0;
		}
		gpu_held_.released(a.frame_index); // either way the runtime does not count it any more
	}
}

void
CameraStream::release_now(uint64_t frame_index, const XrStereoCameraFrameHardwareBuffersDXR &hb)
{
	for (int fd : hb.acquireFenceFd) {
		if (fd >= 0) {
			close(fd);
		}
	}
	if (stream_ == XR_NULL_HANDLE || !gpu_) {
		return; // its stream is gone: reclaimed
	}
	XrStereoCameraFrameReleaseInfoDXR ri = {XR_TYPE_STEREO_CAMERA_FRAME_RELEASE_INFO_DXR};
	ri.frameIndex = frame_index;
	ri.releaseFenceFd = -1;
	release_frame_(stream_, &ri);
	gpu_held_.released(frame_index);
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
		if (e.kind == PendingEvent::StillReady || e.kind == PendingEvent::StillFailed) {
			// Review #13: only the outstanding request, on the stream it was made
			// on; a cancelled one was released at the cancel and is ignored here.
			bool ours;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				ours = e.kind == PendingEvent::StillReady
				           ? still_req_.on_ready(e.camera_id, (uint64_t)e.stream) == StillRequests::OnReady::Acquire
				           : still_req_.on_failed(e.camera_id, (uint64_t)e.stream);
			}
			if (!ours) {
				continue;
			}
			if (e.kind == PendingEvent::StillReady) {
				if (e.stream != stream_) {
					// The stream it was made on is gone (closed): its copy went with it.
					{
						std::lock_guard<std::mutex> lk(mutex_);
						still_req_.done();
					}
					StillResult r;
					r.error = "the stream closed before the still could be acquired";
					still_done(std::move(r));
					continue;
				}
				still_ready(e.camera_id, e.stream);
			} else {
				StillResult r;
				r.error = std::string("the runtime could not take the still (") + result_name((XrResult)e.value) + ")";
				still_done(std::move(r));
			}
			continue;
		}
		if (e.kind == PendingEvent::Ended) {
			const bool current = stream_ != XR_NULL_HANDLE && e.stream == stream_;
			const bool just_ended = stream_ == XR_NULL_HANDLE && ended_stream_ != XR_NULL_HANDLE &&
			                        e.stream == ended_stream_;
			if (!current && !just_ended) {
				continue; // a late event for an older stream: not this one's
			}
			LOGW("camera: the runtime ended the stream (reason %d)", (int)e.value);
			if (e.value == (int32_t)XR_STEREO_CAMERA_STREAM_END_REASON_TRANSPORT_LOST_DXR &&
			    (current ? gpu_ : ended_gpu_)) {
				// The GPU path is gone mid-run (spec §5.10.1 rule 5): a new stream,
				// on shared memory until the back-off ends.
				policy_.lost(now);
				LOGW("camera: transport GPU buffers LOST (TRANSPORT_LOST): re-created on shared memory, GPU asked "
				     "again in %.0f s at the earliest",
				     policy_.backoff_left(now));
			}
			if (current && e.value == (int32_t)XR_STEREO_CAMERA_STREAM_END_REASON_SOURCE_BUSY_DXR && mode_chained_) {
				// The source cannot keep this mode (spec §5.5 rule 4): the next
				// open goes down the list instead of asking for it again.
				LOGW("camera: %s refused mid-stream (SOURCE_BUSY): not asked for again", describe(mode_).c_str());
				refused_modes_.push_back({camera_id_, mode_});
			}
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
			const int32_t prev = cam_state_;
			cam_state_ = e.value;
			if (e.value == XR_STEREO_CAMERA_STATE_AVAILABLE_DXR && prev != e.value) {
				// Frames resume: a SUSPENDED holder lost its controls (spec §5.6),
				// so what THIS stream set goes out again; someone else's hold may
				// have ended too. A stream that has set nothing yet replays nothing
				// (a new stream starts from the camera's defaults; the app says
				// what it wants for it).
				reapply_controls_ = sent_any_;
				controls_blocked_ = false;
			}
			if (prev != e.value) {
				LOGW("camera: state %d -> %d%s", (int)prev, (int)e.value,
				     reapply_controls_ ? " (controls will be re-applied)" : "");
			}
			std::lock_guard<std::mutex> lk(mutex_);
			stats_.camera.state = e.value;
			ctl_.on_camera_state(e.value);
			publish_card_locked();
		}
	}
}

void
CameraStream::set_controls(const ControlWish &w)
{
	std::lock_guard<std::mutex> lk(mutex_);
	wish_ = w;
	wish_seq_++;
	wake_cv_.notify_all();
}

void
CameraStream::retry_controls()
{
	std::lock_guard<std::mutex> lk(mutex_);
	retry_controls_ = true;
	wake_cv_.notify_all();
}

void
CameraStream::apply_controls(bool reapply_all)
{
	if (!v8_ || stream_ == XR_NULL_HANDLE || set_controls_ == nullptr) {
		return;
	}
	ControlWish w;
	uint64_t seq;
	ControlCaps caps;
	bool streaming;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (retry_controls_) {
			retry_controls_ = false;
			if (controls_blocked_) {
				controls_blocked_ = false;
				reapply_all = true;
			}
		}
		w = wish_;
		seq = wish_seq_;
		caps = stats_.caps;
		streaming = ctl_.streaming();
	}
	if (!streaming || controls_blocked_ || caps.controls == 0 || (seq == wish_applied_seq_ && !reapply_all)) {
		return;
	}
	XrStereoCameraControlsDXR c = {XR_TYPE_STEREO_CAMERA_CONTROLS_DXR};
	if (w.focus && caps.can_focus() && (reapply_all || !sent_.focus || sent_.focus_d != w.focus_d)) {
		c.validControls |= XR_STEREO_CAMERA_CONTROL_FOCUS_MODE_BIT_DXR | XR_STEREO_CAMERA_CONTROL_FOCUS_DISTANCE_BIT_DXR;
		c.focusMode = XR_STEREO_CAMERA_FOCUS_MODE_MANUAL_DXR;
		c.focusDistanceDiopters = std::min(caps.nearest_d, std::max(0.0f, w.focus_d));
	}
	if (w.ev && caps.has_ev() && (reapply_all || !sent_.ev || sent_.ev_value != w.ev_value)) {
		c.validControls |= XR_STEREO_CAMERA_CONTROL_EXPOSURE_COMPENSATION_BIT_DXR;
		c.exposureCompensationEv = std::min(caps.ev_max, std::max(caps.ev_min, w.ev_value));
	}
	if (w.metering && caps.has_metering() && (reapply_all || !sent_.metering || sent_.mx != w.mx || sent_.my != w.my)) {
		c.validControls |= XR_STEREO_CAMERA_CONTROL_METERING_POINT_BIT_DXR;
		c.meteringPoint = {std::min(1.0f, std::max(0.0f, w.mx)), std::min(1.0f, std::max(0.0f, w.my))};
	}
	wish_applied_seq_ = seq;
	if (c.validControls == 0) {
		return;
	}
	const int64_t t0 = mono_ns();
	const XrResult r = set_controls_(stream_, &c);
	ControlState state;
	if (XR_SUCCEEDED(r)) {
		state = ControlState::Applied;
		sent_any_ = true;
		if (c.validControls & XR_STEREO_CAMERA_CONTROL_FOCUS_DISTANCE_BIT_DXR) {
			sent_.focus = true;
			sent_.focus_d = w.focus_d;
		}
		if (c.validControls & XR_STEREO_CAMERA_CONTROL_EXPOSURE_COMPENSATION_BIT_DXR) {
			sent_.ev = true;
			sent_.ev_value = w.ev_value;
		}
		if (c.validControls & XR_STEREO_CAMERA_CONTROL_METERING_POINT_BIT_DXR) {
			sent_.metering = true;
			sent_.mx = w.mx;
			sent_.my = w.my;
		}
	} else if (r == XR_ERROR_STEREO_CAMERA_CONTROL_HELD_DXR) {
		// Another app in front holds them: no retry loop. A state change of the
		// camera, a new stream or the user's next action tries again.
		state = ControlState::Held;
		controls_blocked_ = true;
	} else if (r == XR_ERROR_PERMISSION_INSUFFICIENT) {
		state = ControlState::Withheld; // re-applied when the frames resume (AVAILABLE)
		sent_ = ControlWish();
	} else {
		state = ControlState::Unsupported;
		controls_blocked_ = true; // the same fields would fail again
	}
	char line[200];
	std::snprintf(line, sizeof(line), "controls 0x%llx%s -> %s (%d)", (unsigned long long)c.validControls,
	              reapply_all ? " (re-applied)" : "", result_name(r), (int)r);
	if (state != ControlState::Applied || reapply_all) {
		LOGW("camera: %s", line); // failures and re-applies are rare: WARN
	} else {
		LOGI("camera: %s: focus %.3f D, EV %+.2f, point %.2f,%.2f in %.2f ms", line, c.focusDistanceDiopters,
		     c.exposureCompensationEv, c.meteringPoint.x, c.meteringPoint.y, (mono_ns() - t0) / 1e6);
	}
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.controls = state;
}

namespace {

void
lens_from_xr(const XrStereoCameraIntrinsicsDXR &k, Lens *l)
{
	l->fx = k.fx;
	l->fy = k.fy;
	l->cx = k.cx;
	l->cy = k.cy;
	l->model = (LensModel)(uint32_t)k.model;
	for (int i = 0; i < 8; i++) {
		l->k[i] = k.coefficients[i];
	}
}

} // namespace

uint64_t
CameraStream::request_still(std::string *why)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (!stills_) {
		*why = "this runtime offers no still request (spec before v8)";
		return 0;
	}
	if (!ctl_.streaming()) {
		*why = "the camera is not streaming";
		return 0;
	}
	if (still_ticket_ != 0) {
		*why = "a still is already being taken";
		return 0;
	}
	still_ticket_ = still_next_ticket_++;
	still_gen_ = 0; // stamped at the runtime request (review 2 #4)
	still_asked_ = false;
	still_have_result_ = false;
	still_result_ = StillResult();
	still_t0_ = mono_ns();
	wake_worker();
	return still_ticket_;
}

bool
CameraStream::take_still(uint64_t ticket, StillResult *out)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (ticket == 0 || ticket != still_ticket_ || !still_have_result_) {
		return false;
	}
	*out = std::move(still_result_);
	still_result_ = StillResult();
	still_have_result_ = false;
	still_ticket_ = 0;
	still_asked_ = false;
	return true;
}

void
CameraStream::cancel_still(uint64_t ticket)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (ticket == 0 || ticket != still_ticket_) {
		return;
	}
	uint64_t id = 0, st = 0;
	if (still_req_.cancel(&id, &st)) {
		still_releases_.push_back({id, st}); // released once by the worker, on that stream
	}
	still_ticket_ = 0;
	still_asked_ = false;
	still_have_result_ = false;
	still_result_ = StillResult();
}

void
CameraStream::still_done(StillResult r)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (still_ticket_ == 0) {
		return; // cancelled meanwhile
	}
	r.latency_ms = (float)((mono_ns() - still_t0_) / 1e6);
	r.stream_generation = still_gen_;
	if (!r.ok) {
		LOGW("camera: still: %s", r.error.c_str());
	}
	still_result_ = std::move(r);
	still_have_result_ = true;
}

void
CameraStream::service_still()
{
	std::vector<std::pair<uint64_t, uint64_t>> releases;
	bool ask = false;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		releases.swap(still_releases_);
		ask = still_ticket_ != 0 && !still_asked_ && !still_have_result_;
	}
	for (const auto &r : releases) {
		// On the stream it was made on; a closed stream took its stills with it.
		if (release_still_ != nullptr && stream_ != XR_NULL_HANDLE && (uint64_t)stream_ == r.second) {
			release_still_(stream_, r.first);
		}
	}
	if (!ask) {
		return;
	}
	if (stream_ == XR_NULL_HANDLE) {
		StillResult r;
		r.error = "the stream closed before the still was asked for";
		still_done(std::move(r));
		return;
	}
	// Review 2 #4: the still comes from the stream open NOW, whose frames carry the
	// generation stamped here; a flip since the shutter makes it another stream's
	// (rejected by the capture as "another stream"). A stream with no frame yet has
	// no generation of its own: no still from it.
	uint64_t gen;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		gen = ctl_.streaming() ? ctl_.stream_generation() : 0;
	}
	if (gen == 0) {
		{
			std::lock_guard<std::mutex> lk(mutex_);
			still_asked_ = true;
		}
		StillResult res;
		res.error = "the stream has not delivered a frame yet";
		still_done(std::move(res));
		return;
	}
	XrStereoCameraStillRequestDXR req = {XR_TYPE_STEREO_CAMERA_STILL_REQUEST_DXR};
	ModeDesc sm;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		sm = still_mode_;
	}
	// The Full photo size (the stream's field of view, camera_modes.h); none
	// listed: {0, 0}, the largest STILL mode.
	req.eyeExtent = {(int32_t)sm.w, (int32_t)sm.h};
	req.output = raw_ ? XR_STEREO_CAMERA_OUTPUT_RAW_DXR : XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
	req.format = XR_STEREO_CAMERA_FORMAT_NV12_DXR;
	uint64_t id = 0;
	const XrResult r = request_still_(stream_, &req, &id);
	if (XR_FAILED(r)) {
		{
			std::lock_guard<std::mutex> lk(mutex_);
			still_asked_ = true;
		}
		StillResult res;
		res.error = std::string("xrRequestStereoCameraStillDXR -> ") + result_name(r);
		still_done(std::move(res));
		return;
	}
	LOGW("camera: still requested (id %llu, %s, NV12, %ux%u per eye%s)", (unsigned long long)id, raw_ ? "RAW" : "RECTIFIED",
	     sm.w, sm.h, sm.w == 0 ? ": the largest still mode" : "");
	std::lock_guard<std::mutex> lk(mutex_);
	if (still_ticket_ == 0) {
		// Cancelled while the request was being made: release it right away, once.
		release_still_(stream_, id);
		return;
	}
	still_asked_ = true;
	still_gen_ = gen;
	still_req_.requested(id, (uint64_t)stream_, gen);
}

void
CameraStream::still_ready(uint64_t request_id, XrStereoCameraStreamDXR stream)
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		still_req_.done(); // acquired (or failed) below, then released exactly once
	}
	StillResult res;
	XrStereoCameraStillDXR st = {XR_TYPE_STEREO_CAMERA_STILL_DXR};
	XrStereoCameraCaptureResultDXR cres = {XR_TYPE_STEREO_CAMERA_CAPTURE_RESULT_DXR};
	XrStereoCameraCalibrationDXR cal = {XR_TYPE_STEREO_CAMERA_CALIBRATION_DXR};
	XrStereoCameraVerticalRefinementDXR ref = {XR_TYPE_STEREO_CAMERA_VERTICAL_REFINEMENT_DXR};
	cal.output = raw_ ? XR_STEREO_CAMERA_OUTPUT_RAW_DXR : XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
	st.next = &cres;
	cres.next = &cal;
	if (refinement_chain_ok_ && raw_) {
		cal.next = &ref;
	}
	XrResult r = acquire_still_(stream, request_id, &st);
	if (r == XR_ERROR_VALIDATION_FAILURE && cal.next != nullptr) {
		cal.next = nullptr; // a runtime that refuses the chained refinement
		r = acquire_still_(stream, request_id, &st);
	}
	if (XR_FAILED(r)) {
		res.error = std::string("xrAcquireStereoCameraStillDXR -> ") + result_name(r);
		release_still_(stream, request_id);
		still_done(std::move(res));
		return;
	}
	const int fd = (int)st.sectionHandle;
	FrameLayout lay;
	lay.section_size = st.sectionSize;
	lay.slot_count = 1;
	lay.slot_stride = st.sectionSize;
	lay.width = (uint32_t)st.extent.width;
	lay.height = (uint32_t)st.extent.height;
	lay.pitch[0] = st.rowPitch[0];
	lay.pitch[1] = st.rowPitch[1];
	lay.offset[0] = st.planeOffset[0];
	lay.offset[1] = st.planeOffset[1];
	std::string why;
	void *map = MAP_FAILED;
	if (st.format != XR_STEREO_CAMERA_FORMAT_NV12_DXR) {
		res.error = "the still is not NV12";
	} else if (!validate_nv12_layout(lay, &why)) {
		res.error = "the still's layout is invalid: " + why;
	} else if (fd < 0 || (map = mmap(nullptr, st.sectionSize, PROT_READ, MAP_SHARED, fd, 0)) == MAP_FAILED) {
		res.error = "the still's section cannot be mapped";
	} else {
		auto f = std::make_shared<CpuStereoFrame>();
		const size_t ysz = (size_t)nv12_plane_bytes(lay, 0), uvsz = (size_t)nv12_plane_bytes(lay, 1);
		f->data.resize_uninit(ysz + uvsz);
		std::memcpy(f->data.data(), (const uint8_t *)map + st.planeOffset[0], ysz);
		std::memcpy(f->data.data() + ysz, (const uint8_t *)map + st.planeOffset[1], uvsz);
		munmap(map, st.sectionSize);
		f->width = lay.width;
		f->height = lay.height;
		f->y_pitch = st.rowPitch[0];
		f->uv_pitch = st.rowPitch[1];
		f->uv_offset = ysz;
		f->rectified = st.output == XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
		f->time.exposure_time = st.captureTimeIsExposure == XR_TRUE;
		if (time_to_timespec_ != nullptr) {
			struct timespec ts = {};
			auto fn = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(time_to_timespec_);
			if (XR_SUCCEEDED(fn(instance_, st.captureTime, &ts))) {
				f->time.left_ns = f->time.right_ns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
			}
		}
		res.frame = f;
		res.raw = !f->rectified;
		res.source_flags = st.sourceFlags;
		const uint32_t ew = lay.width / 2, eh = lay.height;
		if (res.raw) {
			RawCalibration &c = res.raw_cal;
			c.valid = cal.eye[0].fx > 0;
			c.source = (uint32_t)cal.source;
			c.width = ew;
			c.height = eh;
			for (int e = 0; e < 2; e++) {
				lens_from_xr(cal.eye[e], &c.eye[e]);
				const uint32_t kw = (uint32_t)cal.eye[e].imageExtent.width, kh = (uint32_t)cal.eye[e].imageExtent.height;
				if (kw != 0 && (kw != ew || kh != eh)) {
					c.eye[e] = lens_rescaled(c.eye[e], kw, kh, ew, eh); // the contract says "these pixels"; be safe
				}
			}
			const float q[4] = {cal.rightFromLeft.orientation.x, cal.rightFromLeft.orientation.y,
			                    cal.rightFromLeft.orientation.z, cal.rightFromLeft.orientation.w};
			const float p[3] = {cal.rightFromLeft.position.x, cal.rightFromLeft.position.y,
			                    cal.rightFromLeft.position.z};
			extrinsics_from_right_pose(q, p, c.R, c.T_mm);
			RefinementReport &rr = res.refinement;
			rr.present = cal.next != nullptr;
			rr.valid = (ref.flags & XR_STEREO_CAMERA_VERTICAL_REFINEMENT_VALID_BIT_DXR) != 0;
			rr.A = ref.verticalOffset;
			rr.B = ref.verticalSlope;
			rr.residual_px = ref.residualPx;
			rr.matches = ref.matchCount;
			rr.windows = ref.windowCount;
			rr.updates = ref.updateCount;
			rr.paused = (ref.flags & XR_STEREO_CAMERA_VERTICAL_REFINEMENT_PAUSED_BIT_DXR) != 0;
			rr = refinement_memory_.choose(camera_id_, rr);
			if (!c.valid) {
				res.error = "the still came without its RAW calibration";
			}
		} else {
			RectifiedCalibration &rc = res.rect_cal;
			rc.valid = cal.eye[0].fx > 0;
			rc.eye_w = (uint32_t)cal.eye[0].imageExtent.width;
			rc.eye_h = (uint32_t)cal.eye[0].imageExtent.height;
			rc.fx = cal.eye[0].fx;
			rc.fy = cal.eye[0].fy;
			rc.cx_left = cal.eye[0].cx;
			rc.cx_right = cal.eye[1].cx;
			rc.cy = cal.eye[0].cy;
			rc.baseline_mm = cal.baselineMm;
			rc.source = (uint32_t)cal.source;
		}
		CaptureResult &cr = res.result;
		cr.has_focus_distance = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_FOCUS_DISTANCE_BIT_DXR) != 0;
		cr.focus_d = cres.focusDistanceDiopters;
		cr.has_focus_state = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_FOCUS_STATE_BIT_DXR) != 0;
		cr.focus_state = (uint32_t)cres.focusState;
		cr.has_exposure = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_EXPOSURE_TIME_BIT_DXR) != 0;
		cr.exposure_ns = cres.exposureTime;
		cr.has_iso = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_SENSITIVITY_BIT_DXR) != 0;
		cr.iso = cres.sensitivityIso;
		if ((cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_EYE_CAPTURE_TIMES_BIT_DXR) != 0 &&
		    time_to_timespec_ != nullptr) {
			auto fn = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(time_to_timespec_);
			struct timespec a = {}, b = {};
			if (XR_SUCCEEDED(fn(instance_, cres.eyeCaptureTime[0], &a)) &&
			    XR_SUCCEEDED(fn(instance_, cres.eyeCaptureTime[1], &b))) {
				cr.has_eye_times = true;
				cr.eye_ns[0] = (int64_t)a.tv_sec * 1000000000LL + a.tv_nsec;
				cr.eye_ns[1] = (int64_t)b.tv_sec * 1000000000LL + b.tv_nsec;
			}
		}
		res.ok = res.error.empty();
		LOGW("camera: still %llu acquired: %ux%u %s, source flags 0x%x%s, capture result 0x%llx, refinement %s",
		     (unsigned long long)request_id, lay.width, lay.height, res.raw ? "RAW" : "RECTIFIED", st.sourceFlags,
		     (st.sourceFlags & XR_STEREO_CAMERA_STILL_SOURCE_LOSSY_BIT_DXR) ? " (LOSSY source)" : "",
		     (unsigned long long)cres.validFields, describe(res.refinement).c_str());
	}
	if (fd >= 0) {
		close(fd);
	}
	release_still_(stream, request_id);
	still_done(std::move(res));
}

void
CameraStream::run()
{
	uint64_t last_index = 0;
	int64_t window_t0 = 0;
	uint64_t window_frames = 0;
	double window_lat = 0;
	std::vector<float> window_lats; //!< capture -> acquire of each frame of the window, ms
	// Pacing of what is acquired: capture-time steps between consecutive frames, in
	// whole milliseconds (0..99, 100 = longer), over the same 1 s window.
	int64_t prev_cap_ns = 0;
	uint32_t step_hist[101] = {};
	while (!quit_) {
		const double now = mono_s();
		handle_events(now);
		service_still();

		bool close_now = false, open_now = false;
		Facing want;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			close_now = stream_ != XR_NULL_HANDLE && ctl_.should_close();
			if (stream_ != XR_NULL_HANDLE && !close_now && stream_size_ != open_size_) {
				// The user chose another video size: reopen when it asks for another
				// mode than the one the stream was opened for (never in a loop: a
				// stream that could not get its mode is not reopened for it).
				auto want_of = [this](StreamSize z) -> const ModeDesc & {
					return z == StreamSize::Smooth && mode_smooth_.w > 0 ? mode_smooth_ : mode_full_;
				};
				const ModeDesc &want = want_of(stream_size_), &had = want_of(open_size_);
				if (want.w != had.w || want.h != had.h) {
					if (!size_reopen_logged_) {
						LOGW("camera: video size %s: reopening at %ux%u per eye",
						     stream_size_ == StreamSize::Smooth ? "Smooth" : "Full", want.w, want.h);
						size_reopen_logged_ = true;
					}
					close_now = true;
				}
			}
			open_now = stream_ == XR_NULL_HANDLE && ctl_.should_open(now);
			want = ctl_.wanted();
		}
		if (close_now) {
			if (!keep_ready_to_close(now)) {
				continue; // waited (bounded) for the copy of the frame on screen
			}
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
				if (listed_) {
					const Facing before = ctl_.wanted();
					ctl_.set_available_facings(listed_front_, listed_rear_, mono_s());
					if (ctl_.wanted() != before) {
						LOGW("camera: the runtime lists %s cameras only: opening the %s camera",
						     listed_front_ ? "front" : "rear", listed_front_ ? "front" : "rear");
					}
				}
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
			// The frames' wake, and the worker's own (a still asked for or ready).
			struct pollfd pfd[2] = {{wake_fd_, POLLIN, 0}, {self_wake_[0], POLLIN, 0}};
			// One wait per wake, whatever the hold state: a refused acquire is retried
			// at the next wake (a published frame, our release, or the runtime's wake
			// when a release fence of ours signalled), never on a short timer.
			const int pr = poll(pfd, self_wake_[0] >= 0 ? 2 : 1, gpu_held_.worker_poll_ms());
			if (pr > 0) {
				// POSIX wake = the read end of a non-blocking pipe, one byte per
				// published frame: drain it all, then acquire the newest.
				uint8_t buf[64];
				while (read(wake_fd_, buf, sizeof(buf)) > 0) {
				}
				if ((pfd[0].revents & POLLIN) != 0) {
					gpu_held_.frame_published(); // a refused acquire may be retried (HeldFrames)
				}
				if ((pfd[1].revents & POLLIN) != 0) {
					while (read(self_wake_[0], buf, sizeof(buf)) > 0) {
					}
					// A still to ask for or to acquire: now, not after this frame.
					handle_events(mono_s());
					service_still();
					if (stream_ == XR_NULL_HANDLE) {
						continue; // an event closed it
					}
				}
			}
		} else {
			wait_ms(5);
		}

		apply_controls(reapply_controls_);
		reapply_controls_ = false;

		// GPU-buffer delivery: give back what the render thread is done with,
		// then decide whether this stream's transport is still the right one.
		drain_releases();
		if (v9_) {
			const uint64_t failed = gpu_failed_serial_.load();
			if (gpu_ && failed == serial_ && failed != gpu_failed_seen_) {
				gpu_failed_seen_ = failed;
				policy_.unusable(mono_s(), gpu_failed_permanent_.load());
			}
			const char *why = nullptr;
			if (policy_.should_switch(transport_env(), gpu_, mono_s(), &why)) {
				if (!keep_ready_to_close(mono_s())) {
					continue; // waited (bounded) for the copy of the frame on screen
				}
				LOGW("camera: transport %s: %s; re-creating the stream", gpu_ ? "LEAVING GPU buffers" : "moving to GPU buffers",
				     why != nullptr ? why : "");
				close_stream(mono_s()); // reopened after the usual guard, with the new transport
				continue;
			}
		}
		if (gpu_ && !gpu_held_.may_acquire()) {
			// At the hold budget (or the runtime said LIMIT_REACHED): no acquire until
			// a release, which wakes this thread. Never a retry loop.
			if (gpu_held_.stuck()) {
				// The runtime refuses with nothing of ours held: we cannot make progress.
				LOGW("camera: LIMIT_REACHED with no frame held by the app: GPU buffers unusable on this stream");
				policy_.unusable(mono_s(), false);
				close_stream(mono_s());
			}
			continue;
		}

		XrStereoCameraFrameDXR fr = {XR_TYPE_STEREO_CAMERA_FRAME_DXR};
		XrStereoCameraCaptureResultDXR cres = {XR_TYPE_STEREO_CAMERA_CAPTURE_RESULT_DXR}; // v8; zeroed = nothing known
		XrStereoCameraFrameHardwareBuffersDXR hb = {XR_TYPE_STEREO_CAMERA_FRAME_HARDWARE_BUFFERS_DXR};
		if (v8_) {
			fr.next = &cres;
			cres.next = gpu_ ? &hb : nullptr; // REQUIRED on a GPU stream (spec §5.10.2)
		}
		const XrResult r = acquire_(stream_, &fr);
		if (gpu_ && r == XR_ERROR_LIMIT_REACHED) {
			gpu_held_.limit_reached();
			continue;
		}
		if (gpu_ && r == XR_STEREO_CAMERA_FRAME_NOT_READY_DXR) {
			gpu_held_.not_ready(); // no new frame, or our pending-release allowance is used: wait for the wake
		}
		if (r == XR_ERROR_STEREO_CAMERA_STREAM_ENDED_DXR) {
			// The ENDED event carrying the reason (the user's Stop, ...) reaches us
			// through xrPollEvent on the render thread, often AFTER this. Do not
			// decide here: remember the handle and wait for its reason.
			ended_stream_ = stream_;
			ended_gpu_ = gpu_;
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
		// A held GPU frame not handed on is given straight back (every path below).
		struct HeldGuard
		{
			CameraStream *self;
			const XrStereoCameraFrameHardwareBuffersDXR *hb;
			uint64_t index;
			bool armed;
			~HeldGuard()
			{
				if (armed) {
					self->release_now(index, *hb);
				}
			}
		} held_guard{this, &hb, fr.frameIndex, false};
		if (gpu_ && r == XR_SUCCESS) {
			gpu_held_.acquired(fr.frameIndex);
			held_guard.armed = true;
		}
		if (r == XR_SUCCESS && fr.format == XR_STEREO_CAMERA_FORMAT_NV12_DXR) {
			// GPU frame: its geometry (the published eye = eyeRect turned by eyeRotation).
			EyeBufferMap gmap[2];
			uint32_t gbw[2] = {0, 0}, gbh[2] = {0, 0};
			if (gpu_) {
				std::string why;
				bool ok = hb.buffer[0] != nullptr && hb.buffer[1] != nullptr;
				for (uint32_t e = 0; ok && e < 2; e++) {
#ifdef __ANDROID__
					AHardwareBuffer_Desc d = {};
					AHardwareBuffer_describe((const AHardwareBuffer *)hb.buffer[e], &d);
					gbw[e] = d.width;
					gbh[e] = d.height;
#endif
					gmap[e] = eye_buffer_map(hb.eyeRect[e].offset.x, hb.eyeRect[e].offset.y, hb.eyeRect[e].extent.width,
					                         hb.eyeRect[e].extent.height, hb.eyeRotation, gbw[e], gbh[e]);
				}
				if (!ok) {
					why = "a frame without its buffers";
				} else if (!gpu_frame_geometry_ok(gmap, (uint32_t)fr.extent.width, (uint32_t)fr.extent.height, mode_.w,
				                                  mode_.h, &why)) {
					// (why set)
				}
				if (!why.empty()) {
					gpu_rejected_n_++;
					if (why != last_reject_) {
						last_reject_ = why;
						LOGW("camera: GPU frame %llu rejected: %s (eyeRect %dx%d+%d+%d, turn %u, buffer %ux%u, extent "
						     "%dx%d, mode %ux%u)",
						     (unsigned long long)fr.frameIndex, why.c_str(), hb.eyeRect[0].extent.width,
						     hb.eyeRect[0].extent.height, hb.eyeRect[0].offset.x, hb.eyeRect[0].offset.y, hb.eyeRotation,
						     gbw[0], gbh[0], fr.extent.width, fr.extent.height, mode_.w, mode_.h);
					}
					continue; // released by the guard
				}
			}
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
			if (!gpu_ && !validate_nv12_layout(lay, &why)) {
				if (why != last_reject_) {
					last_reject_ = why;
					LOGW("camera: frame %llu rejected: %s", (unsigned long long)fr.frameIndex, why.c_str());
				}
				continue;
			}
			if (!calib_gen_seen_) {
				// The numbers read at open describe this generation (the runtime
				// may start at 0: a "!= 0" test would miss its first bump).
				calib_gen_seen_ = true;
				calib_generation_ = fr.calibrationGeneration;
			} else if (fr.calibrationGeneration != calib_generation_) {
				if (raw_) {
					// The RAW numbers or the service's vertical refinement changed:
					// re-read them for this mode (§5.9: a new correction moves the
					// generation for RAW streams too).
					RawCalibration rcal;
					if (query_raw_calibration(camera_id_, &mode_, &rcal)) {
						rcal.generation = fr.calibrationGeneration;
						apply_new_calibration(rcal, fr.calibrationGeneration);
					} else {
						LOGW("camera: calibration generation %u: cannot re-read it; keeping the previous one",
						     fr.calibrationGeneration);
					}
				} else {
					// The runtime's rectification changed: re-read its numbers.
					RectifiedCalibration rc;
					if (query_calibration(camera_id_, &rc)) {
						std::lock_guard<std::mutex> lk(mutex_);
						stats_.calib = rc;
					}
				}
				calib_generation_ = fr.calibrationGeneration;
			}
			// A free pool entry (explicitly not referenced by anyone); a GPU frame's
			// metadata is its own small object (no pixels).
			PoolEntry *entry = nullptr;
			std::shared_ptr<CpuStereoFrame> meta;
			if (gpu_) {
				meta = std::make_shared<CpuStereoFrame>();
			} else {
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
			}
			CpuStereoFrame &f = gpu_ ? *meta : entry->frame;
			if (gpu_) {
				// The mode's size: the rectification and the UI work in it; the GPU
				// eye may be s x larger, same aspect (sampled in normalised coordinates).
				f.gpu = true;
				f.width = mode_.w * 2;
				f.height = mode_.h;
			} else {
				const uint8_t *slot = (const uint8_t *)map_ + (size_t)fr.slot * slot_stride_;
				const size_t ysz = (size_t)nv12_plane_bytes(lay, 0);
				const size_t uvsz = (size_t)nv12_plane_bytes(lay, 1);
				f.data.resize_uninit(ysz + uvsz);
				const int64_t c0 = mono_ns();
				std::memcpy(f.data.data(), slot + fr.planeOffset[0], ysz);
				std::memcpy(f.data.data() + ysz, slot + fr.planeOffset[1], uvsz);
				ring_copy_sum_ms_ += (mono_ns() - c0) / 1e6;
				ring_copy_n_++;
				f.gpu = false;
				f.width = lay.width;
				f.height = lay.height;
				f.y_pitch = fr.rowPitch[0];
				f.uv_pitch = fr.rowPitch[1];
				f.uv_offset = ysz;
			}
			f.rectified = fr.output == XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
			// RAW frames carry the rectification of exactly these pixels. A RAW
			// frame without one (a RECTIFIED stream the runtime could not rectify
			// delivers RAW, flagged, spec §5.1) is NEVER shown or measured.
			if (raw_ && ramp_.active()) {
				// A new vertical correction, eased in over a few frames (the pinhole
				// is kept: the picture does not zoom, the rows slide into place).
				float ra = 0, rb = 0;
				const bool more = ramp_.step(&ra, &rb);
				Rectification r;
				rectification_with_correction(ramp_base_, ra, rb, &r, false); // endpoints were checked
				r.generation = ramp_base_.generation;
				rect_ = std::make_shared<const Rectification>(r);
				if (!more) {
					LOGW("camera: vertical refinement eased in: %s", describe(r).c_str());
					std::lock_guard<std::mutex> lk(mutex_);
					stats_.rect = r;
				}
			}
			f.rect = (!f.rectified && raw_) ? rect_ : nullptr;
			if (!frame_displayable(!f.rectified, f.rect != nullptr)) {
				if (raw_drops_++ == 0) {
					LOGW("camera: frame %llu is RAW and the app has no rectification for it: dropped",
					     (unsigned long long)fr.frameIndex);
				}
				if (raw_drops_ >= 15) {
					// It keeps coming RAW: this camera is not usable as rectified.
					LOGW("camera: \"%s\" delivers RAW frames on a RECTIFIED stream: not offered again",
					     stats_.camera.name.c_str());
					unusable_ids_.push_back(camera_id_);
					{
						std::lock_guard<std::mutex> lk(mutex_);
						ctl_.on_stream_ended(EndReason::SourceLost, mono_s());
					}
					close_stream(mono_s());
				}
				continue;
			}
			f.result = CaptureResult();
			if (v8_ && cres.validFields != 0) {
				CaptureResult &cr = f.result;
				cr.has_focus_distance = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_FOCUS_DISTANCE_BIT_DXR) != 0;
				cr.focus_d = cres.focusDistanceDiopters;
				cr.has_focus_state = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_FOCUS_STATE_BIT_DXR) != 0;
				cr.focus_state = (uint32_t)cres.focusState;
				cr.has_exposure = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_EXPOSURE_TIME_BIT_DXR) != 0;
				cr.exposure_ns = cres.exposureTime;
				cr.has_iso = (cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_SENSITIVITY_BIT_DXR) != 0;
				cr.iso = cres.sensitivityIso;
				// Per-eye exposure starts only when the source stamps each lens itself;
				// never inferred from equal or missing values (spec §5.6).
				if ((cres.validFields & XR_STEREO_CAMERA_CAPTURE_RESULT_EYE_CAPTURE_TIMES_BIT_DXR) != 0 &&
				    time_to_timespec_ != nullptr) {
					auto fn = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(time_to_timespec_);
					struct timespec a = {}, b = {};
					if (XR_SUCCEEDED(fn(instance_, cres.eyeCaptureTime[0], &a)) &&
					    XR_SUCCEEDED(fn(instance_, cres.eyeCaptureTime[1], &b))) {
						cr.has_eye_times = true;
						cr.eye_ns[0] = (int64_t)a.tv_sec * 1000000000LL + a.tv_nsec;
						cr.eye_ns[1] = (int64_t)b.tv_sec * 1000000000LL + b.tv_nsec;
					}
				}
			}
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
				window_lats.push_back((float)((double)(tnow - cap_ns) / 1e6));
				if (prev_cap_ns > 0 && cap_ns > prev_cap_ns) {
					const int64_t ms = (cap_ns - prev_cap_ns + 500000) / 1000000;
					step_hist[ms > 100 ? 100 : ms]++;
				}
				prev_cap_ns = cap_ns;
			}

			std::lock_guard<std::mutex> lk(mutex_);
			const bool first = !ctl_.streaming();
			ctl_.on_first_frame();
			f.stream_generation = ctl_.stream_generation();
			// Stamp the frame with the stream that delivered it (stats_ may already
			// describe the camera the user asked for next).
			f.id.valid = true;
			f.id.generation = f.stream_generation;
			f.id.facing = ctl_.streaming_facing();
			f.id.orientation_deg = stats_.camera.orientation_deg;
			f.calib = stats_.calib;
			if (first) {
				stats_.first_frame_ms = (float)((tnow - start_ns_) / 1e6);
				LOGW("camera: first frame %.0f ms after the start: %ux%u pitch %u/%u output=%s exposure-time=%d "
				     "capture-result=0x%llx",
				     stats_.first_frame_ms, f.width, f.height, f.y_pitch, f.uv_pitch,
				     f.rectified ? "RECTIFIED" : "RAW", (int)f.time.exposure_time,
				     (unsigned long long)(v8_ ? cres.validFields : 0));
			}
			stats_.result = f.result;
			if (last_index != 0 && fr.frameIndex > last_index + 1) {
				stats_.index_gaps += fr.frameIndex - last_index - 1;
			}
			last_index = fr.frameIndex;
			stats_.frames++;
			window_frames++;
			if (gpu_) {
				// The held frame: its own references to the buffers, its fences, the
				// stream it is released on. The one it replaces goes to the release
				// scheduler when the render thread lets go of it too.
				auto g = std::make_shared<GpuStereoFrame>();
				for (uint32_t e = 0; e < 2; e++) {
#ifdef __ANDROID__
					AHardwareBuffer_acquire((AHardwareBuffer *)hb.buffer[e]);
#endif
					g->buffer[e] = hb.buffer[e];
					g->buf_w[e] = gbw[e];
					g->buf_h[e] = gbh[e];
					g->buffer_index[e] = hb.bufferIndex[e];
					g->map[e] = gmap[e];
					g->acquire_fd[e] = hb.acquireFenceFd[e];
				}
				g->buffer_set = hb.bufferSetId;
				g->xr_model = (uint32_t)hb.ycbcrModel;
				g->xr_range = (uint32_t)hb.ycbcrRange;
				g->frame_index = fr.frameIndex;
				g->serial = serial_;
				g->meta = meta;
				g->sched = sched_;
				held_guard.armed = false; // owned by g now
				if (gpu_frames_n_++ == 0) {
					LOGW("camera: first GPU frame: buffer set %llu, eye %ux%u (mode %ux%u), turn %u, Y'CbCr model %u "
					     "range %u as stated (0 = the driver's suggestion), acquire fences %s",
					     (unsigned long long)hb.bufferSetId, gmap[0].eye_w, gmap[0].eye_h, mode_.w, mode_.h,
					     hb.eyeRotation, (uint32_t)hb.ycbcrModel, (uint32_t)hb.ycbcrRange,
					     (hb.acquireFenceFd[0] >= 0 || hb.acquireFenceFd[1] >= 0) ? "yes" : "none (complete)");
				}
				if (latest_gpu_) {
					gpu_replaced_n_++;
				}
				latest_gpu_ = std::move(g);
				latest_ = meta;
			} else {
				// Published with its own control block: the entry is free again when
				// the last reader lets go.
				entry->busy = true;
				latest_ = std::shared_ptr<const CpuStereoFrame>(&entry->frame, [entry](const CpuStereoFrame *) {
					entry->busy = false;
				});
			}
			publish_card_locked();
		}
		if (tnow - window_t0 >= 1000000000LL) {
			XrStereoCameraStreamStatsDXR st = {XR_TYPE_STEREO_CAMERA_STREAM_STATS_DXR};
			const bool have = XR_SUCCEEDED(stream_stats_(stream_, &st));
			std::lock_guard<std::mutex> lk(mutex_);
			const double secs = (double)(tnow - window_t0) / 1e9;
			stats_.fps = (float)(window_frames / secs);
			stats_.mean_latency_ms = window_frames ? (float)(window_lat / window_frames) : 0.0f;
			stats_.ring_copy_ms = ring_copy_n_ ? (float)(ring_copy_sum_ms_ / ring_copy_n_) : 0.0f;
			ring_copy_sum_ms_ = 0;
			ring_copy_n_ = 0;
			if (stats_.frames >= 300 && !summary_logged_) {
				// Once per stream, ~10 s in: the transport's cost, for the record.
				summary_logged_ = true;
				LOGW("camera: transport after %llu frames: %.2f fps acquired (source %.2f), ring copy %.2f ms per "
				     "frame (%.1f MB), capture -> acquire %.1f ms, gaps %llu",
				     (unsigned long long)stats_.frames, stats_.fps, have ? st.sourceFrameRate : 0.0f,
				     stats_.ring_copy_ms, map_size_ / (double)std::max(1u, slot_count_) / 1e6, stats_.mean_latency_ms,
				     (unsigned long long)stats_.index_gaps);
			}
			if (have) {
				stats_.source_fps = st.sourceFrameRate;
				stats_.service_delivered_fps = st.deliveredFrameRate;
			}
			// capture -> acquire as min / median / max: the mean hides a stream that
			// alternates between two delays.
			float lat_min = 0, lat_med = 0, lat_max = 0;
			if (!window_lats.empty()) {
				std::sort(window_lats.begin(), window_lats.end());
				lat_min = window_lats.front();
				lat_med = window_lats[window_lats.size() / 2];
				lat_max = window_lats.back();
			}
			window_lats.clear();
			// The capture-time steps of this window, e.g. "34x27 51x2": an even
			// cadence is one value; mixed steps are what a moving picture shows as jerks.
			std::string steps;
			for (int i = 0; i <= 100; i++) {
				if (step_hist[i] != 0) {
					char b[24];
					std::snprintf(b, sizeof(b), "%s%d%sx%u", steps.empty() ? "" : " ", i, i == 100 ? "+" : "", step_hist[i]);
					steps += b;
					step_hist[i] = 0;
				}
			}
			LOGI("camera: %.1f fps acquired (service: source %.1f, delivered %.1f), latency %.1f ms (capture -> acquire "
			     "min %.1f / median %.1f / max %.1f), gaps %llu, ring copy %.2f ms, capture steps ms [%s]",
			     stats_.fps, stats_.source_fps, stats_.service_delivered_fps, stats_.mean_latency_ms, lat_min, lat_med,
			     lat_max, (unsigned long long)stats_.index_gaps, stats_.ring_copy_ms, steps.c_str());
			if (gpu_) {
				LOGI("camera: GPU buffers: held %u/%u, released %llu (%llu fenced), waiting on the GPU %zu, refused at the "
				     "limit %llu, rejected %llu",
				     gpu_held_.held(), gpu_held_.max(), (unsigned long long)gpu_released_n_,
				     (unsigned long long)gpu_release_fenced_n_, sched_->waiting(),
				     (unsigned long long)gpu_held_.limit_refusals(), (unsigned long long)gpu_rejected_n_);
			}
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

bool
CameraStream::lists_facing(Facing facing) const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return ctl_.has_facing(facing);
}

} // namespace dxrcam
