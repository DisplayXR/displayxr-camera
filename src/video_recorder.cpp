// Copyright 2026, The DisplayXR Project and its contributors
// SPDX-License-Identifier: Apache-2.0
/*!
 * @file
 * @brief  Video recording, see video_recorder.h.
 */

#define VK_USE_PLATFORM_ANDROID_KHR
#include "video_recorder.h"

#include "capture_meta.h"
#include "capture_sweep.h"
#include "log.h"
#include "thumbnail.h"

#include "dxrmedia/video.h"
#include "dxrmedia/xmp.h"

#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <vulkan/vulkan_android.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <sys/system_properties.h>

namespace dxrcam {

namespace {

constexpr int32_t kAudioRate = 48000;
constexpr int32_t kColorFormatSurface = 0x7F000789; // MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface

int64_t
now_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

AMediaCodec *
configure_hevc(const SbsLayout &l, int32_t bitrate, media_status_t *status)
{
	AMediaCodec *c = AMediaCodec_createEncoderByType("video/hevc");
	if (c == nullptr) {
		*status = AMEDIA_ERROR_UNSUPPORTED;
		return nullptr;
	}
	AMediaFormat *vf = AMediaFormat_new();
	AMediaFormat_setString(vf, AMEDIAFORMAT_KEY_MIME, "video/hevc");
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_WIDTH, (int32_t)l.width);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_HEIGHT, (int32_t)l.height);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_FORMAT, kColorFormatSurface);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_BIT_RATE, bitrate);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_FRAME_RATE, 30);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_PROFILE, 1);        // HEVCProfileMain
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_STANDARD, 1); // BT.709 (FORMAT.md 3.1)
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_RANGE, 2);    // limited
	AMediaFormat_setInt32(vf, AMEDIAFORMAT_KEY_COLOR_TRANSFER, 3); // SDR video
	*status = AMediaCodec_configure(c, vf, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
	AMediaFormat_delete(vf);
	if (*status != AMEDIA_OK) {
		AMediaCodec_delete(c);
		return nullptr;
	}
	return c;
}

} // namespace

bool
VideoRecorder::init(const VkCtx &ctx, const VideoVulkanCaps &caps, const CaptureHost *host, uint32_t slots)
{
	ctx_ = ctx;
	caps_ = caps;
	host_ = host;
	slots_ = std::min(slots, 4u);
	ok_ = caps.surface && caps.swapchain && caps.instance != VK_NULL_HANDLE;
	for (uint32_t i = 0; i < slots_ && ok_; i++) {
		VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
		ok_ = vkCreateSemaphore(ctx.device, &si, nullptr, &acquire_sems_[i]) == VK_SUCCESS;
	}
	LOGW("video: %s (Vulkan surface %d, swapchain %d, display timing %d: %s)",
	     ok_ ? "recording available" : "recording NOT available", (int)caps.surface, (int)caps.swapchain,
	     (int)caps.display_timing,
	     caps.display_timing ? "frames stamped with their capture time, pause offered"
	                         : "frames stamped when queued, no pause");
	return ok_;
}

void
VideoRecorder::mirror_locked()
{
	switch (sm_.state()) {
	case RecorderStateMachine::State::Idle: state_ = State::Idle; break;
	case RecorderStateMachine::State::Starting: state_ = State::Starting; break;
	case RecorderStateMachine::State::Recording: state_ = State::Recording; break;
	case RecorderStateMachine::State::Paused: state_ = State::Paused; break;
	case RecorderStateMachine::State::Finishing: state_ = State::Finishing; break;
	}
}

void
VideoRecorder::spawn_finish_locked()
{
	{
		std::lock_guard<std::mutex> lk(mutex_);
		stop_requested_ = true;
	}
	cv_.notify_all();
	if (finish_thread_.joinable()) {
		finish_thread_.join(); // the previous clip's, long done (a clip starts only from Idle)
	}
	finish_thread_ = std::thread(&VideoRecorder::finish, this);
}

void
VideoRecorder::destroy()
{
	stop("the app closes");
	if (setup_thread_.joinable()) {
		setup_thread_.join();
	}
	// Review 2 #1: the setup may have reached Recording (or Finishing) after the stop
	// above: look again now that it is done.
	stop("the app closes");
	if (finish_thread_.joinable()) {
		finish_thread_.join(); // bounded: its waits time out
	}
	destroy_swapchain(); // the device is idle here
	if (pass_ok_) {
		pass_.destroy();
		pass_ok_ = false;
	}
	for (VkSemaphore &s : acquire_sems_) {
		if (s != VK_NULL_HANDLE) {
			vkDestroySemaphore(ctx_.device, s, nullptr);
			s = VK_NULL_HANDLE;
		}
	}
	ok_ = false;
}

double
VideoRecorder::elapsed_s(int64_t t) const
{
	std::lock_guard<std::mutex> lk(mutex_);
	return timeline_.elapsed_s(t);
}

std::string
VideoRecorder::take_stop_notice()
{
	std::lock_guard<std::mutex> lk(mutex_);
	std::string s;
	s.swap(stop_notice_);
	return s;
}

void
VideoRecorder::reset_session()
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (vfmt_ != nullptr) {
		AMediaFormat_delete(vfmt_);
	}
	if (afmt_ != nullptr) {
		AMediaFormat_delete(afmt_);
	}
	vfmt_ = afmt_ = nullptr;
	want_audio_ = audio_failed_ = mux_started_ = mux_failed_ = meta_dropped_ = false;
	vtrack_ = atrack_ = mtrack_ = -1;
	vfmt_t_ = 0;
	pending_.clear();
	video_eos_ = audio_eos_ = stop_requested_ = false;
	frames_in_ = frames_out_ = frames_dropped_busy_ = meta_unmatched_ = audio_frames_ = samples_written_ = 0;
	encode_cpu_ns_ = 0;
	encode_cpu_n_ = 0;
	meta_ = FrameMetaQueue();
	budget_ = EncoderBudget();
	conv_values_.clear();
	timeline_ = RecordingTimeline();
}

