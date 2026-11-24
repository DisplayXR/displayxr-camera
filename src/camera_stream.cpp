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
 * the process. Hence ConnectionGate.
 */

#include <time.h>
#define XR_USE_TIMESPEC
#include "camera_stream.h"

#include <openxr/openxr_platform.h>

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

} // namespace

CameraStream::~CameraStream()
{
	stop();
}

bool
CameraStream::init(XrInstance instance, XrSystemId system, uint32_t spec_version)
{
	instance_ = instance;
	system_ = system;
	spec_ = spec_version;
	if (!get_fn(instance, "xrEnumerateStereoCamerasDXR", &enumerate_) ||
	    !get_fn(instance, "xrGetStereoCameraCalibrationDXR", &calib_) ||
	    !get_fn(instance, "xrCreateStereoCameraStreamDXR", &create_) ||
	    !get_fn(instance, "xrDestroyStereoCameraStreamDXR", &destroy_) ||
	    !get_fn(instance, "xrStartStereoCameraStreamDXR", &start_) ||
	    !get_fn(instance, "xrStopStereoCameraStreamDXR", &stop_) ||
	    !get_fn(instance, "xrGetStereoCameraStreamInfoDXR", &info_) ||
	    !get_fn(instance, "xrAcquireStereoCameraFrameDXR", &acquire_) ||
	    !get_fn(instance, "xrGetStereoCameraStreamStatsDXR", &stream_stats_)) {
		LOGE("XR_DXR_stereo_camera: entry points missing");
		return false;
	}
	get_fn(instance, "xrConvertTimeToTimespecTimeKHR", &time_to_timespec_);
	return true;
}

void
CameraStream::start(Facing facing)
{
	want_facing_ = (int)facing;
	if (thread_.joinable()) {
		return;
	}
	quit_ = false;
	thread_ = std::thread([this] { run(); });
}

void
CameraStream::stop()
{
	quit_ = true;
	wake_cv_.notify_all();
	if (thread_.joinable()) {
		thread_.join();
	}
}

void
CameraStream::set_facing(Facing facing)
{
	if (want_facing_.exchange((int)facing) != (int)facing) {
		LOGW("camera: switching to the %s camera", facing == Facing::Front ? "front" : "rear");
		wake_cv_.notify_all();
	}
}

void
CameraStream::set_gate(bool permission_granted, bool session_visible)
{
	permission_ = permission_granted;
	visible_ = session_visible;
	wake_cv_.notify_all();
}

void
CameraStream::on_event(const XrEventDataBuffer &ev)
{
	if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STREAM_ENDED_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStreamEndedDXR *>(&ev);
		LOGW("camera: the runtime ended a stream (reason %d)", (int)e->reason);
		ended_ = true;
		wake_cv_.notify_all();
	} else if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERA_STATE_CHANGED_DXR) {
		const auto *e = reinterpret_cast<const XrEventDataStereoCameraStateChangedDXR *>(&ev);
		LOGW("camera: camera %llu state -> %d", (unsigned long long)e->cameraId, (int)e->state);
		std::lock_guard<std::mutex> lk(mutex_);
		if (e->cameraId == stats_.camera.id) {
			stats_.camera.state = (int32_t)e->state;
			if (stream_ != XR_NULL_HANDLE && e->state != XR_STEREO_CAMERA_STATE_AVAILABLE_DXR) {
				stats_.phase = e->state == XR_STEREO_CAMERA_STATE_UNAVAILABLE_DXR ? CameraPhase::Unavailable
				                                                                  : CameraPhase::Suspended;
				stats_.status = "paused by the runtime";
			}
		}
	} else if (ev.type == XR_TYPE_EVENT_DATA_STEREO_CAMERAS_CHANGED_DXR) {
		LOGW("camera: the camera list changed");
	}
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
CameraStream::set_status(const std::string &s, bool warn, CameraPhase phase)
{
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.status = s;
	stats_.phase = phase;
	if (s != last_status_) {
		last_status_ = s;
		if (warn) {
			LOGW("camera: %s", s.c_str());
		}
	}
}