bool
VideoRecorder::create_swapchain(ANativeWindow *win, uint32_t w, uint32_t h, std::string *why)
{
	VkAndroidSurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
	si.window = win;
	if (vkCreateAndroidSurfaceKHR(caps_.instance, &si, nullptr, &surface_) != VK_SUCCESS) {
		*why = "vkCreateAndroidSurfaceKHR failed on the encoder's surface";
		return false;
	}
	VkBool32 supported = VK_FALSE;
	vkGetPhysicalDeviceSurfaceSupportKHR(ctx_.phys, ctx_.queue_family, surface_, &supported);
	if (!supported) {
		*why = "the queue cannot present to the encoder's surface";
		return false;
	}
	VkSurfaceCapabilitiesKHR sc;
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.phys, surface_, &sc);
	uint32_t n = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, surface_, &n, nullptr);
	std::vector<VkSurfaceFormatKHR> fmts(n);
	vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, surface_, &n, fmts.data());
	VkSurfaceFormatKHR fmt = {VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
	for (const VkSurfaceFormatKHR &f : fmts) {
		// UNORM: the shader's values are already the encoded RGB the encoder converts to YUV.
		if (f.format == VK_FORMAT_R8G8B8A8_UNORM) {
			fmt = f;
		}
	}
	if (fmt.format == VK_FORMAT_UNDEFINED) {
		*why = "the encoder's surface offers no R8G8B8A8_UNORM";
		return false;
	}
	VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
	ci.surface = surface_;
	ci.minImageCount = std::max(sc.minImageCount, 5u); // the encoder holds ~1.5 frames (STAGE0: 41-52 ms)
	if (sc.maxImageCount > 0) {
		ci.minImageCount = std::min(ci.minImageCount, sc.maxImageCount);
	}
	ci.imageFormat = fmt.format;
	ci.imageColorSpace = fmt.colorSpace;
	ci.imageExtent = {w, h};
	ci.imageArrayLayers = 1;
	ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	ci.compositeAlpha = (sc.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
	                        ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
	                        : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
	ci.presentMode = VK_PRESENT_MODE_FIFO_KHR; // every frame reaches the encoder, none replaced
	ci.clipped = VK_FALSE;
	const VkResult r = vkCreateSwapchainKHR(ctx_.device, &ci, nullptr, &swapchain_);
	if (r != VK_SUCCESS) {
		*why = "vkCreateSwapchainKHR on the encoder's surface -> " + std::to_string((int)r);
		return false;
	}
	vkGetSwapchainImagesKHR(ctx_.device, swapchain_, &n, nullptr);
	images_.resize(n);
	vkGetSwapchainImagesKHR(ctx_.device, swapchain_, &n, images_.data());
	views_.assign(n, VK_NULL_HANDLE);
	done_sems_.assign(n, VK_NULL_HANDLE);
	for (uint32_t i = 0; i < n; i++) {
		VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		vi.image = images_[i];
		vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vi.format = fmt.format;
		vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
		if (vkCreateImageView(ctx_.device, &vi, nullptr, &views_[i]) != VK_SUCCESS ||
		    vkCreateSemaphore(ctx_.device, &sci, nullptr, &done_sems_[i]) != VK_SUCCESS) {
			*why = "encoder image views";
			return false;
		}
	}
	if (pass_ok_ && pass_format_ != fmt.format) {
		pass_.destroy(); // no frame uses it: the previous clip's swapchain is gone (start() checks)
		pass_ok_ = false;
	}
	if (!pass_ok_) {
		pass_ok_ = pass_.init(ctx_, fmt.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, slots_);
		pass_format_ = fmt.format;
		if (!pass_ok_) {
			*why = "the capture pass for the encoder could not be created";
			return false;
		}
	}
	{
		std::lock_guard<std::mutex> lk(mutex_);
		budget_ = EncoderBudget(n > 1 ? n - 1 : 1);
	}
	LOGW("video: encoder surface swapchain %ux%u, %u images, FIFO", w, h, n);
	return true;
}

void
VideoRecorder::destroy_swapchain()
{
	VkDevice d = ctx_.device;
	for (size_t i = 0; i < views_.size(); i++) {
		if (views_[i] != VK_NULL_HANDLE) {
			if (pass_ok_) {
				pass_.forget(views_[i]);
			}
			vkDestroyImageView(d, views_[i], nullptr);
		}
		if (done_sems_[i] != VK_NULL_HANDLE) {
			vkDestroySemaphore(d, done_sems_[i], nullptr);
		}
	}
	views_.clear();
	done_sems_.clear();
	images_.clear();
	if (swapchain_ != VK_NULL_HANDLE) {
		vkDestroySwapchainKHR(d, swapchain_, nullptr);
		swapchain_ = VK_NULL_HANDLE;
	}
	if (surface_ != VK_NULL_HANDLE) {
		vkDestroySurfaceKHR(caps_.instance, surface_, nullptr);
		surface_ = VK_NULL_HANDLE;
	}
	if (window_ != nullptr) {
		ANativeWindow_release(window_);
		window_ = nullptr;
	}
	pending_present_ = false;
}

void
VideoRecorder::release_codecs()
{
	if (venc_ != nullptr) {
		AMediaCodec_stop(venc_);
		AMediaCodec_delete(venc_);
		venc_ = nullptr;
	}
	if (aenc_ != nullptr) {
		AMediaCodec_stop(aenc_);
		AMediaCodec_delete(aenc_);
		aenc_ = nullptr;
	}
	if (astream_ != nullptr) {
		AAudioStream_requestStop(astream_);
		AAudioStream_close(astream_);
		astream_ = nullptr;
	}
}

dxrmedia::StereoMeta
VideoRecorder::clip_xmp(bool with_median)
{
	CaptureFacts f;
	f.make = host_->make;
	f.model = host_->model;
	f.software = host_->software;
	f.time = ctx0_.time;
	f.front = front_;
	f.camera_name = camera_name_;
	f.eye_w = layout_.eye_w;
	f.eye_h = layout_.eye_h;
	f.stored = geo_.stored; // invalid when unknown (review #11)
	f.baseline_mm = geo_.baseline_mm;
	f.turn180 = turn180_;
	Rectification rect_file; // read by stereo_meta_of below only
	RawCalibration raw_file;
	if (app_rect_ && raw0_.valid) {
		rect_file = turn180_ ? rectification_turned_180(rect0_) : rect0_;
		raw_file = turn180_ ? raw_calibration_turned_180(raw0_) : raw0_;
		f.rect = &rect_file;
		f.raw = &raw_file;
	}
	f.calibration_generation = calib_generation_;
	f.calibration_source = (app_rect_ && raw0_.valid) ? raw0_.source : cal0_.source;
	if (with_median) {
		std::lock_guard<std::mutex> lk(mutex_);
		float med = 0;
		if (clip_median(conv_values_, &med)) { // values already in the stored geometry
			f.conv.valid = true;
			f.conv.c = med; // FORMAT.md 3.2: the median of the clip
			f.conv.source = ctx0_.conv.source;
		}
	}
	f.pixel_source = "stream";
	return stereo_meta_of(f);
}

bool
VideoRecorder::write_sidecar(const dxrmedia::StereoMeta &m)
{
	std::string packet;
	if (!dxrmedia::xmp_serialize(m, packet)) {
		return false;
	}
	const std::string p = sidecar_path(path_), tmp = p + ".tmp";
	FILE *f = std::fopen(tmp.c_str(), "wb");
	if (f == nullptr) {
		return false;
	}
	const bool ok = std::fwrite(packet.data(), 1, packet.size(), f) == packet.size() && std::fflush(f) == 0 &&
	                fsync(fileno(f)) == 0;
	std::fclose(f);
	return ok && std::rename(tmp.c_str(), p.c_str()) == 0; // replaced whole or not at all
}

bool
VideoRecorder::start(const ShotContext &ctx, uint32_t eye_w, uint32_t eye_h, bool with_audio, std::string *why)
{
	if (!ok_) {
		*why = "recording is not available on this device (no Vulkan surface support)";
		return false;
	}
	std::unique_lock<std::mutex> slk(sm_mutex_);
	if (sm_.state() != RecorderStateMachine::State::Idle) {
		*why = sm_.state() == RecorderStateMachine::State::Finishing ? "the previous clip is still being saved"
		                                                             : "already recording";
		return false;
	}
	if (swapchain_ != VK_NULL_HANDLE) {
		*why = "the previous clip's encoder surface is still being released";
		return false;
	}
	if (setup_thread_.joinable()) {
		setup_thread_.join();
	}
	if (finish_thread_.joinable()) {
		finish_thread_.join();
	}
	if (!storable_rotation(ctx.rotation_cw, &turn180_)) {
		*why = "the pair is turned a quarter (no stereo pair to store upright)";
		return false;
	}
	if (ctx.frame == nullptr || !ctx.frame->id.valid || eye_w == 0) {
		*why = "no camera picture yet";
		return false;
	}
	reset_session();
	ctx0_ = ctx;
	with_audio_ = with_audio;
	eye_w_ = eye_w;
	eye_h_ = eye_h;
	generation_ = ctx.frame->id.generation;
	front_ = ctx.frame->id.facing == Facing::Front;
	camera_name_ = ctx.cs_matches ? ctx.cs.camera.name : std::string();
	focus_calibration_ = ctx.cs_matches ? ctx.cs.caps.focus_calibration : 0;
	calib_generation_ = ctx.frame->calib_generation;
	// ONE rectification for the whole clip (review #20, FORMAT.md 3.2).
	app_rect_ = ctx.frame->rect != nullptr;
	cal0_ = ctx.frame->calib;
	rect0_ = app_rect_ ? *ctx.frame->rect : identity_rectification(cal0_, eye_w, eye_h);
	rectify_uniforms(rect0_, &uniforms0_);
	raw0_ = app_rect_ && ctx.cs_matches ? ctx.cs.raw_calib : RawCalibration();
	first_frame_ = true;
	{
		// The clip's frame rate: 30 (every second frame of a 59 / 60 fps stream).
		// `setprop debug.dxrcam.clip_fps 0` records every camera frame.
		double clip_fps = 30.0;
		char v[PROP_VALUE_MAX] = {0};
		if (__system_property_get("debug.dxrcam.clip_fps", v) > 0) {
			clip_fps = std::atof(v);
		}
		cadence_.start(clip_fps);
		frames_not_taken_ = 0;
		if (clip_fps > 0) {
			LOGW("video: clip frame rate at most %.0f: a faster stream gives every second frame, a loop that misses "
			     "frames makes them up (debug.dxrcam.clip_fps)",
			     clip_fps);
		} else {
			LOGW("video: clip takes every camera frame (debug.dxrcam.clip_fps)");
		}
	}
	last_frame_index_ = 0;
	ticks_since_present_ = 0;
	cut_latch_ = SceneCutLatch();
	codec_error_ = false;
	av_start_ns_ = 0;
	quit_ = false;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		stop_notice_.clear();
	}
	sm_.start();
	mirror_locked();
	setup_thread_ = std::thread(&VideoRecorder::setup, this);
	return true;
}

void
VideoRecorder::setup()
{
	const int64_t t0 = now_ns();
	auto fail = [&](const std::string &w) {
		bool cancelled;
		{
			std::lock_guard<std::mutex> slk(sm_mutex_);
			cancelled = sm_.cancelled();
		}
		LOGW("video: NOT started: %s", w.c_str());
		release_codecs();
		if (mux_ != nullptr) {
			AMediaMuxer_delete(mux_);
			mux_ = nullptr;
		}
		// The swapchain (if made) is released by the render thread (tick).
		if (fd_ >= 0) {
			close(fd_);
			fd_ = -1;
			unlink(path_.c_str());
			unlink(sidecar_path(path_).c_str());
		}
		ctx0_.frame.reset();
		if (host_->feedback && !cancelled) {
			host_->feedback(CaptureFeedback::Failed);
		}
		std::lock_guard<std::mutex> slk(sm_mutex_);
		if (!sm_.abort_if_cancelled()) {
			sm_.setup_done(false);
		}
		mirror_locked();
	};

	// The thumbnail now (the frame is let go after the setup: no pool entry pinned, review #19).
	{
		const CpuStereoFrame &fr = *ctx0_.frame;
		Nv12Image img{fr.data.data(), fr.data.data() + fr.uv_offset, fr.y_pitch, fr.uv_pitch, fr.width / 2, fr.height};
		thumb_.clear();
		if (!make_thumbnail(img, fr.rect.get(), turn180_, 256, &thumb_, &thumb_h_)) {
			thumb_.clear();
		}
	}

	// The microphone FIRST (device run 2026-11-25: opened last, it started ~150 ms after
	// the clip's first frame was captured, and every clip began silent).
	// Audio: AAC-LC 48 kHz stereo from the microphone (mono duplicated).
	bool audio = false;
	if (with_audio_) {
		AAudioStreamBuilder *b = nullptr;
		if (AAudio_createStreamBuilder(&b) == AAUDIO_OK) {
			AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
			AAudioStreamBuilder_setSampleRate(b, kAudioRate);
			AAudioStreamBuilder_setChannelCount(b, 1);
			AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
			AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_CAMCORDER);
			AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
			AAudioStream *s = nullptr;
			if (AAudioStreamBuilder_openStream(b, &s) == AAUDIO_OK) {
				if (AAudioStream_getSampleRate(s) == kAudioRate && AAudioStream_getChannelCount(s) == 1 &&
				    AAudioStream_requestStart(s) == AAUDIO_OK) {
					astream_ = s;
				} else {
					LOGW("video: the microphone offers %d Hz x %d: recording without sound",
					     AAudioStream_getSampleRate(s), AAudioStream_getChannelCount(s));
					AAudioStream_close(s);
				}
			} else {
				LOGW("video: the microphone could not be opened: recording without sound");
			}
			AAudioStreamBuilder_delete(b);
		}
		if (astream_ != nullptr) {
			av_start_ns_ = now_ns(); // no sound exists before this: the clip's first frame comes after it
			aenc_ = AMediaCodec_createEncoderByType("audio/mp4a-latm");
			AMediaFormat *af = AMediaFormat_new();
			AMediaFormat_setString(af, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_SAMPLE_RATE, kAudioRate);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_BIT_RATE, 192000);
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_AAC_PROFILE, 2); // AAC-LC
			AMediaFormat_setInt32(af, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 16384);
			if (aenc_ == nullptr ||
			    AMediaCodec_configure(aenc_, af, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) != AMEDIA_OK ||
			    AMediaCodec_start(aenc_) != AMEDIA_OK) {
				LOGW("video: no AAC encoder: recording without sound");
				if (aenc_ != nullptr) {
					AMediaCodec_delete(aenc_);
					aenc_ = nullptr;
				}
				AAudioStream_close(astream_);
				astream_ = nullptr;
			} else {
				audio = true;
			}
			AMediaFormat_delete(af);
		}
	} else {
		LOGW("video: RECORD_AUDIO not granted: recording without sound");
	}
	// Layout: the part of the eye the filling viewfinder showed (ctx.crop_aspect:
	// the screen's shape, the same window on both eyes), at full resolution,
	// 4:2:0 alignment (2); an encoder that refuses it gets a 16-aligned crop
	// (never a one-axis resample, review #8).
	media_status_t ms = AMEDIA_OK;
	for (uint32_t align : {2u, 16u}) {
		VideoLimits lim;
		lim.align = align;
		layout_ = choose_sbs_layout(eye_w_, eye_h_, lim, ctx0_.crop_aspect);
		if (!layout_.valid) {
			break;
		}
		const int64_t px = (int64_t)layout_.width * layout_.height;
		bitrate_ = (int32_t)std::min<int64_t>(80000000, std::max<int64_t>(8000000, px * 30 * 3 / 10));
		venc_ = configure_hevc(layout_, bitrate_, &ms);
		if (venc_ != nullptr) {
			break;
		}
		LOGW("video: the HEVC encoder refused %ux%u (%d)%s", layout_.width, layout_.height, (int)ms,
		     align == 2 ? ": retrying 16-aligned (cropped)" : "");
	}
	if (venc_ == nullptr) {
		fail("no HEVC encoder takes this size");
		return;
	}
	geo_ = stored_geometry(app_rect_ ? &rect0_ : nullptr, cal0_, eye_w_, eye_h_, layout_.window, turn180_);
	const StoredGeometry src = stored_geometry(app_rect_ ? &rect0_ : nullptr, cal0_, eye_w_, eye_h_,
	                                           full_window(eye_w_, eye_h_), false);
	(void)src;
	// Review 2 #7: from the window alone (a pure scale is 1; no pinhole needed).
	disparity_k_ = window_disparity_scale(layout_.window, eye_w_);

	// The file, in app-private storage, and its sidecar.
	for (uint32_t n = 0; n < 100; n++) {
		name_ = capture_file_name(ctx0_.time, true, n);
		path_ = host_->dir + "/" + name_;
		if (access(path_.c_str(), F_OK) != 0) {
			break;
		}
	}
	fd_ = open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL, 0644);
	if (fd_ < 0) {
		fail("cannot create " + path_);
		return;
	}
	if (!write_sidecar(clip_xmp(false))) {
		LOGW("video: the sidecar XMP could not be written: a crash before finalisation would lose the clip");
	}

	if (AMediaCodec_createInputSurface(venc_, &window_) != AMEDIA_OK || window_ == nullptr) {
		fail("the HEVC encoder gave no input surface");
		return;
	}
	std::string why;
	if (!create_swapchain(window_, layout_.width, layout_.height, &why)) {
		fail(why);
		return;
	}
	if (AMediaCodec_start(venc_) != AMEDIA_OK) {
		fail("the HEVC encoder did not start");
		return;
	}
	mux_ = AMediaMuxer_new(fd_, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
	if (mux_ == nullptr) {
		fail("AMediaMuxer_new failed");
		return;
	}

	{
		std::unique_lock<std::mutex> slk(sm_mutex_);
		const bool cancelled = sm_.cancelled();
		slk.unlock();
		if (cancelled) {
			fail("stopped before it started"); // no thread started yet: a clean abort
			return;
		}
	}
	{
		std::lock_guard<std::mutex> lk(mutex_);
		want_audio_ = audio;
	}
	drain_thread_ = std::thread(&VideoRecorder::drain_video, this);
	if (audio) {
		audio_thread_ = std::thread(&VideoRecorder::audio_loop, this);
	}
	ctx0_.frame.reset(); // review #19: no pool entry pinned for the whole clip
	LOGW("video: recording %s: %ux%u side by side (eye %ux%u%s%s, turned %d), HEVC %d Mbps, %s, stream %llu, %s, "
	     "disparity scale %.5f; setup %.0f ms off the render thread",
	     name_.c_str(), layout_.width, layout_.height, layout_.eye_w, layout_.eye_h, layout_.scaled ? " SCALED" : "",
	     layout_.cropped ? " CROPPED" : "", (int)turn180_, bitrate_ / 1000000, audio ? "AAC 48 kHz stereo" : "no sound",
	     (unsigned long long)generation_, app_rect_ ? "RAW pair rectified by the app" : "the runtime's rectified pair",
	     disparity_k_, (now_ns() - t0) / 1e6);
	guard_.start(generation_, now_ns());
	// The render thread may use the swapchain from here. A stop that came after the
	// check above is not lost (review 2 #1): the clip goes straight to its finish.
	std::lock_guard<std::mutex> slk(sm_mutex_);
	const RecorderStateMachine::Ready r = sm_.setup_done(true);
	mirror_locked();
	if (r == RecorderStateMachine::Ready::Finish) {
		LOGW("video: stopped during the setup: finishing the clip");
		spawn_finish_locked();
	}
}