bool
CameraStream::sleep_for_ms(int ms)
{
	std::unique_lock<std::mutex> lk(wake_mutex_);
	wake_cv_.wait_for(lk, std::chrono::milliseconds(ms), [this] { return quit_.load(); });
	return !quit_;
}

bool
CameraStream::open_stream()
{
	const Facing want = (Facing)want_facing_.load();

	uint32_t n = 0;
	XrResult r = enumerate_(instance_, system_, 0, &n, nullptr);
	if (XR_FAILED(r) || n == 0) {
		set_status(XR_FAILED(r) ? std::string("enumerate failed: ") + result_name(r)
		                        : "no camera (the runtime enumerates none)",
		           true, CameraPhase::Unavailable);
		return false;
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
		set_status(std::string("enumerate failed: ") + result_name(r), true, CameraPhase::Unavailable);
		return false;
	}
	int pick = -1;
	for (uint32_t i = 0; i < n; i++) {
		const auto &p = props[i];
		const int32_t o = orient[i].frameOrientationDegrees == XR_STEREO_CAMERA_FRAME_ORIENTATION_UNKNOWN_DXR
		                      ? -1
		                      : (int32_t)orient[i].frameOrientationDegrees;
		LOGW("camera [%u] id=%llu \"%s\" flags=0x%llx state=%d eye=%dx%d rate=%.1f baseline=%.1f mm hfov=%.1f "
		     "orientation=%d fmts=0x%llx transports=0x%llx",
		     i, (unsigned long long)p.cameraId, p.displayName, (unsigned long long)p.flags, (int)p.state,
		     p.eyeExtent.width, p.eyeExtent.height, p.maxFrameRate, p.baselineMm, p.horizontalFovDeg, (int)o,
		     (unsigned long long)p.supportedFormats, (unsigned long long)p.supportedTransports);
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
	if (pick < 0) {
		set_status(std::string("no rectifiable ") + (want == Facing::Front ? "front" : "rear") + " camera", true, CameraPhase::Unavailable);
		return false;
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
	r = create_(instance_, &ci, &stream_);
	if (XR_FAILED(r)) {
		set_status(std::string("create stream: ") + result_name(r), true, CameraPhase::Unavailable);
		stream_ = XR_NULL_HANDLE;
		return false;
	}
	set_status("waiting for camera permission (the runtime's dialog)", true, CameraPhase::WaitingForRuntime);
	const int64_t t0 = mono_ns();
	// May block for the consent dialog: keep the render thread off the shared
	// connection meanwhile (ConnectionGate).
	if (conn_gate_ != nullptr) {
		conn_gate_->begin_blocking_call();
	}
	r = start_(stream_);
	XrStereoCameraCalibrationDXR cal = {XR_TYPE_STEREO_CAMERA_CALIBRATION_DXR};
	cal.output = XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
	XrResult rcal = XR_ERROR_RUNTIME_FAILURE;
	if (XR_SUCCEEDED(r)) {
		rcal = calib_(instance_, cam.cameraId, &cal); // also a consent point (§7.1)
	}
	if (conn_gate_ != nullptr) {
		conn_gate_->end_blocking_call();
	}
	if (XR_FAILED(r)) {
		set_status(std::string("start: ") + result_name(r) + " (" + std::to_string((int)r) + ")", true,
		           r == XR_ERROR_STEREO_CAMERA_BUSY_DXR ? CameraPhase::Suspended : CameraPhase::Unavailable);
		destroy_(stream_);
		stream_ = XR_NULL_HANDLE;
		return false;
	}
	LOGW("camera: stream started on \"%s\" (%s) in %.0f ms", cam.displayName,
	     want == Facing::Front ? "front" : "rear", (mono_ns() - t0) / 1e6);

	RectifiedCalibration rc;
	r = rcal;
	if (XR_SUCCEEDED(r)) {
		rc.valid = true;
		rc.eye_w = (uint32_t)cal.eye[0].imageExtent.width;
		rc.eye_h = (uint32_t)cal.eye[0].imageExtent.height;
		rc.fx = cal.eye[0].fx;
		rc.fy = cal.eye[0].fy;
		rc.cx_left = cal.eye[0].cx;
		rc.cx_right = cal.eye[1].cx;
		rc.cy = cal.eye[0].cy;
		rc.baseline_mm = cal.baselineMm;
		LOGW("camera: rectified calibration %ux%u f=%.1f/%.1f cx=%.1f/%.1f cy=%.1f baseline %.2f mm", rc.eye_w,
		     rc.eye_h, rc.fx, rc.fy, rc.cx_left, rc.cx_right, rc.cy, rc.baseline_mm);
	} else {
		LOGW("camera: rectified calibration -> %s (%d)", result_name(r), (int)r);
	}

	XrStereoCameraStreamTransportDXR tr = {XR_TYPE_STEREO_CAMERA_STREAM_TRANSPORT_DXR};
	XrStereoCameraStreamInfoDXR si = {XR_TYPE_STEREO_CAMERA_STREAM_INFO_DXR};
	si.next = &tr;
	r = info_(stream_, &si);
	section_fd_ = (int)tr.sectionHandle;
	wake_fd_ = (int)tr.wakeHandle;
	if (XR_FAILED(r) || section_fd_ < 0 || tr.sectionSize == 0) {
		set_status(std::string("stream info: ") + result_name(r), true, CameraPhase::Unavailable);
		close_stream();
		return false;
	}
	map_ = mmap(nullptr, tr.sectionSize, PROT_READ, MAP_SHARED, section_fd_, 0);
	if (map_ == MAP_FAILED) {
		map_ = nullptr;
		set_status("cannot map the frame ring", true, CameraPhase::Unavailable);
		close_stream();
		return false;
	}
	map_size_ = tr.sectionSize;
	slot_stride_ = tr.slotStride;
	LOGW("camera: stream %dx%d fmt=%d output=%d rate cap %.1f; ring %u x %llu B, wake fd %d", si.extent.width,
	     si.extent.height, (int)si.format, (int)si.output, si.maxFrameRate, tr.slotCount,
	     (unsigned long long)tr.slotStride, wake_fd_);

	open_facing_ = want;
	ended_ = false;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		stats_ = CameraStats();
		stats_.camera = info;
		stats_.facing = want;
		stats_.calib = rc;
		stats_.extent_w = (uint32_t)si.extent.width;
		stats_.extent_h = (uint32_t)si.extent.height;
		latest_.reset();
	}
	set_status("waiting for frames", false, CameraPhase::Suspended);
	return true;
}

void
CameraStream::close_stream()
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
		LOGW("camera: stream stopped");
	}
	std::lock_guard<std::mutex> lk(mutex_);
	stats_.streaming = false;
}