void
VideoRecorder::pause_resume(int64_t t)
{
	if (!caps_.display_timing) {
		LOGW("video: pause needs VK_GOOGLE_display_timing (frame timestamps): not offered on this device");
		return;
	}
	std::lock_guard<std::mutex> slk(sm_mutex_);
	std::lock_guard<std::mutex> lk(mutex_);
	if (sm_.state() == RecorderStateMachine::State::Recording && timeline_.started() && sm_.pause()) {
		timeline_.pause(t);
		LOGW("video: paused at %.2f s", timeline_.elapsed_s(t));
	} else if (sm_.resume()) {
		timeline_.resume(t);
		LOGW("video: resumed");
	}
	mirror_locked();
}

bool
VideoRecorder::stop(const char *reason)
{
	std::lock_guard<std::mutex> slk(sm_mutex_);
	switch (sm_.stop()) {
	case RecorderStateMachine::Stop::Ignored: return false;
	case RecorderStateMachine::Stop::CancelStart:
		LOGW("video: stopped while starting (%s): the setup ends the clip", reason);
		return true;
	case RecorderStateMachine::Stop::Finish: break;
	}
	mirror_locked();
	LOGW("video: stop (%s)", reason);
	// The presents already went out (present() runs right after each submission).
	spawn_finish_locked();
	return true;
}

void
VideoRecorder::tick(bool streaming, int64_t t)
{
	if (state_ == State::Recording || state_ == State::Paused) {
		const char *why = nullptr;
		std::string notice;
		if (codec_error_) {
			why = "the video encoder failed";
			notice = "Recording stopped: the video encoder failed";
		} else if (guard_.on_tick(streaming, t)) {
			why = "the camera stopped or changed";
			notice = "Recording stopped: the camera stopped";
		}
		if (why != nullptr) {
			{
				std::lock_guard<std::mutex> lk(mutex_);
				stop_notice_ = notice;
			}
			stop(why);
		}
	}
	// The encoder's swapchain goes once no submission can still use it: a few
	// frames (frame fences) after its last present, whatever the state is now.
	const State s = state_.load(); // (the setup thread owns the swapchain while Starting)
	if (s != State::Recording && s != State::Paused && s != State::Starting && swapchain_ != VK_NULL_HANDLE) {
		if (++ticks_since_present_ >= 5) {
			destroy_swapchain();
			LOGW("video: encoder surface released");
		}
	}
}

void
VideoRecorder::frame(VkCommandBuffer cmd,
                     uint32_t slot,
                     const RectifiedStereoPair *pair,
                     const ConvergenceSnapshot &conv,
                     const CaptureResult &result,
                     VkSemaphore *wait,
                     VkSemaphore *signal)
{
	*wait = *signal = VK_NULL_HANDLE;
	cut_latch_.on_render(conv.scene_cut); // review #12: a cut waits for the next recorded frame
	if ((state_ != State::Recording && state_ != State::Paused) || swapchain_ == VK_NULL_HANDLE || pair == nullptr ||
	    slot >= slots_) {
		return;
	}
	if (pair->time.frame_index == last_frame_index_) {
		return; // one encoder frame per camera frame
	}
	const int64_t t0 = now_ns();
	switch (guard_.on_frame(pair->id.valid, pair->id.generation, t0)) {
	case ClipGuard::Action::Skip: return;
	case ClipGuard::Action::Stop: {
		// Another stream (a restart, a flip): end the clip at its last good frame.
		{
			std::lock_guard<std::mutex> lk(mutex_);
			stop_notice_ = "Recording stopped: the camera restarted";
		}
		stop("the camera's stream changed");
		return;
	}
	case ClipGuard::Action::Record: break;
	}
	if (state_ != State::Recording) {
		last_frame_index_ = pair->time.frame_index;
		return; // paused
	}
	if ((pair->kind == PixelKind::Nv12Raw) != app_rect_) {
		return; // not the clip's rectification path (cannot happen within one stream)
	}
	const int64_t cap = pair->time.left_ns > 0 ? pair->time.left_ns : t0;
	if (!cadence_.take(cap)) {
		last_frame_index_ = pair->time.frame_index;
		frames_not_taken_++;
		return; // the viewfinder's frame between two of the clip's
	}
	int64_t media = 0;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (first_frame_) {
			if (cap < av_start_ns_.load()) {
				last_frame_index_ = pair->time.frame_index;
				return; // captured before the microphone started: the clip starts with sound
			}
			timeline_.start(cap); // the clip (and its timer) starts at its first recorded frame
			first_frame_ = false;
		}
		if (!timeline_.media_ns(cap, &media)) {
			last_frame_index_ = pair->time.frame_index;
			return; // captured during a pause
		}
		if (!budget_.can_submit(t0)) {
			frames_dropped_busy_++;
			last_frame_index_ = pair->time.frame_index;
			return;
		}
	}
	uint32_t idx = 0;
	VkSemaphore acq = acquire_sems_[slot];
	const VkResult ar = vkAcquireNextImageKHR(ctx_.device, swapchain_, 0, acq, VK_NULL_HANDLE, &idx);
	if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
		std::lock_guard<std::mutex> lk(mutex_);
		frames_dropped_busy_++;
		last_frame_index_ = pair->time.frame_index;
		return;
	}
	CapturePass::Draw d;
	d.y = pair->eye[0].plane0;
	d.uv = pair->eye[0].plane1;
	d.rect = uniforms0_; // the clip's one rectification (review #20)
	d.target_image = images_[idx];
	d.target = views_[idx];
	d.target_w = layout_.width;
	d.target_h = layout_.height;
	d.eye_w = layout_.eye_w;
	d.eye_h = layout_.eye_h;
	for (uint32_t e = 0; e < 2; e++) {
		d.map[e] = stored_eye_map(e, layout_.window, turn180_);
	}
	if (!pass_.record(cmd, slot, d)) {
		LOGW("video: capture pass not recorded"); // the image still goes back (present)
	}
	last_frame_index_ = pair->time.frame_index;
	ConvergenceSnapshot c = rescaled(conv, disparity_k_); // preview geometry -> stored (review #9)
	c.scene_cut = cut_latch_.take();
	const CaptureResult res = turn180_ ? result_turned_180(result) : result;
	const dxrmedia::FrameMeta fm = frame_meta_of(c, res, focus_calibration_, geo_.stored, geo_.baseline_mm);
	{
		std::lock_guard<std::mutex> lk(mutex_);
		if (caps_.display_timing) {
			meta_.push(media / 1000, fm);
		}
		if (c.valid) {
			conv_values_.push_back(c.c);
		}
	}
	pending_present_ = true;
	pending_index_ = idx;
	pending_acquire_ = acq;
	pending_pts_ns_ = caps_.display_timing ? media : 0;
	pending_meta_ = fm;
	*wait = acq;
	*signal = done_sems_[idx];
	encode_cpu_ns_ += now_ns() - t0;
	encode_cpu_n_++;
}