void
CameraStream::run()
{
	uint64_t last_index = 0;
	int64_t window_t0 = 0;
	uint64_t window_frames = 0;
	double window_lat = 0;
	while (!quit_) {
		if (!permission_ || !visible_) {
			if (stream_ != XR_NULL_HANDLE) {
				close_stream();
			}
			set_status(!permission_ ? "waiting for the CAMERA permission" : "waiting for the session", false,
			           !permission_ ? CameraPhase::WaitingForPermission : CameraPhase::Starting);
			sleep_for_ms(200);
			continue;
		}
		if (stream_ == XR_NULL_HANDLE) {
			if (!open_stream()) {
				sleep_for_ms(2000);
				continue;
			}
			last_index = 0;
			window_t0 = mono_ns();
			window_frames = 0;
			window_lat = 0;
		}
		if (ended_ || (int)open_facing_ != want_facing_.load()) {
			close_stream();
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
			sleep_for_ms(5);
		}

		XrStereoCameraFrameDXR fr = {XR_TYPE_STEREO_CAMERA_FRAME_DXR};
		XrResult r = acquire_(stream_, &fr);
		if (r == XR_ERROR_STEREO_CAMERA_STREAM_ENDED_DXR) {
			set_status("stream ended by the runtime; reopening", true, CameraPhase::Suspended);
			close_stream();
			sleep_for_ms(500);
			continue;
		}
		if (XR_FAILED(r)) {
			set_status(std::string("acquire: ") + result_name(r), true, CameraPhase::Unavailable);
			close_stream();
			sleep_for_ms(1000);
			continue;
		}
		const int64_t now = mono_ns();
		if (r == XR_SUCCESS && fr.format == XR_STEREO_CAMERA_FORMAT_NV12_DXR) {
			// Copy out of the pinned slot into a free pooled buffer.
			std::shared_ptr<CpuStereoFrame> f;
			for (auto &p : pool_) {
				if (p.use_count() == 1) {
					f = p;
					break;
				}
			}
			if (!f) {
				f = std::make_shared<CpuStereoFrame>();
				if (pool_.size() < 6) {
					pool_.push_back(f);
				}
			}
			const uint8_t *slot = (const uint8_t *)map_ + (size_t)fr.slot * slot_stride_;
			const size_t ysz = (size_t)fr.rowPitch[0] * (size_t)fr.extent.height;
			const size_t uvsz = (size_t)fr.rowPitch[1] * (size_t)(fr.extent.height / 2);
			f->data.resize(ysz + uvsz);
			std::memcpy(f->data.data(), slot + fr.planeOffset[0], ysz);
			std::memcpy(f->data.data() + ysz, slot + fr.planeOffset[1], uvsz);
			f->width = (uint32_t)fr.extent.width;
			f->height = (uint32_t)fr.extent.height;
			f->y_pitch = fr.rowPitch[0];
			f->uv_pitch = fr.rowPitch[1];
			f->uv_offset = ysz;
			f->rectified = fr.output == XR_STEREO_CAMERA_OUTPUT_RECTIFIED_DXR;
			f->calib_generation = fr.calibrationGeneration;
			f->time.frame_index = fr.frameIndex;
			f->time.exposure_time = fr.captureTimeIsExposure == XR_TRUE;
			int64_t cap_ns = 0;
			if (time_to_timespec_ != nullptr) {
				struct timespec ts = {};
				auto fn = reinterpret_cast<PFN_xrConvertTimeToTimespecTimeKHR>(time_to_timespec_);
				if (XR_SUCCEEDED(fn(instance_, fr.captureTime, &ts))) {
					cap_ns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
				}
			}
			// One stamp per pair in this transport: both lenses get it.
			f->time.left_ns = f->time.right_ns = cap_ns;
			if (cap_ns > 0) {
				window_lat += (double)(now - cap_ns) / 1e6;
			}

			std::lock_guard<std::mutex> lk(mutex_);
			if (stats_.frames == 0) {
				LOGW("camera: first frame %ux%u pitch %u/%u output=%s exposure-time=%d", f->width, f->height,
				     f->y_pitch, f->uv_pitch, f->rectified ? "RECTIFIED" : "RAW", (int)f->time.exposure_time);
				if (!f->rectified) {
					LOGW("camera: the runtime delivers RAW frames (it could not rectify) — preview only");
				}
			}
			if (last_index != 0 && fr.frameIndex > last_index + 1) {
				stats_.index_gaps += fr.frameIndex - last_index - 1;
			}
			last_index = fr.frameIndex;
			stats_.frames++;
			stats_.streaming = true;
			stats_.status = "streaming";
			stats_.phase = CameraPhase::Streaming;
			window_frames++;
			latest_ = f;
		}
		if (now - window_t0 >= 1000000000LL) {
			XrStereoCameraStreamStatsDXR st = {XR_TYPE_STEREO_CAMERA_STREAM_STATS_DXR};
			const bool have = XR_SUCCEEDED(stream_stats_(stream_, &st));
			std::lock_guard<std::mutex> lk(mutex_);
			const double secs = (double)(now - window_t0) / 1e9;
			stats_.fps = (float)(window_frames / secs);
			stats_.mean_latency_ms = window_frames ? (float)(window_lat / window_frames) : 0.0f;
			if (have) {
				stats_.source_fps = st.sourceFrameRate;
				stats_.service_delivered_fps = st.deliveredFrameRate;
			}
			LOGI("camera: %.1f fps acquired (service: source %.1f, delivered %.1f), latency %.1f ms, gaps %llu",
			     stats_.fps, stats_.source_fps, stats_.service_delivered_fps, stats_.mean_latency_ms,
			     (unsigned long long)stats_.index_gaps);
			window_t0 = now;
			window_frames = 0;
			window_lat = 0;
		}
	}
	close_stream();
}

} // namespace dxrcam