void
VideoRecorder::present(bool submitted)
{
	if (!pending_present_) {
		return;
	}
	pending_present_ = false;
	ticks_since_present_ = 0;
	VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
	// Not submitted: present on the acquire semaphore itself, so the image goes
	// back (its content is undefined; the encoder gets one odd frame).
	VkSemaphore w = submitted ? done_sems_[pending_index_] : pending_acquire_;
	pi.waitSemaphoreCount = 1;
	pi.pWaitSemaphores = &w;
	pi.swapchainCount = 1;
	pi.pSwapchains = &swapchain_;
	pi.pImageIndices = &pending_index_;
	VkPresentTimeGOOGLE pt = {};
	VkPresentTimesInfoGOOGLE pti = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
	if (caps_.display_timing && pending_pts_ns_ > 0) {
		// Android hands desiredPresentTime to the BufferQueue as the buffer's
		// timestamp: the encoder's input time (CLOCK_MONOTONIC ns).
		pt.presentID = (uint32_t)frames_in_;
		pt.desiredPresentTime = (uint64_t)pending_pts_ns_;
		pti.swapchainCount = 1;
		pti.pTimes = &pt;
		pi.pNext = &pti;
	} else {
		std::lock_guard<std::mutex> lk(mutex_);
		meta_.push(now_ns() / 1000, pending_meta_);
	}
	const VkResult r = vkQueuePresentKHR(ctx_.queue, &pi);
	const bool ok = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
	if (!ok) {
		LOGW("video: present to the encoder -> %d", (int)r);
	}
	std::lock_guard<std::mutex> lk(mutex_);
	budget_.on_presented(ok, now_ns()); // review #14: a failed present is not waited for
	if (ok) {
		frames_in_++;
	}
}

bool
VideoRecorder::maybe_start_muxer_locked()
{
	if (mux_started_ || mux_failed_ || vfmt_ == nullptr) {
		return mux_started_;
	}
	if (want_audio_ && !audio_failed_ && afmt_ == nullptr) {
		if (now_ns() - vfmt_t_ < 2000000000LL) {
			return false;
		}
		LOGW("video: no audio format 2 s after the video's: the clip goes on without sound");
		audio_failed_ = true;
	}
	for (bool retry : {false, true}) {
		vtrack_ = (int)AMediaMuxer_addTrack(mux_, vfmt_);
		atrack_ = -1;
		if (want_audio_ && !audio_failed_) {
			atrack_ = (int)AMediaMuxer_addTrack(mux_, afmt_);
		}
		mtrack_ = -1;
		if (!meta_dropped_) {
			AMediaFormat *mf = AMediaFormat_new();
			AMediaFormat_setString(mf, AMEDIAFORMAT_KEY_MIME, dxrmedia::kMetadataMime);
			mtrack_ = (int)AMediaMuxer_addTrack(mux_, mf);
			AMediaFormat_delete(mf);
			if (mtrack_ < 0) {
				LOGW("video: MediaMuxer refused the timed metadata track (%s): per-frame metadata is NOT in this "
				     "clip",
				     dxrmedia::kMetadataMime);
			}
		}
		const bool ok = vtrack_ >= 0 && AMediaMuxer_start(mux_) == AMEDIA_OK;
		const MuxerNext next = muxer_after_start(ok, mtrack_ >= 0, retry);
		if (next == MuxerNext::Started) {
			break;
		}
		if (next == MuxerNext::Failed) {
			// Once (review 2 #3): no re-adding tracks every drain tick.
			LOGE("video: the muxer did not start (video track %d)%s", vtrack_,
			     retry ? " even without the metadata track" : "");
			mux_failed_ = true;
			codec_error_ = true;
			return false;
		}
		// The start failed WITH the metadata track: a new muxer on the same (empty)
		// file without it; the clip keeps its static XMP (sidecar + finalisation).
		LOGW("video: the muxer refused to start with the metadata track: retrying without it (per-frame metadata "
		     "is NOT in this clip)");
		AMediaMuxer_delete(mux_);
		mux_ = nullptr;
		if (ftruncate(fd_, 0) != 0 || lseek(fd_, 0, SEEK_SET) != 0 ||
		    (mux_ = AMediaMuxer_new(fd_, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4)) == nullptr) {
			LOGE("video: a new muxer could not be made");
			mux_failed_ = true;
			codec_error_ = true;
			return false;
		}
		meta_dropped_ = true;
	}
	mux_started_ = true;
	LOGW("video: muxer started (tracks: video %d, audio %d, metadata %d)", vtrack_, atrack_, mtrack_);
	for (Pending &p : pending_) {
		const int t = p.track == 0 ? vtrack_ : (p.track == 1 ? atrack_ : mtrack_);
		if (t >= 0) {
			AMediaCodecBufferInfo info = {0, (int32_t)p.data.size(), p.pts_us, p.flags};
			if (AMediaMuxer_writeSampleData(mux_, (size_t)t, p.data.data(), &info) == AMEDIA_OK) {
				samples_written_++;
			}
		}
	}
	pending_.clear();
	return true;
}

void
VideoRecorder::write_sample(int track, const uint8_t *data, size_t size, int64_t pts_us, uint32_t flags)
{
	// mutex_ held by the caller.
	if (!mux_started_) {
		if (pending_.size() < 600) {
			pending_.push_back({track, std::vector<uint8_t>(data, data + size), pts_us, flags});
		}
		return;
	}
	const int t = track == 0 ? vtrack_ : (track == 1 ? atrack_ : mtrack_);
	if (t < 0) {
		return;
	}
	AMediaCodecBufferInfo info = {0, (int32_t)size, pts_us, flags};
	if (AMediaMuxer_writeSampleData(mux_, (size_t)t, data, &info) == AMEDIA_OK) {
		samples_written_++;
	}
}

void
VideoRecorder::drain_video()
{
	for (;;) {
		AMediaCodecBufferInfo info;
		const ssize_t idx = AMediaCodec_dequeueOutputBuffer(venc_, &info, 10000);
		switch (classify_dequeue((long)idx)) {
		case DequeueKind::FormatChanged: {
			std::lock_guard<std::mutex> lk(mutex_);
			if (vfmt_ != nullptr) {
				AMediaFormat_delete(vfmt_);
			}
			vfmt_ = AMediaCodec_getOutputFormat(venc_);
			vfmt_t_ = now_ns();
			LOGW("video: encoder output format %s", AMediaFormat_toString(vfmt_));
			maybe_start_muxer_locked();
			continue;
		}
		case DequeueKind::TryAgain:
		case DequeueKind::BuffersChanged: {
			std::lock_guard<std::mutex> lk(mutex_);
			if (!mux_started_ && vfmt_ != nullptr) {
				maybe_start_muxer_locked(); // the audio-format wait times out here
			}
			if ((stop_requested_ && video_eos_) || quit_) {
				return;
			}
			continue;
		}
		case DequeueKind::Error: {
			// A real codec error (review #5): no spinning; end the clip with what exists.
			LOGW("video: the HEVC encoder failed (%d): the clip ends with what was recorded", (int)idx);
			std::lock_guard<std::mutex> lk(mutex_);
			codec_error_ = true;
			video_eos_ = true;
			cv_.notify_all();
			return;
		}
		case DequeueKind::Buffer: break;
		}
		size_t cap = 0;
		uint8_t *buf = AMediaCodec_getOutputBuffer(venc_, (size_t)idx, &cap);
		{
			std::lock_guard<std::mutex> lk(mutex_);
			if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0 && info.size > 0 && buf != nullptr) {
				write_sample(0, buf + info.offset, (size_t)info.size, info.presentationTimeUs, info.flags);
				// The frame's metadata: one sample, same timestamp (FORMAT.md 3.3).
				bool matched = false;
				const dxrmedia::FrameMeta m = meta_.take(info.presentationTimeUs, &matched);
				if (!matched) {
					meta_unmatched_++;
				}
				const auto bytes = dxrmedia::encode_frame_meta(m);
				write_sample(2, bytes.data(), bytes.size(), info.presentationTimeUs, 0);
				frames_out_++;
				budget_.on_output(now_ns());
			}
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
				video_eos_ = true;
			}
		}
		AMediaCodec_releaseOutputBuffer(venc_, (size_t)idx, false);
		cv_.notify_all();
		if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
			return;
		}
	}
}

void
VideoRecorder::audio_loop()
{
	std::vector<int16_t> buf(2 * 960); // 20 ms mono, room for the stereo copy
	int64_t frames_read = 0;
	bool eos_sent = false;
	bool mic_error = false;
	AudioClock clock; // ONE anchor: timestamps never go backwards (review #6)
	auto drain = [&](bool block) {
		// The AAC encoder's output; false when the track ended (EOS or an error).
		for (;;) {
			AMediaCodecBufferInfo info;
			const ssize_t idx = AMediaCodec_dequeueOutputBuffer(aenc_, &info, block ? 10000 : 0);
			const DequeueKind k = classify_dequeue((long)idx);
			if (k == DequeueKind::FormatChanged) {
				std::lock_guard<std::mutex> lk(mutex_);
				if (afmt_ != nullptr) {
					AMediaFormat_delete(afmt_);
				}
				afmt_ = AMediaCodec_getOutputFormat(aenc_);
				maybe_start_muxer_locked();
				continue;
			}
			if (k == DequeueKind::Error) {
				LOGW("video: the AAC encoder failed (%d): the sound stops here, the picture goes on", (int)idx);
				std::lock_guard<std::mutex> lk(mutex_);
				audio_eos_ = true;
				if (!mux_started_) {
					audio_failed_ = true; // no audio track then
				}
				cv_.notify_all();
				return false;
			}
			if (k != DequeueKind::Buffer) {
				return true;
			}
			size_t cap = 0;
			uint8_t *ob = AMediaCodec_getOutputBuffer(aenc_, (size_t)idx, &cap);
			{
				std::lock_guard<std::mutex> lk(mutex_);
				if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0 && info.size > 0 && ob != nullptr &&
				    !audio_failed_) {
					write_sample(1, ob + info.offset, (size_t)info.size, info.presentationTimeUs, info.flags);
				}
				if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
					audio_eos_ = true;
				}
			}
			AMediaCodec_releaseOutputBuffer(aenc_, (size_t)idx, false);
			if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
				cv_.notify_all();
				return false;
			}
		}
	};
	int64_t last_pts_us = -1;
	AudioPreroll preroll;
	std::vector<int16_t> stereo;
	uint64_t dropped_chunks = 0;
	for (;;) {
		bool stop;
		{
			std::lock_guard<std::mutex> lk(mutex_);
			stop = stop_requested_ || quit_ || audio_failed_;
		}
		stop = stop || mic_error;
		if (!eos_sent) {
			int32_t n = 0;
			if (!stop) {
				n = AAudioStream_read(astream_, buf.data(), 960, 100000000LL);
				if (n < 0) {
					// A route change, the mic taken away (review #5): stop the sound, keep the picture.
					LOGW("video: the microphone failed (%s): the sound stops here, the picture goes on",
					     AAudio_convertResultToText(n));
					mic_error = true;
					stop = true;
					n = 0;
				}
			}
			if (n > 0 && !clock.anchored()) {
				int64_t pos = 0, t = 0;
				if (AAudioStream_getTimestamp(astream_, CLOCK_MONOTONIC, &pos, &t) == AAUDIO_OK) {
					clock.anchor(pos, t, kAudioRate);
				} else {
					clock.anchor(AAudioStream_getFramesRead(astream_), now_ns(), kAudioRate); // the end of this chunk is now
				}
			}
			if (n > 0) {
				AudioChunk c;
				// The chunk's first frame, in the stream's own frame count (the same as
				// getTimestamp's): an overrun before the first read cannot shift it.
				const int64_t first = AAudioStream_getFramesRead(astream_) - n;
				c.capture_ns = clock.anchored() ? clock.time_of(first >= 0 ? first : frames_read) : now_ns();
				c.mono.assign(buf.begin(), buf.begin() + n);
				frames_read += n;
				preroll.push(std::move(c));
			}
			// Held until the timeline starts, then everything captured from its start on
			// (device run: the sound used to begin ~150 ms after the picture).
			std::vector<std::pair<int64_t, AudioChunk>> ready;
			{
				std::lock_guard<std::mutex> lk(mutex_);
				ready = preroll.take(timeline_);
			}
			for (auto &r : ready) {
				const int64_t pts_us = r.first / 1000;
				if (pts_us <= last_pts_us) {
					continue; // never backwards
				}
				const ssize_t in = AMediaCodec_dequeueInputBuffer(aenc_, 20000);
				if (in < 0) {
					dropped_chunks++;
					continue;
				}
				size_t cap = 0;
				uint8_t *dst = AMediaCodec_getInputBuffer(aenc_, (size_t)in, &cap);
				size_t bytes = 0;
				if (dst != nullptr) {
					const size_t frames = std::min(r.second.mono.size(), cap / 4);
					stereo.resize(2 * frames);
					mono_to_stereo(r.second.mono.data(), frames, stereo.data());
					std::memcpy(dst, stereo.data(), frames * 4);
					bytes = frames * 4;
				}
				AMediaCodec_queueInputBuffer(aenc_, (size_t)in, 0, bytes, pts_us, 0);
				last_pts_us = pts_us;
				std::lock_guard<std::mutex> lk(mutex_);
				audio_frames_ += (uint64_t)r.second.mono.size();
			}
			if (stop) {
				const ssize_t in = AMediaCodec_dequeueInputBuffer(aenc_, 20000);
				if (in >= 0) {
					AMediaCodec_queueInputBuffer(aenc_, (size_t)in, 0, 0, last_pts_us + 1,
					                             AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
					eos_sent = true;
				}
			}
		}
		if (!drain(eos_sent)) {
			return;
		}
		if (eos_sent) {
			std::lock_guard<std::mutex> lk(mutex_);
			if (audio_failed_ || quit_) {
				audio_eos_ = true;
				cv_.notify_all();
				return;
			}
		}
	}
}

void
VideoRecorder::finish()
{
	const int64_t t0 = now_ns();
	const double secs = elapsed_s(t0);
	// 1. End of the video stream: the frames already queued are encoded first.
	if (!codec_error_) {
		AMediaCodec_signalEndOfInputStream(venc_);
	}
	{
		std::unique_lock<std::mutex> lk(mutex_);
		cv_.wait_for(lk, std::chrono::seconds(5),
		             [this] { return video_eos_ && (!want_audio_ || audio_eos_ || audio_failed_); });
		if (!video_eos_ || (want_audio_ && !audio_eos_)) {
			LOGW("video: end of stream not reached within 5 s (video %d, audio %d): closing anyway", (int)video_eos_,
			     (int)audio_eos_);
		}
		quit_ = true;
	}
	if (drain_thread_.joinable()) {
		drain_thread_.join();
	}
	if (audio_thread_.joinable()) {
		audio_thread_.join();
	}
	// 2. The muxer closes the MP4.
	bool started;
	uint64_t written;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		started = mux_started_;
		written = samples_written_;
	}
	media_status_t ms = AMEDIA_OK;
	if (started) {
		ms = AMediaMuxer_stop(mux_);
	}
	AMediaMuxer_delete(mux_);
	mux_ = nullptr;
	release_codecs(); // the swapchain is released by the render thread (tick)
	if (!started || ms != AMEDIA_OK || frames_out_ == 0) {
		close(fd_);
		fd_ = -1;
		if (!started || written == 0) {
			LOGW("video: NOT saved: nothing was recorded (muxer %s, %llu frames encoded)",
			     started ? "stopped" : "never started", (unsigned long long)frames_out_);
			unlink(path_.c_str());
			unlink(sidecar_path(path_).c_str());
		} else {
			// Review #6: never delete what was recorded; the start-up sweep finalises it if it can.
			LOGW("video: the muxer failed to stop (%d) after %llu samples: %s is kept for the start-up sweep",
			     (int)ms, (unsigned long long)written, path_.c_str());
		}
		if (host_->feedback) {
			host_->feedback(CaptureFeedback::Failed);
		}
		reset_session();
		std::lock_guard<std::mutex> slk(sm_mutex_);
		sm_.finished();
		mirror_locked();
		return;
	}
	const int64_t t_mux = now_ns();

	// 3. Finalise in place (st3d + XMP), on the descriptor we own, before publishing.
	const dxrmedia::StereoMeta xmp = clip_xmp(true);
	write_sidecar(xmp); // a crash during the finalisation: the sweep re-runs it with this
	dxrmedia::Mp4FinalizeOptions opt;
	opt.addSt3d = true;
	opt.xmp = &xmp;
	dxrmedia::Mp4FinalizeResult res;
	std::string err;
	const bool fin = dxrmedia::mp4_finalize_fd(fd_, opt, &res, &err);
	dxrmedia::Mp4Info info;
	std::string perr;
	const bool probed = dxrmedia::mp4_probe_fd(fd_, info, &perr);
	struct stat st = {};
	fstat(fd_, &st);
	fsync(fd_);
	close(fd_);
	fd_ = -1;
	if (fin) {
		unlink(sidecar_path(path_).c_str());
	}
	const int64_t t_fin = now_ns();
	std::string boxes, tracks;
	for (const std::string &b : info.topLevel) {
		boxes += b + " ";
	}
	for (const dxrmedia::Mp4Track &t : info.tracks) {
		tracks += t.handler + "/" + t.sampleEntry + (t.mime.empty() ? "" : "(" + t.mime + ")") +
		          (t.hasSt3d ? "+st3d" : "") + " x" + std::to_string(t.sampleCount) + " ";
	}
	LOGW("video: finalize %s: st3d added %d, XMP %d, moov %s%s; boxes [%s]; tracks [%s]; metadata track %s",
	     fin ? "OK" : ("FAILED: " + err).c_str(), res.st3dAdded, (int)res.xmpWritten,
	     res.moovAtFront ? "before mdat (fast start)" : "AT THE END (not fast start)",
	     res.moovMovedToEnd ? " (moved)" : "", probed ? boxes.c_str() : perr.c_str(), tracks.c_str(),
	     info.metadataTrack >= 0 ? "present" : "ABSENT");
	LOGW("video: saved %s: %.2f MB, %.2f s, %llu frames in / %llu out (%llu dropped: encoder busy, %llu metadata "
	     "samples without a match), %llu audio frames; capture pass CPU %.2f ms per frame; end of stream + mux %.0f ms, "
	     "finalize %.0f ms",
	     name_.c_str(), st.st_size / 1048576.0, secs, (unsigned long long)frames_in_, (unsigned long long)frames_out_,
	     (unsigned long long)frames_dropped_busy_, (unsigned long long)meta_unmatched_,
	     (unsigned long long)audio_frames_, encode_cpu_n_ ? encode_cpu_ns_ / 1e6 / encode_cpu_n_ : 0.0,
	     (t_mux - t0) / 1e6, (t_fin - t_mux) / 1e6);
	LOGW("video: clip cadence: %.1f frames a second; %llu camera frames left to the viewfinder, %llu short steps taken "
	     "to make up frames the loop missed",
	     secs > 0 ? frames_in_ / secs : 0.0, (unsigned long long)frames_not_taken_,
	     (unsigned long long)cadence_.short_steps());

	// 4. Thumbnail and publish.
	if (host_->thumbnail && !thumb_.empty()) {
		host_->thumbnail(path_, std::move(thumb_), 256, thumb_h_);
	}
	if (fin && host_->publish) {
		PublishRequest pr;
		pr.path = path_;
		pr.display_name = name_;
		pr.mime = "video/mp4";
		pr.video = true;
		pr.date_taken_ms = ctx0_.time.unix_s * 1000;
		host_->publish(pr);
	} else if (!fin) {
		LOGW("video: %s stays in app-private storage (not published): finalisation failed; the start-up sweep retries",
		     path_.c_str());
	}
	reset_session();
	std::lock_guard<std::mutex> slk(sm_mutex_);
	sm_.finished();
	mirror_locked();
}

} // namespace dxrcam
